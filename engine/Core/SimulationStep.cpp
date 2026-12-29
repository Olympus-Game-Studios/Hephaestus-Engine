#include "SimulationStep.h"

#include <algorithm>

#include "../Animation/CharacterPlayback.h"
#include "../Animation/Timeline.h"
#include "../Audio/AudioEngine.h"
#include "../Input/InputSystem.h"
#include "../Scene/ActiveCameraSync.h"
#include "../Physics/JoltPhysicsSystem.h"
#include "../Scene/Components.h"
#include "../Scene/ParticleSimulation.h"
#include "../Scene/Scene.h"
#include "../Scripting/LuaScriptEngine.h"
#include "../Scripting/PluginScriptHost.h"
#include "../Scripting/ScriptEngine.h"

namespace Hephaestus {

namespace {

template <typename Fn>
void RunPhysics(const SimulationStepContext& context, Physics::JoltPhysicsSystem*& physics, Fn&& fn)
{
    if (!physics) {
        return;
    }
    if (!context.onPhysicsError) {
        fn(*physics);
        return;
    }
    try {
        fn(*physics);
    } catch (const std::exception& e) {
        physics = nullptr;
        context.onPhysicsError(e);
    }
}

bool ReloadAtSafePoint(const SimulationStepContext& context)
{
    return context.reloadAtSafePoint && context.reloadAtSafePoint();
}

// Escape, Enter or Space, a gamepad's Start or A (GLFW codes), or a mapped SkipCinematic action.
bool SkipControlDown(const InputSystem& input)
{
    constexpr int kSpace = 32, kEscape = 256, kEnter = 257, kPadA = 0, kPadStart = 7;
    return input.IsKeyDownRaw(kEscape) || input.IsKeyDownRaw(kEnter) || input.IsKeyDownRaw(kSpace) ||
           input.IsGamepadButtonDownRaw(kPadA) || input.IsGamepadButtonDownRaw(kPadStart) || input.IsActionDown("SkipCinematic");
}

// Input follows the cinematic from the last frame: held while one blocks it; a skip control pressed skips it.
void HandleCinematicInput(Scene& scene, InputSystem& input, bool menuOpen)
{
    CinematicState* state = GetCinematicState(scene);
    input.SetGameplaySuppressed((state && state->blockInput) || menuOpen);
    if (!state || menuOpen) return;
    const bool down = SkipControlDown(input);
    if (down && !state->skipHeld && state->skippable && scene.GetRegistry().valid(state->owner)) {
        if (auto* timeline = scene.GetRegistry().try_get<TimelineComponent>(state->owner)) Timeline::Skip(*timeline);
    }
    state->skipHeld = down;
}

} // namespace

bool RunSimulationStep(const SimulationStepContext& context, float realDt)
{
    Scene& scene = *context.scene;
    Physics::JoltPhysicsSystem* physics = context.physics;
    // Gameplay runs at the script-set time scale (Time.setScale); it is read again after the scripts so a pause
    // takes effect this frame. Audio and UI keep real time.
    auto scaled = [&]() { return context.lua ? realDt * context.lua->GetTimeScale() : realDt; };
    if (context.lua) {
        context.lua->SetUnscaledDeltaTime(realDt);
    }
    float dt = scaled();

    if (context.input) HandleCinematicInput(scene, *context.input, context.menuOpen);
    if (context.audio) {
        UpdateSceneAudioSources(scene, *context.audio);
    }
    RunPhysics(context, physics, [&](Physics::JoltPhysicsSystem& p) { p.PrepareSceneBodies(scene); });

    if (context.cppScripts) {
        context.cppScripts->UpdateScripts(dt);
    }
    if (context.lua) {
        context.lua->Update(scene, dt);
    }
    if (ReloadAtSafePoint(context)) return false;
    if (context.pluginScripts) {
        context.pluginScripts->Update(scene, dt);
        if (ReloadAtSafePoint(context)) return false;
    }

    dt = scaled();
    // Fixed-step physics follows scripts so onUpdate can write this frame's motion.
    RunPhysics(context, physics, [&](Physics::JoltPhysicsSystem& p) {
        p.Update(scene, dt);
        for (const Physics::PhysicsContactEvent& event : p.FrameContactEvents()) {
            if (event.kind == Physics::PhysicsEventKind::TriggerEnter && scene.GetRegistry().valid(static_cast<entt::entity>(event.receiver))) {
                Timeline::NotifyTriggerEntered(scene, Entity(static_cast<entt::entity>(event.receiver), &scene));
            }
        }
        if (context.lua) {
            context.lua->DispatchContactEvents(scene, p.FrameContactEvents());
        }
        if (context.pluginScripts) {
            context.pluginScripts->DispatchContactEvents(scene, p.FrameContactEvents());
        }
    });
    if (ReloadAtSafePoint(context)) return false;

    // Timelines after physics so their keyed transforms win this frame, and before animation so a clip key
    // starts its clip this frame.
    // A hitch (a long load on one frame) holds timelines rather than jumping over what they would have shown; a
    // cinematic whose music leads follows the music instead, except in a fixed-step run, where only game time counts
    // (so a capture or export shows the same frame every run).
    constexpr float kMaxTimelineStep = 0.1f;
    if (!context.holdTimelines) Timeline::Tick(scene, std::min(dt, kMaxTimelineStep), [&](Entity target, const std::string& function) {
        if (context.lua && context.lua->CallEntityFunction(function, target, {})) return;
        if (context.pluginScripts) {
            context.pluginScripts->CallEntityFunction(static_cast<uint32_t>(target), function, {},
                                                      LuaScriptSlot::Gameplay);
        }
    }, context.audio, !context.fixedStep);
    // A cinematic that ended or was skipped may continue in, or hand over to, another scene.
    if (CinematicState* state = GetCinematicState(scene); state && !state->requestScene.empty()) {
        const std::string path = std::move(state->requestScene);
        state->requestScene.clear();
        if (context.lua) context.lua->RequestSceneLoad(path);
        if (ReloadAtSafePoint(context)) return false;
    }
    CharacterAnimationSystem::Tick(scene, dt);
    if (context.pluginScripts) {
        context.pluginScripts->DispatchAnimationFinished(scene);
    }
    if (context.lua) {
        context.lua->DispatchAnimationFinished(scene);
        context.lua->LateUpdate(scene, dt);
    }
    if (context.pluginScripts) {
        context.pluginScripts->LateUpdate(scene, dt);
    }
    if (ReloadAtSafePoint(context)) return false;

    if (context.cppScripts) {
        context.cppScripts->LateUpdateScripts(dt);
    }
    Particles::UpdateScene(scene, dt);
    return !ReloadAtSafePoint(context);
}

void UpdateSceneAudioSources(Scene& scene, AudioEngine& audioEngine)
{
    if (const auto view = TryReadActiveCameraView(scene)) {
        const Mat4 frame = MakeCameraViewFrame(view->position, view->yawRadians, view->pitchRadians, view->rollRadians);
        audioEngine.SetListener(view->position, Vec3(frame.m[0], frame.m[1], frame.m[2]),
                                Vec3(frame.m[4], frame.m[5], frame.m[6]));
    }

    auto audioView = scene.GetEntitiesWith<AudioSourceComponent>();
    for (auto entityHandle : audioView) {
        auto& audio = audioView.get<AudioSourceComponent>(entityHandle);

        if (!audio.enabled || audio.clipPath.empty()) {
            if (audio.runtimeHandle != 0) {
                audioEngine.Stop(audio.runtimeHandle);
                audio.runtimeHandle = 0;
            }
            audio.runtimeStarted = false;
            audio.runtimeLastClip.clear();
            continue;
        }

        if (audio.runtimeHandle != 0) {
            if (audio.runtimeLastClip != audio.clipPath || !audioEngine.IsPlaying(audio.runtimeHandle)) {
                audioEngine.Stop(audio.runtimeHandle);
                audio.runtimeHandle = 0;
            } else {
                audioEngine.SetVolume(audio.runtimeHandle, audio.volume);
                if (audio.spatial) {
                    const Mat4 world = scene.GetWorldTransform(Entity(entityHandle, &scene));
                    audioEngine.SetPosition(audio.runtimeHandle, Vec3(world.m[12], world.m[13], world.m[14]));
                }
            }
        }

        if (audio.runtimeHandle == 0 && audio.playOnStart && !audio.runtimeStarted) {
            AudioEngine::PlayParams params;
            params.loop = audio.loop;
            params.volume = audio.volume;
            params.bus = audio.bus;
            params.spatial = audio.spatial;
            params.minDistance = audio.minDistance;
            params.maxDistance = audio.maxDistance;
            if (audio.spatial) {
                const Mat4 world = scene.GetWorldTransform(Entity(entityHandle, &scene));
                params.position = Vec3(world.m[12], world.m[13], world.m[14]);
            }
            audio.runtimeHandle = audioEngine.Play(audio.clipPath, params);
            audio.runtimeStarted = audio.runtimeHandle != 0;
            audio.runtimeLastClip = audio.clipPath;
        }
    }
    audioEngine.Update();
}

} // namespace Hephaestus

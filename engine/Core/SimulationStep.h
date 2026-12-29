#pragma once

#include <exception>
#include <functional>

class AudioEngine;
class LuaScriptEngine;
class PluginScriptHost;
class Scene;
class ScriptEngine;
namespace Physics {
class JoltPhysicsSystem;
}

namespace Hephaestus {
class InputSystem;

// Systems one gameplay frame drives. Null members are skipped.
struct SimulationStepContext {
    Scene* scene = nullptr;
    AudioEngine* audio = nullptr;
    InputSystem* input = nullptr; ///< a cinematic that holds input suppresses it, and its skip controls are read here
    bool menuOpen = false;        ///< an engine menu over the game (graphics settings) holds gameplay input
    bool fixedStep = false;       ///< game time advances a set step per frame (benchmark, capture, export), not in real time
    bool holdTimelines = false;   ///< a scene still being prepared: scripts start, but no Timeline (cinematic clock, music) starts
    Physics::JoltPhysicsSystem* physics = nullptr;
    LuaScriptEngine* lua = nullptr;
    PluginScriptHost* pluginScripts = nullptr;
    ScriptEngine* cppScripts = nullptr;
    // Processes a pending scene reload; returns true when the rest of the frame must be skipped.
    std::function<bool()> reloadAtSafePoint;
    // When set, physics exceptions are reported here and physics is skipped for the rest of the frame.
    std::function<void(const std::exception&)> onPhysicsError;
};

// Runs one gameplay frame in the order shared by Editor Play and the packaged game. realDt is the frame's real time;
// gameplay systems get it multiplied by the Lua time scale (Time.setScale).
// Returns false when a scene reload ended the frame early.
bool RunSimulationStep(const SimulationStepContext& context, float realDt);

void UpdateSceneAudioSources(Scene& scene, AudioEngine& audioEngine);

} // namespace Hephaestus

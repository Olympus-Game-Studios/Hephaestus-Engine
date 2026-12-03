#include "FrameSceneAdapter.h"

#include "ActiveCameraSync.h"
#include "Components.h"
#include "EditorIcons.h"
#include "Entity.h"
#include "Scene.h"
#include "../Gfx/EngineFrameRenderer.h"

#include <algorithm>

namespace Hephaestus {

namespace {

Mat4 CharacterAwareModelMatrix(const Mat4& world, entt::registry& registry, entt::entity handle,
                               const MeshRendererComponent& mesh)
{
    if (!mesh.runtimeGenerated) {
        return world;
    }
    float minY = mesh.localBounds.min.y;
    if (const auto* character = registry.try_get<CharacterComponent>(handle); character && character->runtimeReady) {
        for (const Mat4& pose : character->worldPose) {
            minY = std::min(minY, pose.m[13]);
        }
    }
    if (minY >= -1.0e-3f) {
        return world;
    }
    return Mat4::Multiply(world, Mat4::Translation(Vec3(0.0f, -minY, 0.0f)));
}

bool IsProbeStaticMesh(const entt::registry& registry, entt::entity handle, const MeshRendererComponent& renderer)
{
    if (!renderer.visible || renderer.hideInGame || renderer.viewModel || !renderer.HasValidMesh() ||
        !renderer.renderTarget.empty()) {
        return false;
    }
    if (registry.all_of<CharacterComponent>(handle) || registry.all_of<CharacterControllerComponent>(handle)) {
        return false;
    }
    const auto* body = registry.try_get<RigidBodyComponent>(handle);
    return !body || body->IsStatic();
}

const EnvironmentComponent* SkyEnvironment(Scene& scene)
{
    auto& registry = scene.GetRegistry();
    auto envView = registry.view<EnvironmentComponent>();
    for (auto ent : envView) {
        const auto* tag = registry.try_get<TagComponent>(ent);
        if (tag && tag->tag == "Environment") {
            return &envView.get<EnvironmentComponent>(ent);
        }
    }
    for (auto ent : envView) {
        return &envView.get<EnvironmentComponent>(ent);
    }
    return nullptr;
}

FrameMesh MeshResources(entt::registry& registry, entt::entity handle, const MeshRendererComponent& renderer)
{
    FrameMesh mesh;
    mesh.id = static_cast<RenderId>(handle);
    mesh.mesh = &renderer;
    mesh.material = registry.try_get<MaterialComponent>(handle);
    return mesh;
}

} // namespace

void BuildFrameSceneResources(Scene& scene, FrameScene& out)
{
    out.Clear();
    out.key = {scene.GetIdentity(), scene.GetRuntimeGeneration()};
    out.name = scene.GetName().c_str();
    auto& registry = scene.GetRegistry();
    auto view = registry.view<TransformComponent, MeshRendererComponent>();
    for (auto handle : view) {
        out.meshes.push_back(MeshResources(registry, handle, view.get<MeshRendererComponent>(handle)));
    }
    out.environment = SkyEnvironment(scene);
}

void BuildFrameScene(Scene& scene, const FrameRenderConfig& config, FrameScene& out)
{
    BuildFrameSceneResources(scene, out);
    auto& registry = scene.GetRegistry();

    const bool anySelected = config.selectedEntity != kNoRenderId || !config.selectedEntities.empty();
    auto isSelected = [&](entt::entity ent) {
        if (!config.isEditorMode || !anySelected) return false;
        for (int depth = 0; ent != entt::null && depth < 256; ++depth) {
            const uint32_t rawId = static_cast<uint32_t>(ent);
            if (rawId == config.selectedEntity ||
                std::find(config.selectedEntities.begin(), config.selectedEntities.end(), rawId) !=
                    config.selectedEntities.end()) {
                return true;
            }
            const auto* transform = registry.try_get<TransformComponent>(ent);
            ent = transform ? transform->parent : entt::null;
        }
        return false;
    };

    for (FrameMesh& mesh : out.meshes) {
        const auto handle = static_cast<entt::entity>(mesh.id);
        mesh.world = scene.GetWorldTransform(Entity(handle, &scene));
        mesh.model = CharacterAwareModelMatrix(mesh.world, registry, handle, *mesh.mesh);
        if (const auto* character = registry.try_get<CharacterComponent>(handle);
            character && character->runtimeReady && !character->bonePalette.empty()) {
            mesh.bonePalette = character->bonePalette;
        }
        if (const auto* tag = registry.try_get<TagComponent>(handle)) mesh.name = tag->tag.c_str();
        mesh.outlined = isSelected(handle);
        mesh.probeStatic = IsProbeStaticMesh(registry, handle, *mesh.mesh);
    }

    auto lightView = registry.view<TransformComponent, LightComponent>();
    for (auto handle : lightView) {
        const auto& light = lightView.get<LightComponent>(handle);
        const auto& transform = lightView.get<TransformComponent>(handle);
        FrameLight frameLight;
        frameLight.id = static_cast<RenderId>(handle);
        frameLight.light = &light;
        frameLight.position = transform.position;
        if (light.type == LightType::Directional || light.type == LightType::Spot || light.type == LightType::Area) {
            Mat4 rotation = Mat4::RotationZ(transform.rotation.z);
            rotation = Mat4::Multiply(Mat4::RotationY(transform.rotation.y), rotation);
            rotation = Mat4::Multiply(Mat4::RotationX(transform.rotation.x), rotation);
            frameLight.direction = vnorm(Mat4::TransformDirection(rotation, Vec3(0, 0, -1)));
            frameLight.right = vnorm(Mat4::TransformDirection(rotation, Vec3(1, 0, 0)));
        }
        frameLight.world = scene.GetWorldTransform(Entity(handle, &scene));
        out.lights.push_back(frameLight);
    }

    for (auto handle : registry.view<EnvironmentComponent>()) {
        out.lightingEnvironment = &registry.get<EnvironmentComponent>(handle);
        break;
    }

    for (auto handle : registry.view<ProbeVolumeComponent>()) {
        out.probeVolumes.push_back({static_cast<RenderId>(handle), &registry.get<ProbeVolumeComponent>(handle),
                                    scene.GetWorldTransform(Entity(handle, &scene))});
    }

    auto emitters = registry.view<ParticleEmitterComponent>();
    for (auto handle : emitters) {
        const auto& emitter = emitters.get<ParticleEmitterComponent>(handle);
        FrameParticleEmitter frameEmitter;
        frameEmitter.id = static_cast<RenderId>(handle);
        frameEmitter.materialPath = &emitter.materialPath;
        frameEmitter.colorStart = emitter.colorStart;
        frameEmitter.colorEnd = emitter.colorEnd;
        frameEmitter.sizeStart = emitter.sizeStart;
        frameEmitter.sizeEnd = emitter.sizeEnd;
        frameEmitter.particles = emitter.particles;
        out.particleEmitters.push_back(frameEmitter);
    }

    if (const auto active = TryReadActiveCameraView(scene)) {
        FrameViewCamera view;
        view.id = static_cast<RenderId>(active->entity);
        view.position = active->position;
        view.world = scene.GetWorldTransform(Entity(active->entity, &scene));
        view.fovDegrees = active->fovDegrees;
        view.viewModelFovDegrees = active->viewModelFovDegrees;
        if (const auto* camera = registry.try_get<CameraComponent>(active->entity)) {
            view.lens = RenderLens{camera->depthOfField, camera->motionBlur,    camera->focalLengthMm,
                                   camera->focusDistance, camera->sensorHeightMm, camera->aperture,
                                   camera->shutterAngle};
        }
        out.viewCamera = view;
    }
    out.cinematicView = GetCinematicCamera(scene) != nullptr;

    if (!config.isEditorMode || config.isPlaying || !config.renderBillboards) return;

    for (auto handle : registry.view<TransformComponent>()) {
        const std::optional<EditorIcon> icon = EditorIconFor(registry, handle);
        if (!icon) continue;
        const Mat4 world = scene.GetWorldTransform(Entity(handle, &scene));
        out.editorIcons.push_back({static_cast<RenderId>(handle), *icon, Vec3(world.m[12], world.m[13], world.m[14]),
                                   registry.try_get<LightComponent>(handle)});
    }

    auto cameras = registry.view<TransformComponent, CameraComponent>();
    for (auto handle : cameras) {
        if (!cameras.get<CameraComponent>(handle).showEditorMesh) continue;
        if (const auto* own = registry.try_get<MeshRendererComponent>(handle);
            own && own->meshAssetPath == kEditorCameraMeshKey) {
            continue;
        }
        ActiveCameraView cameraView;
        if (TryMakeCameraView(scene, Entity(handle, &scene), cameraView)) {
            const Mat4 frame = MakeCameraViewFrame(cameraView.position, cameraView.yawRadians, cameraView.pitchRadians,
                                                   cameraView.rollRadians);
            out.editorCameraMeshes.push_back(
                {static_cast<RenderId>(handle),
                 Mat4::Multiply(frame, Mat4::Scale(Vec3(kEditorCameraMeshScale, kEditorCameraMeshScale,
                                                        kEditorCameraMeshScale))),
                 isSelected(handle)});
        }
    }
}

bool RenderSceneFrame(EngineFrameRenderer& renderer, Scene* scene, const RenderCamera& camera,
                      const FrameRenderConfig& config, float deltaTime)
{
    thread_local FrameScene frame;
    if (!scene) {
        frame.Clear();
        return renderer.RenderFrame(nullptr, camera, config, deltaTime);
    }
    BuildFrameScene(*scene, config, frame);
    return renderer.RenderFrame(&frame, camera, config, deltaTime);
}

size_t PrepareSceneResources(EngineFrameRenderer& renderer, Scene& scene, const FrameRenderConfig& config, size_t from,
                             double budgetMs)
{
    FrameScene frame;
    BuildFrameSceneResources(scene, frame);
    return renderer.PrepareSceneResources(frame, config, from, budgetMs);
}

void PumpSceneResources(EngineFrameRenderer& renderer, Scene* scene, const FrameRenderConfig& config)
{
    if (!scene) {
        renderer.PumpResources(nullptr, config);
        return;
    }
    FrameScene frame;
    BuildFrameSceneResources(*scene, frame);
    renderer.PumpResources(&frame, config);
}

ProbeBakeGeometry CollectProbeBakeGeometry(EngineFrameRenderer& renderer, Scene& scene)
{
    FrameScene frame;
    BuildFrameScene(scene, FrameRenderConfig{}, frame);
    return renderer.CollectProbeBakeGeometry(frame);
}

} // namespace Hephaestus

#include "FrameSync.h"

namespace Hephaestus {

void SyncFrameScene(const FrameScene& frame, RenderScene& scene, const RenderSceneSyncOptions& options)
{
    scene.Begin(frame.key.first, frame.key.second, frame.name ? frame.name : "", options);
    for (const FrameMesh& mesh : frame.meshes) {
        if (!mesh.mesh) continue;
        RenderObjectInput input;
        input.id = mesh.id;
        input.mesh = mesh.mesh;
        input.material = mesh.material;
        input.world = &mesh.world;
        input.model = &mesh.model;
        input.bonePalette = mesh.bonePalette;
        input.hostFlags = (mesh.outlined ? kRenderOutlined : 0u) | (mesh.probeStatic ? 0u : kRenderDynamicBody);
        scene.Upsert(input);
    }
    scene.RemoveMissing();

    RenderSceneDetails& details = scene.Details();
    details.lights.clear();
    for (const FrameLight& light : frame.lights) {
        if (!light.light) continue;
        details.lights.push_back({light.id, *light.light, true, light.position, light.direction, light.right, light.world});
    }
    // The first environment lights the scene, the named one is the sky.
    details.environments.clear();
    if (frame.lightingEnvironment && frame.lightingEnvironment != frame.environment) {
        details.environments.push_back({kNoRenderId, false, *frame.lightingEnvironment});
    }
    if (frame.environment) details.environments.push_back({kNoRenderId, true, *frame.environment});

    details.viewCamera = frame.viewCamera;
    details.cinematicView = frame.cinematicView;
    details.cameras.clear();
    for (const FrameCameraMesh& camera : frame.editorCameraMeshes) {
        details.cameras.push_back({camera.id, {}, true, camera.model});
    }

    details.probeVolumes.clear();
    for (const FrameProbeVolume& volume : frame.probeVolumes) {
        if (volume.volume) details.probeVolumes.push_back({volume.id, *volume.volume, volume.world});
    }
    details.particleEmitters.clear();
    for (const FrameParticleEmitter& emitter : frame.particleEmitters) {
        if (!emitter.materialPath || emitter.materialPath->empty() || emitter.particles.empty()) continue;
        details.particleEmitters.push_back({emitter.id, scene.Intern(*emitter.materialPath), emitter.colorStart,
                                            emitter.colorEnd, emitter.sizeStart, emitter.sizeEnd,
                                            {emitter.particles.begin(), emitter.particles.end()}});
    }
    details.editorIcons.clear();
    for (const FrameEditorIcon& icon : frame.editorIcons) {
        details.editorIcons.push_back({icon.id, icon.kind, icon.position, icon.light != nullptr,
                                       icon.light ? icon.light->color : Vec3(1.0f, 1.0f, 1.0f)});
    }
    scene.End();
}

} // namespace Hephaestus

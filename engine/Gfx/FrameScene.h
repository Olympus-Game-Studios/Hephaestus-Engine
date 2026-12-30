#pragma once

#include "EditorIcon.h"
#include "RenderTypes.h"

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace Hephaestus {

using RenderId = uint32_t;
inline constexpr RenderId kNoRenderId = UINT32_MAX;

/// The model shown for cameras in an editor viewport.
inline constexpr const char* kEditorCameraMeshKey = ".engine/meshes/Camera.glb";
inline constexpr float kEditorCameraMeshScale = 0.3f; // Camera.glb is about a metre long

struct FrameMesh {
    RenderId id = kNoRenderId;
    const RenderMesh* mesh = nullptr;
    const RenderMaterial* material = nullptr;
    Mat4 world = Mat4::Identity();
    Mat4 model = Mat4::Identity();
    std::span<const Mat4> bonePalette;
    const char* name = nullptr;
    bool outlined = false;
    bool probeStatic = false;
};

struct FrameLight {
    RenderId id = kNoRenderId;
    const RenderLight* light = nullptr;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 direction{0.0f, -1.0f, 0.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};
    Mat4 world = Mat4::Identity();
};

struct FrameProbeVolume {
    RenderId id = kNoRenderId;
    const RenderProbeVolume* volume = nullptr;
    Mat4 world = Mat4::Identity();
};

struct FrameParticleEmitter {
    RenderId id = kNoRenderId;
    const std::string* materialPath = nullptr;
    Vec4 colorStart{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 colorEnd{1.0f, 1.0f, 1.0f, 0.0f};
    float sizeStart = 0.1f;
    float sizeEnd = 0.1f;
    std::span<const Particle> particles;
};

struct RenderLens {
    bool depthOfField = false;
    bool motionBlur = false;
    float focalLengthMm = 35.0f;
    float focusDistance = 10.0f;
    float sensorHeightMm = 24.0f;
    float aperture = 2.8f;
    float shutterAngle = 180.0f;
};

struct FrameViewCamera {
    RenderId id = kNoRenderId;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Mat4 world = Mat4::Identity();
    float fovDegrees = 60.0f;
    float viewModelFovDegrees = 0.0f;
    std::optional<RenderLens> lens;
};

struct FrameEditorIcon {
    RenderId id = kNoRenderId;
    EditorIcon kind = EditorIcon::PointLight;
    Vec3 position{0.0f, 0.0f, 0.0f};
    const RenderLight* light = nullptr;
};

struct FrameCameraMesh {
    RenderId id = kNoRenderId;
    Mat4 model = Mat4::Identity();
    bool outlined = false;
};

struct FrameScene {
    std::pair<uint64_t, uint64_t> key{0, 0};
    const char* name = "";
    std::vector<FrameMesh> meshes;
    std::vector<FrameLight> lights;
    const RenderEnvironment* environment = nullptr;
    const RenderEnvironment* lightingEnvironment = nullptr;
    std::vector<FrameProbeVolume> probeVolumes;
    std::vector<FrameParticleEmitter> particleEmitters;
    std::optional<FrameViewCamera> viewCamera;
    bool cinematicView = false;
    std::vector<FrameEditorIcon> editorIcons;
    std::vector<FrameCameraMesh> editorCameraMeshes;

    void Clear()
    {
        key = {0, 0};
        name = "";
        meshes.clear();
        lights.clear();
        environment = nullptr;
        lightingEnvironment = nullptr;
        probeVolumes.clear();
        particleEmitters.clear();
        viewCamera.reset();
        cinematicView = false;
        editorIcons.clear();
        editorCameraMeshes.clear();
    }
};

} // namespace Hephaestus

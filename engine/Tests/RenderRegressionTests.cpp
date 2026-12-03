#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "Gfx/BuiltinMeshes.h"
#include "Gfx/EngineFrameRenderer.h"
#include "Scene/FrameSceneAdapter.h"
#include "Gfx/RenderQuality.h"
#include "Gfx/VulkanDevice.h"
#include "Gfx/VulkanSwapchain.h"
#include "Scene/CharacterComponent.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Scene.h"
#include "Tools/ImageDifference.h"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#include "../../extern/stb_image.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../extern/glfw/deps/stb_image_write.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Hephaestus::EngineFrameRenderer;
using Hephaestus::FrameRenderConfig;
using Hephaestus::RenderCamera;
using Hephaestus::RenderQuality;
using json = nlohmann::json;

namespace {

constexpr int kWidth = 512;
constexpr int kHeight = 288;
constexpr int kSettleFrames = 60;
constexpr float kFrameSeconds = 1.0f / 60.0f;
constexpr int kSkip = 77;

struct Tolerance {
    int threshold = 16;
    double maxDifferingPercent = 0.02;
    double minPsnr = 50.0;
};

struct Setup {
    EngineFrameRenderer& renderer;
    fs::path repoRoot;
    fs::path textures;
    Scene& scene;
    FrameRenderConfig& config;
    RenderCamera& camera;
};

struct Case {
    std::string name;
    std::vector<RenderQuality> tiers;
    bool editorOverlays = false;
    std::function<void(Setup&)> build;
};

const char* TierName(RenderQuality q)
{
    switch (q) {
    case RenderQuality::Low: return "low";
    case RenderQuality::Medium: return "medium";
    case RenderQuality::High: return "high";
    case RenderQuality::Ultra: return "ultra";
    }
    return "unknown";
}

Entity AddMesh(Setup& s, const std::string& name, const std::string& key, Vec3 position, Vec3 scale = Vec3(1, 1, 1),
               Vec3 rotation = Vec3(0, 0, 0))
{
    Entity e = s.scene.CreateEntity(name);
    auto& t = e.GetComponent<TransformComponent>();
    t.position = position;
    t.scale = scale;
    t.rotation = rotation;
    const size_t handle = s.renderer.GetMeshHandle(key);
    auto& mesh = e.AddComponent<MeshRendererComponent>();
    mesh.SetMesh(handle, s.renderer.GetMesh(handle)->bounds, key);
    return e;
}

MaterialComponent& Material(Entity e, Vec3 albedo, float metallic, float roughness)
{
    auto& m = e.AddComponent<MaterialComponent>();
    m.albedo = albedo;
    m.metallic = metallic;
    m.roughness = roughness;
    return m;
}

Entity AddLight(Setup& s, const std::string& name, const LightComponent& light, Vec3 position, Vec3 rotation)
{
    Entity e = s.scene.CreateEntity(name);
    auto& t = e.GetComponent<TransformComponent>();
    t.position = position;
    t.rotation = rotation;
    e.AddComponent<LightComponent>() = light;
    return e;
}

void AddSun(Setup& s, float intensity = 3.0f, bool rayTraced = false)
{
    LightComponent sun = LightComponent::CreateDirectional(Vec3(0, -1, 0), Vec3(1.0f, 0.96f, 0.9f), intensity, true);
    sun.rayTracedShadows = rayTraced;
    AddLight(s, "Sun", sun, Vec3(0, 10, 0), Vec3(-0.9f, -0.6f, 0.0f));
}

EnvironmentComponent& AddEnvironment(Setup& s)
{
    Entity e = s.scene.CreateEntity("Environment");
    auto& env = e.AddComponent<EnvironmentComponent>();
    return env;
}

void Floor(Setup& s, Vec3 albedo = Vec3(0.55f, 0.55f, 0.55f))
{
    Material(AddMesh(s, "Floor", "builtin://cube", Vec3(0, -0.05f, 0), Vec3(18, 0.1f, 18)), albedo, 0.0f, 0.8f);
}

void LookAt(RenderCamera& c, Vec3 eye, Vec3 target)
{
    const Vec3 d = vnorm(vsub(target, eye));
    c.positionX = eye.x;
    c.positionY = eye.y;
    c.positionZ = eye.z;
    c.yawDeg = std::atan2(d.z, d.x) * 180.0f / 3.14159265f;
    c.pitchDeg = std::asin(d.y) * 180.0f / 3.14159265f;
}

void WriteTextures(const fs::path& dir)
{
    fs::create_directories(dir);
    std::vector<unsigned char> checker(128 * 128 * 4);
    std::vector<unsigned char> normal(128 * 128 * 4);
    for (int y = 0; y < 128; ++y) {
        for (int x = 0; x < 128; ++x) {
            unsigned char* c = &checker[(y * 128 + x) * 4];
            const bool on = ((x / 16) + (y / 16)) % 2 == 0;
            c[0] = on ? 220 : 40;
            c[1] = on ? 200 : 60;
            c[2] = on ? 160 : 90;
            c[3] = 255;
            unsigned char* n = &normal[(y * 128 + x) * 4];
            const float phase = std::sin(x * 3.14159265f / 8.0f);
            n[0] = static_cast<unsigned char>(128 + 90 * phase);
            n[1] = 128;
            n[2] = static_cast<unsigned char>(128 + 120 * std::sqrt(std::max(0.0f, 1.0f - 0.5f * phase * phase)));
            n[3] = 255;
        }
    }
    stbi_write_png((dir / "checker.png").string().c_str(), 128, 128, 4, checker.data(), 128 * 4);
    stbi_write_png((dir / "ridges_normal.png").string().c_str(), 128, 128, 4, normal.data(), 128 * 4);
}

void BuildStaticMaterials(Setup& s)
{
    AddEnvironment(s).solidColor = Vec3(0.18f, 0.22f, 0.3f);
    AddSun(s);
    Floor(s);
    for (int row = 0; row < 2; ++row) {
        for (int col = 0; col < 5; ++col) {
            Entity e = AddMesh(s, "Sphere", "builtin://sphere", Vec3(-3.0f + col * 1.5f, 0.6f, 0.8f + row * 1.6f),
                               Vec3(1.1f, 1.1f, 1.1f));
            Material(e, Vec3(0.85f, 0.35f, 0.2f), row == 0 ? 0.0f : 1.0f, 0.1f + col * 0.2f);
        }
    }
    auto& textured = Material(AddMesh(s, "Textured", "builtin://cube", Vec3(-2.0f, 0.75f, -1.4f), Vec3(1.5f, 1.5f, 1.5f),
                                      Vec3(0, 0.6f, 0)),
                              Vec3(1, 1, 1), 0.0f, 0.6f);
    textured.albedoTexturePath = (s.textures / "checker.png").string();
    textured.useAlbedoTexture = true;
    auto& bumped = Material(AddMesh(s, "Normal mapped", "builtin://cube", Vec3(1.5f, 0.75f, -1.4f),
                                    Vec3(1.5f, 1.5f, 1.5f), Vec3(0, -0.4f, 0)),
                            Vec3(0.7f, 0.75f, 0.8f), 0.0f, 0.35f);
    bumped.normalTexturePath = (s.textures / "ridges_normal.png").string();
    bumped.useNormalTexture = true;
    LookAt(s.camera, Vec3(0, 4.0f, 8.0f), Vec3(0, 0.6f, 0.5f));
}

void BuildLocalLights(Setup& s)
{
    AddEnvironment(s).solidColor = Vec3(0.02f, 0.02f, 0.03f);
    Floor(s, Vec3(0.7f, 0.7f, 0.7f));
    Material(AddMesh(s, "Wall", "builtin://cube", Vec3(0, 2.0f, -3.0f), Vec3(10, 4, 0.3f)), Vec3(0.6f, 0.6f, 0.65f),
             0.0f, 0.9f);
    Material(AddMesh(s, "Pillar", "builtin://cube", Vec3(-2.5f, 1.0f, 0.0f), Vec3(0.6f, 2.0f, 0.6f)),
             Vec3(0.8f, 0.8f, 0.8f), 0.0f, 0.6f);
    Material(AddMesh(s, "Ball", "builtin://sphere", Vec3(0.5f, 0.5f, 0.5f)), Vec3(0.9f, 0.9f, 0.9f), 0.0f, 0.4f);
    Material(AddMesh(s, "Block", "builtin://cube", Vec3(3.0f, 0.5f, 0.0f)), Vec3(0.7f, 0.8f, 0.7f), 0.0f, 0.5f);

    LightComponent point = LightComponent::CreatePoint(Vec3(1.0f, 0.55f, 0.25f), 6.0f, 8.0f);
    point.castShadows = true;
    AddLight(s, "Point", point, Vec3(-1.2f, 1.6f, 1.0f), Vec3(0, 0, 0));

    LightComponent spot = LightComponent::CreateSpot(Vec3(0.35f, 0.6f, 1.0f), 12.0f, 12.0f, 0.35f, 0.5f);
    spot.castShadows = true;
    AddLight(s, "Spot", spot, Vec3(3.0f, 4.0f, 2.0f), Vec3(-1.1f, 0.0f, 0.0f));

    LightComponent area;
    area.type = LightType::Area;
    area.color = Vec3(0.9f, 1.0f, 0.85f);
    area.intensity = 4.0f;
    area.range = 6.0f;
    area.areaWidth = 2.0f;
    area.areaHeight = 0.5f;
    AddLight(s, "Area", area, Vec3(0.0f, 3.2f, -1.2f), Vec3(-0.9f, 0.0f, 0.0f));

    Entity holder = AddMesh(s, "Lamp holder", "builtin://cube", Vec3(2.0f, 2.5f, -1.0f), Vec3(0.2f, 0.2f, 0.2f));
    Material(holder, Vec3(0.2f, 0.2f, 0.2f), 0.0f, 0.5f);
    Entity child = AddLight(s, "Child point", LightComponent::CreatePoint(Vec3(0.4f, 1.0f, 0.4f), 3.0f, 4.0f),
                            Vec3(0.0f, -0.6f, 0.4f), Vec3(0, 0, 0));
    s.scene.SetParent(child, holder, false);

    LookAt(s.camera, Vec3(0, 3.0f, 7.5f), Vec3(0, 1.0f, -0.5f));
}

void BuildEnvironment(Setup& s)
{
    auto& env = AddEnvironment(s);
    env.type = EnvironmentComponent::BackgroundType::HDRI;
    env.hdriPath = (s.repoRoot / "assets/textures/hdris/studio_garden_1k.hdr").string();
    env.hdriIntensity = 1.0f;
    env.useAsIBL = true;
    env.post.exposure = 0.3f;
    env.post.contrast = 1.1f;
    env.post.saturation = 0.9f;
    env.post.vignette = 0.35f;
    env.post.bloomIntensity = 0.6f;
    env.post.bloomThreshold = 1.0f;
    Floor(s, Vec3(0.4f, 0.4f, 0.4f));
    const Vec3 tints[3] = {Vec3(0.95f, 0.95f, 0.95f), Vec3(1.0f, 0.78f, 0.34f), Vec3(0.95f, 0.64f, 0.54f)};
    for (int i = 0; i < 3; ++i) {
        Material(AddMesh(s, "Metal", "builtin://sphere", Vec3(-2.4f + i * 1.6f, 0.7f, 0.0f), Vec3(1.4f, 1.4f, 1.4f)),
                 tints[i], 1.0f, 0.05f + i * 0.3f);
    }
    auto& glow = Material(AddMesh(s, "Glow", "builtin://sphere", Vec3(2.6f, 0.6f, 0.6f), Vec3(1.0f, 1.0f, 1.0f)),
                          Vec3(0.1f, 0.1f, 0.1f), 0.0f, 0.5f);
    glow.emissive = Vec3(1.0f, 0.4f, 0.1f);
    glow.emissiveStrength = 8.0f;
    LookAt(s.camera, Vec3(0, 2.0f, 6.5f), Vec3(0, 0.6f, 0));
}

void BuildTransparency(Setup& s)
{
    AddEnvironment(s).solidColor = Vec3(0.25f, 0.3f, 0.38f);
    AddSun(s);
    Floor(s);
    Material(AddMesh(s, "Backdrop", "builtin://cube", Vec3(0, 1.5f, -2.0f), Vec3(8, 3, 0.2f)), Vec3(0.9f, 0.9f, 0.9f),
             0.0f, 0.7f);
    struct Panel { const char* name; MaterialBlendMode mode; Vec3 albedo; float opacity; float x; };
    const Panel panels[] = {
        {"Blend", MaterialBlendMode::AlphaBlend, Vec3(0.2f, 0.5f, 1.0f), 0.45f, -2.7f},
        {"Additive", MaterialBlendMode::Additive, Vec3(1.0f, 0.4f, 0.1f), 0.8f, -0.9f},
        {"Masked", MaterialBlendMode::Masked, Vec3(0.3f, 0.9f, 0.3f), 1.0f, 0.9f},
        {"Multiply", MaterialBlendMode::Multiply, Vec3(0.9f, 0.3f, 0.6f), 1.0f, 2.7f},
    };
    for (const Panel& p : panels) {
        auto& m = Material(AddMesh(s, p.name, "builtin://cube", Vec3(p.x, 1.1f, 0.0f), Vec3(1.4f, 1.8f, 0.1f)),
                           p.albedo, 0.0f, 0.5f);
        m.blendMode = p.mode;
        m.opacity = p.opacity;
        if (p.mode == MaterialBlendMode::Masked) {
            m.albedoTexturePath = (s.textures / "checker.png").string();
            m.useAlbedoTexture = true;
            m.opacityMask = 0.5f;
        }
    }
    Material(AddMesh(s, "Behind", "builtin://sphere", Vec3(-1.8f, 0.8f, -0.8f), Vec3(1.2f, 1.2f, 1.2f)),
             Vec3(0.9f, 0.85f, 0.2f), 0.0f, 0.4f);
    LookAt(s.camera, Vec3(0, 1.8f, 5.5f), Vec3(0, 1.0f, 0));
}

void BuildSkinned(Setup& s)
{
    AddEnvironment(s).solidColor = Vec3(0.2f, 0.22f, 0.26f);
    AddSun(s);
    Floor(s);
    Material(AddMesh(s, "Rest", "builtin://skinned_rest_fixture", Vec3(-1.2f, 0.0f, 0.0f)), Vec3(0.8f, 0.6f, 0.4f),
             0.0f, 0.5f);
    Entity posed = AddMesh(s, "Posed", "builtin://skinned_rest_fixture", Vec3(1.2f, 0.0f, 0.0f));
    Material(posed, Vec3(0.4f, 0.6f, 0.8f), 0.0f, 0.5f);
    auto& character = posed.AddComponent<CharacterComponent>();
    character.runtimeReady = true;
    const Mat4 bend = Mat4::Multiply(Mat4::Translation(Vec3(0, 1, 0)),
                                     Mat4::Multiply(Mat4::RotationZ(0.785398f), Mat4::Translation(Vec3(0, -1, 0))));
    character.bonePalette = {Mat4::Identity(), bend};
    LookAt(s.camera, Vec3(0, 1.6f, 5.0f), Vec3(0, 1.0f, 0));
}

void BuildEditorOverlays(Setup& s)
{
    AddEnvironment(s).solidColor = Vec3(0.16f, 0.17f, 0.19f);
    AddSun(s);
    Entity box = AddMesh(s, "Selected", "builtin://cube", Vec3(0, 0.5f, 0));
    Material(box, Vec3(0.7f, 0.7f, 0.75f), 0.0f, 0.5f);
    Material(AddMesh(s, "Other", "builtin://sphere", Vec3(-2.0f, 0.5f, 0.5f)), Vec3(0.7f, 0.5f, 0.4f), 0.0f, 0.5f);
    AddLight(s, "Bulb", LightComponent::CreatePoint(Vec3(1, 1, 1), 2.0f, 6.0f), Vec3(2.0f, 1.5f, 0.5f), Vec3(0, 0, 0));
    s.config.isEditorMode = true;
    s.config.renderGrid = true;
    s.config.renderGizmo = true;
    s.config.renderBillboards = true;
    s.config.renderOutlines = true;
    s.config.selectedEntity = static_cast<uint32_t>(box);
    s.config.selectedEntities = {static_cast<uint32_t>(box)};
    s.config.gizmoMode = 1;
    LookAt(s.camera, Vec3(3.5f, 3.0f, 5.0f), Vec3(0, 0.5f, 0));
}

void BuildGiProbes(Setup& s)
{
    AddEnvironment(s).solidColor = Vec3(0.05f, 0.06f, 0.08f);
    AddSun(s, 4.0f);
    Floor(s, Vec3(0.8f, 0.8f, 0.8f));
    Material(AddMesh(s, "Red wall", "builtin://cube", Vec3(-2.5f, 1.5f, 0), Vec3(0.2f, 3, 5)), Vec3(0.9f, 0.1f, 0.1f),
             0.0f, 0.9f);
    Material(AddMesh(s, "Green wall", "builtin://cube", Vec3(2.5f, 1.5f, 0), Vec3(0.2f, 3, 5)), Vec3(0.1f, 0.9f, 0.1f),
             0.0f, 0.9f);
    Material(AddMesh(s, "Back wall", "builtin://cube", Vec3(0, 1.5f, -2.5f), Vec3(5, 3, 0.2f)), Vec3(0.8f, 0.8f, 0.8f),
             0.0f, 0.9f);
    Material(AddMesh(s, "Block", "builtin://cube", Vec3(0, 0.6f, 0), Vec3(1.2f, 1.2f, 1.2f)), Vec3(0.9f, 0.9f, 0.9f),
             0.0f, 0.7f);
    Entity volume = s.scene.CreateEntity("Probes");
    volume.GetComponent<TransformComponent>().position = Vec3(0, 1.5f, 0);
    auto& probes = volume.AddComponent<ProbeVolumeComponent>();
    probes.size = Vec3(5, 3, 5);
    probes.hardwareRayTracing = true;
    LookAt(s.camera, Vec3(0, 2.0f, 6.0f), Vec3(0, 1.2f, 0));
}

void BuildPlanarScene(Setup& s, bool rayTraced)
{
    AddEnvironment(s).solidColor = Vec3(0.18f, 0.22f, 0.3f);
    AddSun(s, 3.0f, rayTraced);
    Material(AddMesh(s, "Ground plane", "builtin://plane", Vec3(0, 0, 0), Vec3(8, 1, 8)), Vec3(0.55f, 0.55f, 0.55f),
             0.0f, 0.8f);
    Material(AddMesh(s, "Tilted plane", "builtin://plane", Vec3(-1.6f, 1.2f, 0.4f), Vec3(1.4f, 1, 1.4f),
                     Vec3(0.7f, 0, 0.3f)),
             Vec3(0.3f, 0.5f, 0.8f), 0.0f, 0.6f);
    Material(AddMesh(s, "Upright plane", "builtin://plane", Vec3(1.8f, 1.0f, -0.6f), Vec3(1.4f, 1, 1.4f),
                     Vec3(1.5707964f, 0, 0)),
             Vec3(0.8f, 0.6f, 0.3f), 0.0f, 0.6f);
    Material(AddMesh(s, "Cube", "builtin://cube", Vec3(0.4f, 0.5f, 1.4f)), Vec3(0.75f, 0.75f, 0.75f), 0.0f, 0.5f);
    LookAt(s.camera, Vec3(0, 5.0f, 7.5f), Vec3(0, 0.4f, 0));
}

void BuildPlanarShadows(Setup& s)
{
    BuildPlanarScene(s, false);
}

void BuildPlanarTracedShadows(Setup& s)
{
    BuildPlanarScene(s, true);
}

const std::vector<Case>& Cases()
{
    static const std::vector<Case> cases = {
        {"static_materials", {RenderQuality::High, RenderQuality::Medium}, false, BuildStaticMaterials},
        {"local_lights", {RenderQuality::High, RenderQuality::Medium}, false, BuildLocalLights},
        {"environment", {RenderQuality::High, RenderQuality::Medium}, false, BuildEnvironment},
        {"transparency", {RenderQuality::High, RenderQuality::Medium}, false, BuildTransparency},
        {"skinned", {RenderQuality::High, RenderQuality::Medium}, false, BuildSkinned},
        {"editor_overlays", {RenderQuality::High}, true, BuildEditorOverlays},
        {"gi_probes", {RenderQuality::Ultra}, false, BuildGiProbes},
        {"planar_shadows", {RenderQuality::Low, RenderQuality::Medium, RenderQuality::High}, false, BuildPlanarShadows},
        {"planar_traced_shadows", {RenderQuality::High}, false, BuildPlanarTracedShadows},
    };
    return cases;
}

json StatsJson(const Hephaestus::FrameStats& s)
{
    return {{"drawCalls", s.drawCalls},       {"meshesDrawn", s.meshesDrawn}, {"meshesCulled", s.meshesCulled},
            {"triangles", s.triangles},       {"pointLights", s.pointLights}, {"spotLights", s.spotLights},
            {"localShadowTiles", s.localShadowTiles}};
}

json ProfileJson(const Hephaestus::RenderQualityProfile& p)
{
    return {{"lighting", TierName(p.lighting)}, {"rayTracing", p.rayTracing}};
}

struct Capture {
    std::vector<uint8_t> rgba;
    int width = 0;
    int height = 0;
    json stats;
    json profile;
    std::string error;
};

Capture RenderCase(VulkanDevice& device, VulkanSwapchain& swap, GLFWwindow* window, const fs::path& repoRoot,
                   const fs::path& textures, const Case& c, RenderQuality tier)
{
    Capture out;
    EngineFrameRenderer renderer;
    if (!renderer.Init(&device, &swap, c.editorOverlays)) {
        out.error = "the renderer did not start";
        return out;
    }
    renderer.SetProjectRoot(repoRoot.string());
    renderer.SetRenderQuality(tier);
    Hephaestus::AddBuiltinMeshes(renderer);
    {
        Scene scene;
        FrameRenderConfig config;
        config.isPlaying = !c.editorOverlays;
        RenderCamera camera;
        camera.fovDeg = 55.0f;
        Setup setup{renderer, repoRoot, textures, scene, config, camera};
        c.build(setup);
        if (config.isEditorMode && config.selectedEntity != static_cast<uint32_t>(-1)) {
            float fx = 0, fy = 0, fz = 0;
            camera.GetForwardDirection(fx, fy, fz);
            const Vec3 eye(camera.positionX, camera.positionY, camera.positionZ);
            const Mat4 view = Mat4::LookAt(eye, vadd(eye, Vec3(fx, fy, fz)), Vec3(0, 1, 0));
            const Mat4 projection = Mat4::Perspective(camera.fovDeg * 3.14159265f / 180.0f,
                                                      static_cast<float>(kWidth) / kHeight, camera.nearPlane,
                                                      camera.farPlane);
            Entity selected(static_cast<entt::entity>(config.selectedEntity), &scene);
            renderer.UpdateGizmoState(config.selectedEntity, scene.GetWorldTransform(selected), view, projection, eye,
                                      config.gizmoMode, config.gizmoSpace);
        }
        Hephaestus::PrepareSceneResources(renderer, scene, config);
        const auto start = std::chrono::steady_clock::now();
        do {
            glfwPollEvents();
            Hephaestus::RenderSceneFrame(renderer, &scene, camera, config, kFrameSeconds);
            if (std::chrono::steady_clock::now() - start > std::chrono::seconds(120)) {
                out.error = "resources were still loading after two minutes";
                break;
            }
        } while (renderer.PendingResources() != 0);
        if (out.error.empty()) {
            for (int i = 0; i < kSettleFrames; ++i) {
                glfwPollEvents();
                Hephaestus::RenderSceneFrame(renderer, &scene, camera, config, kFrameSeconds);
            }
            out.stats = StatsJson(renderer.GetLastFrameStats());
            out.profile = ProfileJson(renderer.GetRenderQualityProfile());
            std::string error;
            if (!renderer.RequestFrameCapture(error)) {
                out.error = "capture request failed: " + error;
            } else {
                EngineFrameRenderer::FrameCapture frame;
                bool done = false;
                for (int i = 0; i < 16 && !done; ++i) {
                    Hephaestus::RenderSceneFrame(renderer, &scene, camera, config, kFrameSeconds);
                    done = renderer.PollFrameCapture(frame, error);
                }
                if (!done) out.error = "the capture never completed";
                else if (!error.empty()) out.error = "capture failed: " + error;
                else {
                    out.rgba = std::move(frame.rgba);
                    out.width = static_cast<int>(frame.width);
                    out.height = static_cast<int>(frame.height);
                }
            }
        }
        vkDeviceWaitIdle(device.device);
    }
    renderer.Shutdown();
    return out;
}

std::string DriverVersion(const VkPhysicalDeviceProperties& p)
{
    std::ostringstream s;
    if (p.vendorID == 0x10DE) {
        s << ((p.driverVersion >> 22) & 0x3ff) << '.' << ((p.driverVersion >> 14) & 0xff);
    } else {
        s << VK_API_VERSION_MAJOR(p.driverVersion) << '.' << VK_API_VERSION_MINOR(p.driverVersion) << '.'
          << VK_API_VERSION_PATCH(p.driverVersion);
    }
    return s.str();
}

json Environment(const VkPhysicalDeviceProperties& p)
{
    std::ostringstream api;
    api << VK_API_VERSION_MAJOR(p.apiVersion) << '.' << VK_API_VERSION_MINOR(p.apiVersion) << '.'
        << VK_API_VERSION_PATCH(p.apiVersion);
#if defined(_WIN32)
    const char* os = "Windows";
#elif defined(__APPLE__)
    const char* os = "macOS";
#else
    const char* os = "Linux";
#endif
#ifdef NDEBUG
    const char* build = "Release";
#else
    const char* build = "Debug";
#endif
    const std::time_t now = std::time(nullptr);
    char date[32];
    std::strftime(date, sizeof(date), "%Y-%m-%d", std::gmtime(&now));
    return {{"gpu", p.deviceName}, {"driver", DriverVersion(p)}, {"vulkan", api.str()}, {"os", os},
            {"build", build},      {"date", date}};
}

bool WritePng(const fs::path& file, const std::vector<uint8_t>& rgba, int w, int h, int channels)
{
    fs::create_directories(file.parent_path());
    return stbi_write_png(file.string().c_str(), w, h, channels, rgba.data(), w * channels) != 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: RenderRegressionTests <repoRoot> [--update] [--only <case>] [--out <dir>]\n";
        return 2;
    }
    const fs::path repoRoot = fs::absolute(argv[1]);
    bool update = false;
    std::string only;
    fs::path outDir = fs::temp_directory_path() / "hephaestus_render_regression";
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--update") update = true;
        else if (a == "--only" && i + 1 < argc) only = argv[++i];
        else if (a == "--out" && i + 1 < argc) outDir = fs::absolute(argv[++i]);
    }
    const fs::path goldenDir = repoRoot / "engine/Tests/Fixtures/RenderRegression";
    const fs::path manifestPath = goldenDir / "manifest.json";
    json manifest = json::object();
    if (fs::exists(manifestPath)) {
        std::ifstream in(manifestPath);
        manifest = json::parse(in, nullptr, false);
        if (manifest.is_discarded()) {
            std::cout << "[FAIL] the manifest is not valid JSON: " << manifestPath.string() << '\n';
            return 1;
        }
    } else if (!update) {
        std::cout << "[FAIL] no reference manifest at " << manifestPath.string() << "; run with --update\n";
        return 1;
    }

    if (!glfwInit()) {
        std::cout << "RenderRegressionTests skipped: no window system\n";
        return kSkip;
    }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(kWidth, kHeight, "RenderRegressionTests", nullptr, nullptr);
    uint32_t extensionCount = 0;
    const char** extensions = glfwGetRequiredInstanceExtensions(&extensionCount);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instanceInfo.pApplicationInfo = &app;
    instanceInfo.enabledExtensionCount = extensionCount;
    instanceInfo.ppEnabledExtensionNames = extensions;
    VkInstance instance = VK_NULL_HANDLE;
    if (!window || !extensions || vkCreateInstance(&instanceInfo, nullptr, &instance) != VK_SUCCESS) {
        std::cout << "RenderRegressionTests skipped: no Vulkan instance\n";
        glfwTerminate();
        return kSkip;
    }

    const fs::path textures = outDir / "textures";
    WriteTextures(textures);
    const Tolerance defaults;
    const json tolerance = manifest.value("tolerance", json{{"threshold", defaults.threshold},
                                                            {"maxDifferingPercent", defaults.maxDifferingPercent},
                                                            {"minPsnr", defaults.minPsnr}});
    int failures = 0, passes = 0, skips = 0;
    int exitCode = 0;
    {
        VulkanDevice device;
        VulkanSwapchain swap;
        try {
            device.Init(window, instance);
            swap.Init(device.physicalDevice, device.device, device.surface, window, device.allocator, true);
        } catch (const std::exception& e) {
            std::cout << "RenderRegressionTests skipped: " << e.what() << '\n';
            vkDestroyInstance(instance, nullptr);
            glfwDestroyWindow(window);
            glfwTerminate();
            return kSkip;
        }
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(device.physicalDevice, &props);
        const json environment = Environment(props);
        std::cout << "GPU " << environment["gpu"].get<std::string>() << ", driver "
                  << environment["driver"].get<std::string>() << ", " << environment["build"].get<std::string>()
                  << '\n';
        const bool referenceHardware = update || (manifest.contains("reference") &&
                                                  manifest["reference"].value("gpu", std::string()) ==
                                                      environment["gpu"].get<std::string>() &&
                                                  manifest["reference"].value("driver", std::string()) ==
                                                      environment["driver"].get<std::string>());
        if (!referenceHardware) {
            std::cout << "Not the reference GPU and driver " << manifest.value("reference", json::object()).dump()
                      << ": pictures are compared for information only; frame stats must still match\n";
        }
        if (update) {
            manifest["reference"] = environment;
            manifest["tolerance"] = tolerance;
            manifest["capture"] = {{"width", kWidth}, {"height", kHeight}, {"settleFrames", kSettleFrames},
                                   {"frameSeconds", kFrameSeconds}, {"upscaling", "native"},
                                   {"temporalAntiAliasing", false}};
            if (!manifest.contains("cases")) manifest["cases"] = json::object();
        }

        for (const Case& c : Cases()) {
            if (!only.empty() && only != c.name) continue;
            for (RenderQuality tier : c.tiers) {
                const std::string key = c.name + "." + TierName(tier);
                Capture capture = RenderCase(device, swap, window, repoRoot, textures, c, tier);
                if (!capture.error.empty()) {
                    std::cout << "[FAIL] " << key << ": " << capture.error << '\n';
                    ++failures;
                    continue;
                }
                const std::string image = key + ".png";
                if (update) {
                    if (!WritePng(goldenDir / image, capture.rgba, capture.width, capture.height, 4)) {
                        std::cout << "[FAIL] " << key << ": could not write " << image << '\n';
                        ++failures;
                        continue;
                    }
                    manifest["cases"][key] = {{"image", image},           {"width", capture.width},
                                              {"height", capture.height}, {"profile", capture.profile},
                                              {"stats", capture.stats}};
                    std::cout << "[UPDATED] " << key << '\n';
                    ++passes;
                    continue;
                }
                const json* entry = manifest["cases"].contains(key) ? &manifest["cases"][key] : nullptr;
                if (!entry) {
                    std::cout << "[FAIL] " << key << ": no reference; run with --update\n";
                    ++failures;
                    continue;
                }
                if ((*entry)["profile"] != capture.profile) {
                    std::cout << "[SKIP] " << key << ": this GPU resolves the tier to " << capture.profile.dump()
                              << ", the reference was " << (*entry)["profile"].dump() << '\n';
                    ++skips;
                    continue;
                }
                bool ok = true;
                if ((*entry)["stats"] != capture.stats) {
                    std::cout << "[FAIL] " << key << ": frame stats " << capture.stats.dump() << " differ from "
                              << (*entry)["stats"].dump() << '\n';
                    ok = false;
                }
                int w = 0, h = 0, n = 0;
                const fs::path goldenFile = goldenDir / (*entry)["image"].get<std::string>();
                stbi_uc* golden = stbi_load(goldenFile.string().c_str(), &w, &h, &n, 4);
                if (!golden || w != capture.width || h != capture.height) {
                    std::cout << "[FAIL] " << key << ": reference " << goldenFile.string()
                              << (golden ? " has a different size" : " could not be read") << '\n';
                    if (golden) stbi_image_free(golden);
                    ++failures;
                    continue;
                }
                const Hephaestus::ImageDifference d = Hephaestus::CompareImages(
                    golden, capture.rgba.data(), w, 4, 0, 0, w, h, tolerance["threshold"].get<int>(), true);
                stbi_image_free(golden);
                const bool pictureOk = d.psnr >= tolerance["minPsnr"].get<double>() &&
                                       d.differingPercent <= tolerance["maxDifferingPercent"].get<double>();
                std::cout << "  " << key << ": PSNR " << d.psnr << " dB, " << d.differingPercent
                          << "% over " << tolerance["threshold"].get<int>() << ", largest " << d.largestChannelDifference
                          << ", mean " << d.meanAbsolute << '\n';
                if (!pictureOk) {
                    WritePng(outDir / (key + ".actual.png"), capture.rgba, w, h, 4);
                    WritePng(outDir / (key + ".diff.png"), d.amplified, w, h, 3);
                    std::cout << (referenceHardware ? "[FAIL] " : "[WARN] ") << key
                              << ": the picture moved past the tolerance; see "
                              << (outDir / (key + ".diff.png")).string() << '\n';
                    if (referenceHardware) ok = false;
                }
                if (ok) {
                    std::cout << "[PASS] " << key << '\n';
                    ++passes;
                } else {
                    ++failures;
                }
            }
        }
        swap.Cleanup();
        device.Cleanup();
    }
    vkDestroyInstance(instance, nullptr);
    glfwDestroyWindow(window);
    glfwTerminate();

    if (update && failures == 0) {
        std::ofstream out(manifestPath);
        out << manifest.dump(2) << '\n';
    }
    std::cout << passes << " passed, " << failures << " failed, " << skips << " skipped\n";
    if (failures) exitCode = 1;
    else if (passes == 0 && skips > 0) exitCode = kSkip;
    return exitCode;
}

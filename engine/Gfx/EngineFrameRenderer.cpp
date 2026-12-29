/**
 * @file EngineFrameRenderer.cpp
 * @brief Implementation of the shared frame rendering system.
 */

#include "../Assets/MeshLod.h"
#include "EngineFrameRenderer.h"
#include "RenderProfiling.h"
#include "RendererDiagnostics.h"
#include "../Assets/MeshSettings.h"
#include "VulkanDevice.h"
#include "VulkanSwapchain.h"
#include "VulkanPipeline.h"
#include "Vertex.h"
#include "../Assets/MeshAsset.h"
#include "../Scene/Components.h"
#include "../Render/RenderScene.h"
#include "../UI/HephaestusUI/Rendering/VulkanHUIRenderer.h"
#include "RenderTargets.h"
#include "Screenshots.h"

#include <nlohmann/json.hpp>
#include "../Scene/MaterialLayersJson.h"

#include <iostream>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <array>
#include <algorithm>
#include <numeric>
#include <tuple>
#include <deque>
#include <filesystem>
#include <optional>
#include <cassert>
#include <atomic>
#include <thread>

namespace Hephaestus {

// ============================================================================
// UBO Structures (must match main.cpp and shader layouts)
// ============================================================================

struct alignas(16) UniformBufferObject {
    Mat4 view;
    Mat4 proj;
    Vec3 viewPos;
    float shadingMode; // 0 = Lit, 1 = Unlit, 2 = Levels view, 3 = Light cost view
    float time;        // seconds since the renderer started (material graph Time)
    float mipBias;     // material textures: log2(drawn / output size) while upscaling
    float padding[2];
};

// MaterialUBO: StandardMaterialCompiler.h

constexpr VkDeviceSize kBoneUboSize = kSkinBoneUboSize;
constexpr float kLightIconHalfExtent = 0.045f; // fraction of the viewport half-height

// Layout must match shaders/shadowmap_masked.vert:MaskedShadowPush (128 bytes, the guaranteed push constant size).
// The instance row supplies the model matrix.
// Layout must match shaders/outline.frag:OutlineEdgePush.
struct OutlineEdgePushConstants {
    float color[4];
    float depthFromView[4];
};

struct MaskedShadowPushConstants {
    Mat4 lightViewProj;
    float reserved[12];
    uint32_t albedoTextureIndex;
    float opacity;
    float clipThreshold;
    float worldTextureScale;
};
static_assert(sizeof(MaskedShadowPushConstants) == 128);

static VkShaderModule LoadSpvModule(VkDevice device, const std::string& name) {
    const std::string candidates[] = {
        "shaders/" + name,
        "../shaders/" + name,
        "build/Release/shaders/" + name,
        "../build/Release/shaders/" + name
    };
    for (const auto& path : candidates) {
        std::ifstream file(path, std::ios::ate | std::ios::binary);
        if (!file.is_open()) continue;
        const size_t fileSize = static_cast<size_t>(file.tellg());
        std::vector<char> code(fileSize);
        file.seekg(0);
        file.read(code.data(), static_cast<std::streamsize>(fileSize));
        file.close();
        VkShaderModuleCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        createInfo.codeSize = code.size();
        createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
        VkShaderModule module = VK_NULL_HANDLE;
        if (Hephaestus::CreateShaderModuleCounted(device, &createInfo, nullptr, &module) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return module;
    }
    return VK_NULL_HANDLE;
}

struct ToneMapPush {
    uint32_t outputIsSrgb;
    float exposure;
    float contrast;
    float saturation;
    float colorFilter[4];
    float viewportSize[2];
    float vignette;
    float grain;
    float scanlines;
    float time;
    float bloomIntensity;
    float lensRadius;
    float lensDistortion;
    float lensAberration;
    float lensEdge;
    float lensRing;
    float lensOpacity;
    float lensReticle;
    float sceneScale[2];
    uint32_t sceneIsHistory;
};
static_assert(sizeof(ToneMapPush) == 100, "ToneMapPush must match tonemap.frag");

struct BloomPush {
    float sourceTexel[2];
    float threshold;
    float knee;
    float radius;
    uint32_t mode;
    float sourceScale[2];
};
static_assert(sizeof(BloomPush) == 32, "BloomPush must match bloom.comp");
constexpr uint32_t kBloomMaxMips = 6;

// Inverse of tonemap.frag, so the display-referred clear color shows unchanged after tone mapping.
static float DisplayToSceneLinear(float display) {
    const float toned = std::min(std::pow(std::clamp(display, 0.0f, 1.0f), 2.2f), 0.999f);
    return toned / (1.0f - toned);
}

static void DestroyPipeline(VkDevice device, VkPipeline& pipeline) {
    if (pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, pipeline, nullptr);
        pipeline = VK_NULL_HANDLE;
    }
}

static void DestroyPipelineLayout(VkDevice device, VkPipelineLayout& layout) {
    if (layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, layout, nullptr);
        layout = VK_NULL_HANDLE;
    }
}

constexpr uint32_t kUniformLights = 16;        // of each kind in LightingUBO
constexpr uint32_t kGridCellsPerAxis = 32;
constexpr uint32_t kGridReferences = 1u << 18; // light indices in the light grid's cells

struct LightingUBO {
    Mat4 dirLightViewProj;
    Vec4 dirShadowParams;
    Vec4 dirLightDirIntensity;
    Vec4 dirLightColor;
    Vec4 ambientColorIntensity;
    Vec4 environmentReflectionParams;
    
    struct { float x, y, z, range; } pointLightPositions[16];
    struct { float r, g, b, intensity; } pointLightColors[16];
    struct { float constant, linear, quadratic, addsToBakedLight; } pointLightAttenuation[16];
    struct { float x, y, z, range; } spotLightPositions[16];
    struct { float x, y, z, innerAngle; } spotLightDirections[16];
    struct { float r, g, b, intensity; } spotLightColors[16];
    struct { float constant, linear, quadratic, outerAngle; } spotLightAttenuation[16];
    
    int pointLightCount;
    int spotLightCount;
    int cascadeCount;
    float secondaryView; // 1: a camera view; the cascades follow the main camera, so it picks one by position
    
    // CSM cascade data (appended to preserve existing layout offsets)
    Mat4 cascadeViewProj[4];
    Vec4 cascadeSplits;  // view-space far plane for each cascade
    Vec4 skyIrradianceSH[9];
    Vec4 cascadeTexelWorld;  // world-space size of one shadow texel per cascade
    Vec4 cascadeDepthRange;  // light-space depth range per cascade, to turn world biases into depth
    Vec4 shadowBiasWorld;    // x = extra depth bias, y = extra normal offset (metres), z = tan(sun half angle), w = 1 when ray traced
    Mat4 localShadowViewProj[32];  // atlas tiles, see createShadowTarget
    Vec4 pointShadowParams[16];    // x = first of six tiles (+X,-X,+Y,-Y,+Z,-Z), -1 unshadowed or -2 ray traced, y = shadow strength, z = far, w = tan(half fov)
    Vec4 spotShadowParams[16];     // x = tile, -1 unshadowed or -2 ray traced, y = shadow strength, z = far, w = tan(half fov)
    // Read only by Material Graph programs compiled before the light grid, which keep their offsets: a scale of 0 sends
    // every pixel to the first tile, which names all of the lights above (bit i: point light i, bit 16 + i: spot light i).
    Vec4 oldLightTileScale;
    uint32_t oldLightTiles[576];
    Vec4 rayReflectionParams;      // x = 0 off, 1 mirror, 2 glossy; y = mirror roughness cutoff; z = glossy cutoff; w = frame number
    Mat4 previousViewProj;         // the camera of the view's previous frame (screen-space reflections)
    Vec4 ssrParams;                // x = 1 when screen-space reflections run, y = near plane, z = far plane
    Vec4 ssrHistoryScale;          // xy = part of the previous frame's image that was drawn
    Vec4 lightGridMin;             // xyz = world corner, w = 1 when the grid holds the frame's lights
    Vec4 lightGridCells;           // xyz = cells along each axis, w = cell size
};

static bool MeshAllowsHiddenEditorOutline(const RenderObject& object,
                                          const FrameRenderConfig& config)
{
    return !object.Has(kRenderVisible)
        && object.Has(kRenderShowHiddenOutline)
        && config.isEditorMode
        && !config.isPlaying;
}

static bool ContainsEntityId(const std::vector<uint32_t>& ids, uint32_t id)
{
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

// editorHiddenEntities is sorted (EditorContext::EditorHiddenIdsForRender) and can hold most of a scene while isolating.
static bool ContainsSortedEntityId(const std::vector<uint32_t>& ids, uint32_t id)
{
    return std::binary_search(ids.begin(), ids.end(), id);
}

static bool IsEditorEntityVisible(uint32_t entityId,
                                  const FrameRenderConfig& config)
{
    if (!config.isEditorMode || config.isPlaying) {
        return true;
    }
    if (ContainsSortedEntityId(config.editorHiddenEntities, entityId)) {
        return false;
    }
    return config.editorIsolatedEntities.empty() ||
           ContainsEntityId(config.editorIsolatedEntities, entityId);
}

constexpr const char* kEditorCameraMeshKey = ".engine/meshes/Camera.glb";
constexpr float kEditorCameraMeshScale = 0.3f; // Camera.glb is about a metre long

// Cameras that show the built-in camera mesh in the editor, posed by their view (the mesh's lens is +X). Cameras
// made before this carry the mesh as their own hidden-in-game MeshRenderer and are left to draw it themselves.
static std::vector<std::pair<uint32_t, Mat4>> EditorCameraMeshes(const RenderScene& scene, const FrameRenderConfig& config)
{
    std::vector<std::pair<uint32_t, Mat4>> out;
    if (!config.isEditorMode || config.isPlaying || !config.renderBillboards) {
        return out;
    }
    for (const RenderCameraEntity& camera : scene.Cameras()) {
        if (!camera.camera.showEditorMesh || !IsEditorEntityVisible(camera.entityId, config) ||
            camera.hasOwnEditorMesh || !camera.viewValid) {
            continue;
        }
        const ActiveCameraView& cameraView = camera.view;
        const Mat4 frame = Hephaestus::MakeCameraViewFrame(cameraView.position, cameraView.yawRadians,
                                                           cameraView.pitchRadians, cameraView.rollRadians);
        out.emplace_back(camera.entityId, Mat4::Multiply(frame, Mat4::Scale(Vec3(kEditorCameraMeshScale, kEditorCameraMeshScale,
                                                                                kEditorCameraMeshScale))));
    }
    return out;
}

static bool MeshIncludedInIdPick(const RenderObject& object, const FrameRenderConfig& config)
{
    if (!IsEditorEntityVisible(object.entityId, config) ||
        ContainsEntityId(config.editorLockedEntities, object.entityId)) {
        return false;
    }
    if ((config.isPlaying && object.Has(kRenderHideInGame)) || object.Has(kRenderToTarget)) {
        return false;
    }
    if (object.Has(kRenderVisible)) {
        return true;
    }
    return MeshAllowsHiddenEditorOutline(object, config);
}

// ============================================================================
// RenderCamera Implementation
// ============================================================================

void RenderCamera::GetForwardDirection(float& outX, float& outY, float& outZ) const 
{
    constexpr float DEG_TO_RAD = 3.1415926535f / 180.0f;
    float yawR = yawDeg * DEG_TO_RAD;
    float pitchR = pitchDeg * DEG_TO_RAD;
    outX = std::cos(yawR) * std::cos(pitchR);
    outY = std::sin(pitchR);
    outZ = std::sin(yawR) * std::cos(pitchR);
}

bool EngineFrameRenderer::SupportsWireframe() const
{
    return m_pipeline && m_pipeline->HasWireframePipeline();
}

// ============================================================================
// EngineFrameRenderer Implementation
// ============================================================================

const StandardFeatures& StandardFidelityFeatures()
{
    static constexpr StandardFeatures features{&StandardRendererProfile, true, false, false};
    return features;
}

const StandardFeatures& StandardPerformanceFeatures()
{
    static constexpr StandardFeatures features{&StandardPerformanceRendererProfile, false, true, true};
    return features;
}

EngineFrameRenderer::EngineFrameRenderer(const StandardFeatures& features) : m_features(features) {}

EngineFrameRenderer::~EngineFrameRenderer()
{
    Shutdown();
}

static bool FindShadowCastingSun(const RenderScene* scene, Vec3& outDirection);

nlohmann::json EngineFrameRenderer::DescribeState(bool detailed) const
{
    nlohmann::json state = DescribeRendererState(*this, detailed);
    state["renderer"] = {{"id", Profile().id}, {"name", Profile().name}};
    state["quality"] = QualityToJson(m_quality);
    if (m_swapchain) {
        const VkExtent2D scene = SceneExtent();
        state["renderTargets"] = {{"sunShadowAtlas", m_targets.sunAtlas},
                                  {"localShadowTile", m_targets.localTile},
                                  {"probeSunMap", m_targets.probeSun},
                                  {"bloom", m_targets.bloom},
                                  {"temporalHistory", m_history.Exists()},
                                  {"motionVectors", m_motion.View() != VK_NULL_HANDLE},
                                  {"upscaler", m_fsr.Mode() == FsrMode::Fsr1   ? "fsr1"
                                               : m_fsr.Mode() == FsrMode::Fsr3 ? "fsr3"
                                                                               : "engine"},
                                  {"postEffects", m_post.Exists()},
                                  {"sceneColorBytesPerPixel", m_swapchain->hdrFormat == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4},
                                  {"sceneWidth", scene.width},
                                  {"sceneHeight", scene.height}};
    }
    const Hephaestus::RayTracingMemory traced = m_probeGI.TracingMemory();
    state["rayTracing"] = {{"traced", m_probeGI.SceneTraced()},
                           {"instances", traced.places},
                           {"meshes", traced.meshes},
                           {"posedMeshes", traced.posed},
                           {"bytes",
                            {{"meshStructures", traced.meshStructures},
                             {"posedStructures", traced.posedStructures},
                             {"posedVertices", traced.posedVertices},
                             {"sceneStructures", traced.sceneStructures},
                             {"instances", traced.instances},
                             {"scratch", traced.scratch},
                             {"total", traced.Total()}}}};
    return state;
}

nlohmann::json EngineFrameRenderer::SummarizeProfile(uint64_t firstFrame, uint64_t frameCount) const
{
    return SummarizeRendererProfile(*this, firstFrame, frameCount);
}

void EngineFrameRenderer::SetOptimizations(const RendererOptimizations& optimizations)
{
    m_visibilityMode = optimizations.visibility;
    m_shadowCullingMode = optimizations.shadowCulling;
    m_instancingEnabled = optimizations.instancing;
    m_materialCacheEnabled = optimizations.materialCache;
}

VkExtent2D EngineFrameRenderer::SceneExtent() const
{
    // Camera views are drawn at the size asked for.
    return m_outerSwapchain || m_picture.scene.width == 0 ? m_swapchain->extent : m_picture.scene;
}

void EngineFrameRenderer::SetQuality(const RendererQualitySettings& quality)
{
    const uint32_t previousTextureSize = m_quality.maxTextureSize;
    m_quality = quality;
    m_quality.rayTracing = quality.rayTracing && m_rayTracingStarted;
    m_dynamicScale = static_cast<float>(m_quality.renderScale);
    m_view.hasPrevious = false;
    m_probeGI.SetQuality(m_quality.globalIllumination, m_quality.rayTracing, probeGridCounts());
    if (m_pipeline && (m_pipeline->constants.extendedLighting != VK_FALSE) != extendedLightingWanted()) {
        m_swapchainDirty = true; // every surface pipeline is rebuilt before the next frame draws
    }
    // Scripts can cap textures on their own (Graphics.setMaxTextureSize): only a change of this setting replaces that.
    if (m_quality.maxTextureSize != previousTextureSize) SetMaxMaterialTextureSize(m_quality.maxTextureSize);
    m_targetsStale = true;
}

void EngineFrameRenderer::beginPicture()
{
    const VkExtent2D full = m_swapchain->extent;
    double scale = 1.0;
    if (m_scaled) {
        scale = m_quality.renderScale;
        if (m_quality.dynamicResolution) {
            const FrameSample* gpu = LatestGpuSample();
            if (m_dynamicCooldown > 0) {
                --m_dynamicCooldown; // the last change has not reached the measured frames yet
            } else if (gpu && gpu->gpuFrameMs > 0.0f) {
                m_dynamicScale = NextRenderScale(m_dynamicScale, gpu->gpuFrameMs, static_cast<float>(m_quality.targetFps),
                                                 static_cast<float>(std::min(m_quality.minimumRenderScale, m_quality.renderScale)),
                                                 static_cast<float>(m_quality.renderScale));
                m_dynamicCooldown = 6;
            }
            scale = m_dynamicScale;
        }
    }
    m_picture = {};
    m_picture.scene = scale >= 1.0 ? full
                                   : VkExtent2D{std::max(1u, static_cast<uint32_t>(full.width * scale)),
                                                std::max(1u, static_cast<uint32_t>(full.height * scale))};
    // FSR 1 only enlarges; FSR 3.1 also smooths at full size.
    m_picture.fsr = m_fsr.Mode() == FsrMode::Fsr1 && scale >= 1.0 ? FsrMode::Off : m_fsr.Mode();
    m_picture.accumulate = m_quality.temporal && m_history.Exists() && m_picture.fsr != FsrMode::Fsr3;
    m_picture.resolved = m_picture.accumulate && m_picture.fsr == FsrMode::Off ? full : m_picture.scene;
    if (m_scaled && (m_picture.accumulate || m_picture.fsr == FsrMode::Fsr3)) {
        const uint32_t output = m_picture.fsr == FsrMode::Fsr3 ? full.width : m_picture.resolved.width;
        m_picture.jitter =
            FrameJitter(m_renderedFrameCount, FsrUpscaler::JitterPhaseCount(m_picture.scene.width, output));
    }
}

EngineFrameRenderer::FramePicture EngineFrameRenderer::viewPicture() const
{
    if (!m_outerSwapchain) return m_picture;
    FramePicture picture;
    picture.scene = picture.resolved = m_swapchain->extent;
    picture.accumulate = m_quality.temporal && m_history.Exists();
    return picture;
}

UpscalingStatus EngineFrameRenderer::GetUpscalingStatus() const
{
    UpscalingStatus status;
    if (m_swapchain) {
        const VkExtent2D scene = SceneExtent();
        status.width = scene.width;
        status.height = scene.height;
        status.scale = static_cast<float>(scene.width) / static_cast<float>(std::max(m_swapchain->extent.width, 1u));
    }
    status.fsr3Available = FsrUpscaler::Fsr3Installed() && !m_fsr.Fsr3Failed();
    status.upscaler = UpscalerName(m_quality.upscaler == Upscaler::Fsr3 && !status.fsr3Available ? Upscaler::Engine
                                                                                                 : m_quality.upscaler);
    return status;
}

uint32_t EngineFrameRenderer::rayReflectionMode() const
{
    return m_probeGI.HardwareRayTracingAvailable() && m_quality.rayTracing ? m_quality.rayTracedReflections : 0;
}

bool EngineFrameRenderer::extendedLightingWanted() const
{
    return rayReflectionMode() != 0 || m_quality.screenSpaceReflections || m_sceneExtends ||
           (m_probeGI.HardwareRayTracingAvailable() && m_quality.rayTracing && (m_quality.dynamicGi != 0 || m_lightsTrace));
}

Cell EngineFrameRenderer::probeGridCounts() const
{
    if (m_quality.dynamicGi == 0) return {0, 0, 0};
    return m_quality.dynamicGi == 1 ? Cell{24, 12, 24} : Cell{32, 16, 32};
}

EngineFrameRenderer::RenderTargets EngineFrameRenderer::neededTargets(const RenderScene* scene) const
{
    // Shadow maps, the probe sun map and bloom exist only while the scene uses them.
    bool sun = false, local = false, probeSun = false, bloom = false;
    if (scene) {
        for (const RenderLight& light : scene->Lights()) {
            if (!light.light.enabled || !light.light.castShadows) continue;
            if (light.light.type == LightType::Directional) sun = true;
            if (light.light.type == LightType::Point && m_quality.shadowedPointLights > 0) local = true;
            const bool cone = light.light.type == LightType::Spot || light.light.type == LightType::Area;
            if (cone && m_quality.shadowedSpotLights > 0) local = true;
        }
        for (const RenderProbeVolume& volume : scene->ProbeVolumes()) {
            probeSun |= sun && volume.volume.enabled && !volume.volume.bakePath.empty();
        }
        const EnvironmentComponent* environment = scene->Environment();
        bloom = environment && environment->post.bloomIntensity > 0.0f;
    }
    RenderTargets needed;
    if (sun && m_quality.sunShadowCascades > 0) needed.sunAtlas = m_quality.sunShadowResolution;
    if (local && m_quality.shadowedPointLights + m_quality.shadowedSpotLights > 0) {
        needed.localTile = m_quality.localShadowResolution;
    }
    needed.probeSun = probeSun && m_quality.globalIllumination;
    needed.bloom = bloom && m_quality.bloom;
    const bool smaller = m_quality.renderScale < 1.0 || m_quality.dynamicResolution;
    if (m_scaled && m_quality.upscaler == Upscaler::Fsr1 && smaller) needed.fsr = FsrMode::Fsr1;
    if (m_scaled && m_quality.upscaler == Upscaler::Fsr3 && (smaller || m_quality.temporal) && !m_fsr.Fsr3Failed()) {
        needed.fsr = FsrMode::Fsr3;
    }
    const bool accumulate = m_quality.temporal && needed.fsr != FsrMode::Fsr3;
    needed.history = accumulate || screenSpaceReflectionsWanted();
    bool motionBlur = false;
    if (m_scaled && scene) {
        // Every camera's lens, not only the active one's: a cut to another shot must not wait for the GPU.
        for (const RenderCameraEntity& camera : scene->Cameras()) {
            needed.post |= camera.camera.depthOfField || camera.camera.motionBlur;
            motionBlur |= camera.camera.motionBlur;
        }
    }
    needed.motion = accumulate || needed.fsr == FsrMode::Fsr3 || motionBlur;
    return needed;
}

void EngineFrameRenderer::updateRenderTargets(const RenderScene* scene, bool exact)
{
    RenderTargets needed = neededTargets(scene);
    if (!exact) {
        if (!needed.sunAtlas) needed.sunAtlas = m_targets.sunAtlas;
        if (!needed.localTile) needed.localTile = m_targets.localTile;
        needed.probeSun |= m_targets.probeSun;
        needed.bloom |= m_targets.bloom;
        needed.motion |= m_targets.motion;
        needed.post |= m_targets.post;
    }
    if (needed == m_targets) return;
    vkDeviceWaitIdle(m_device->device);
    const bool shadowPass = m_directionalShadow.pipeline != VK_NULL_HANDLE; // without it nothing could fill them
    if (needed.sunAtlas != m_targets.sunAtlas) {
        destroyShadowTarget(m_directionalShadow);
        if (shadowPass && needed.sunAtlas && !createShadowTarget(m_directionalShadow, needed.sunAtlas, needed.sunAtlas)) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create the sun shadow map (the sun casts no shadows)\n";
        }
    }
    if (needed.localTile != m_targets.localTile) {
        destroyShadowTarget(m_localShadow);
        m_shadowTiles.Clear();
        if (shadowPass && needed.localTile &&
            !createShadowTarget(m_localShadow, needed.localTile * kLocalShadowColumns, needed.localTile * kLocalShadowRows)) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create point/spot shadow atlas (those lights will be unshadowed)\n";
        }
        m_localShadow.resolution = needed.localTile;
    }
    if (needed.probeSun != m_targets.probeSun) {
        m_probeGI.ReleaseSunMap();
        if (shadowPass && needed.probeSun && !m_probeGI.InitSunMap(m_directionalShadow.renderPass)) {
            m_probeGI.ReleaseSunMap();
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create the probe sun map (probes see the sun unoccluded)\n";
        }
    }
    for (size_t i = 0; i < m_descriptorSets.size(); ++i) writeShadowDescriptors(i);
    if (needed.bloom != m_targets.bloom && m_toneMap.descriptorSet) {
        cleanupBloomResources();
        if (needed.bloom && !createBloomResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create bloom resources\n";
        }
        writeBloomDescriptor();
    }
    const bool pictureChanged = needed.history != m_targets.history || needed.motion != m_targets.motion ||
                                needed.fsr != m_targets.fsr || needed.post != m_targets.post;
    m_targets = needed; // also after a failure: the feature stays off instead of being retried every frame
    if (!pictureChanged || !m_toneMap.descriptorSet) return;
    updatePictureResources();
    if (needed.fsr == FsrMode::Fsr3 && m_fsr.Fsr3Failed()) {
        std::cerr << "[EngineFrameRenderer] FSR 3.1 is unavailable; the engine's upscaler is used\n";
        updateRenderTargets(scene, exact); // what the engine's own accumulation needs instead
    }
}

bool EngineFrameRenderer::Init(const RendererCreateInfo& info)
{
    if (m_initialized) {
        std::cerr << "[EngineFrameRenderer] Already initialized\n";
        return false;
    }
    m_editorOverlays = info.editorOverlays;
    m_assetChangeChecks = info.assetChangeChecks;
    
    if (!info.device || !info.target) {
        std::cerr << "[EngineFrameRenderer] Invalid device or swapchain\n";
        return false;
    }
    
    m_device = info.device;
    m_swapchain = info.target;
    m_deviceLost = false;
    m_rayTracingStarted = m_features.rayTracing && info.quality.rayTracing;
    m_quality = info.quality;
    m_quality.rayTracing = m_rayTracingStarted;
    m_dynamicScale = static_cast<float>(m_quality.renderScale);
    m_maxMaterialTextureSize = m_quality.maxTextureSize;
    m_targets = {};
    m_targetsStale = false;
    m_meshes.Init(m_device, m_editorOverlays,
                  {[this](MeshGPU& mesh) { allocateSkinnedBoneDescriptor(mesh); },
                   [this](MeshGPU& mesh) {
                       m_probeGI.ForgetMesh(mesh.vertexBuffer.buffer);
                       if (mesh.boneDescriptorSet != VK_NULL_HANDLE && m_skinned.bonePool != VK_NULL_HANDLE) {
                           vkFreeDescriptorSets(m_device->device, m_skinned.bonePool, 1, &mesh.boneDescriptorSet);
                           mesh.boneDescriptorSet = VK_NULL_HANDLE;
                       }
                   }},
                  m_jobs);
    m_meshes.SetMakeLevels(m_quality.meshDetailError > 0);
    if (const char* prepare = std::getenv("HEPHAESTUS_PIPELINE_PREPARE"); prepare && *prepare) {
        m_pipelinePrepareThreads = std::max(0, std::atoi(prepare)); // 0: build at first draw, as before A5.1
    }

    m_probeGI.SetQuality(m_quality.globalIllumination, m_quality.rayTracing, probeGridCounts());
    if (!m_probeGI.Init(m_device, m_rayTracingStarted)) {
        std::cerr << "[EngineFrameRenderer] Failed to create probe GI layouts\n";
        return false;
    }
    {
        // Materials are evaluated against what this renderer uses of the device.
        Hephaestus::DeviceProfile deviceProfile = DescribeDevice(*m_device);
        if (!m_probeGI.HardwareRayTracingAvailable()) {
            deviceProfile.capabilities &= ~uint32_t(Hephaestus::DeviceCapability::RayQuery);
        }
        m_materialAssets.SetCompatibilityTarget(Profile(), deviceProfile, {});
    }
    
    // Create render resources
    if (!createPipeline()) {
        std::cerr << "[EngineFrameRenderer] Failed to create pipeline\n";
        return false;
    }
    if (!createSkinnedBoneLayout()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create skinned bone layout\n";
    }
    
    if (!createSyncObjects()) {
        std::cerr << "[EngineFrameRenderer] Failed to create sync objects\n";
        return false;
    }
    
    if (!createCommandBuffers()) {
        std::cerr << "[EngineFrameRenderer] Failed to create command buffers\n";
        return false;
    }
    
    if (!createUniformBuffers()) {
        std::cerr << "[EngineFrameRenderer] Failed to create uniform buffers\n";
        return false;
    }
    
    // Create dummy texture for unbound texture slots (1x1 white pixel)
    if (!m_dummyTexture.CreateSolidColor(m_device->allocator, m_device->device,
                                          m_device->physicalDevice, m_device->commandPool,
                                          m_device->graphicsQueue, 0xFFFFFFFF)) {
        std::cerr << "[EngineFrameRenderer] Failed to create dummy texture\n";
        return false;
    }
    
    // Initialize default material texture slot (slot 0) using the dummy texture
    {
        MaterialTextureSlot defaultSlot;
        defaultSlot.texture = {}; // Not owned, the dummy texture is managed separately
        defaultSlot.descriptor.sampler = m_dummyTexture.sampler;
        defaultSlot.descriptor.imageView = m_dummyTexture.imageView;
        defaultSlot.descriptor.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        defaultSlot.key = "__default__";
        defaultSlot.valid = false; // Do not destroy this slot's texture (it's the dummy)
        m_materialTextureSlots.push_back(std::move(defaultSlot));
        m_defaultMaterialTextureSlot = 0;
    }
    resetMaterialRegistry();
    
    if (!createShadowResources()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create shadow resources (shadows will be disabled)\n";
        destroyShadowResources();
    } else if (!createSkinnedShadowPipeline()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create skinned shadow pipeline\n";
    }
    updateRenderTargets(nullptr, true); // before the descriptor sets that name them

    if (!createDescriptorSets()) {
        std::cerr << "[EngineFrameRenderer] Failed to create descriptor sets\n";
        return false;
    }
    if (!createSkinnedMainPipelines()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create skinned mesh pipelines\n";
    }
    if (m_directionalShadow.pipeline && !createMaskedShadowPipeline()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create masked shadow pipeline (cutouts cast solid shadows)\n";
    }
    if (!createRenderTargetPipeline()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create the render target pipeline (render targets stay empty)\n";
    }
    if (!createToneMapResources()) {
        std::cerr << "[EngineFrameRenderer] Failed to create tone map resources\n";
        return false;
    }
    if (!m_probeGI.CreateSwapchainResources(m_swapchain->renderPass, VulkanSwapchain::kSceneSubpass,
                                            m_pipeline->descriptorSetLayout,
                                            static_cast<uint32_t>(m_swapchain->images.size()))) {
        std::cerr << "[EngineFrameRenderer] Failed to create probe GI resources\n";
        return false;
    }

    // Editor overlay resources are created only for hosts that request them at Init.
    if (m_editorOverlays) {
        if (!createGridResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create grid resources (grid will be disabled)\n";
        }
        if (!createDebugOverlayResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create debug overlay resources\n";
        }

        // Create outline resources (optional, failure doesn't prevent init)
        if (!createOutlineResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create outline resources (outlines will be disabled)\n";
        } else if (!createSkinnedOutlinePipeline()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create the skinned outline pipeline\n";
        }
    
        // Create ID picker resources (optional, failure doesn't prevent init)
        if (!createIdPickerResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create ID picker resources (picking will be disabled)\n";
        } else if (!createSkinnedIdPipelines()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create skinned ID pipelines\n";
        }

        // Create gizmo resources (optional, failure doesn't prevent init)
        if (!createGizmoResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create gizmo resources (gizmo will be disabled)\n";
        }

        // Create directional light gizmo resources (optional)
        if (!createLightGizmoResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create light gizmo resources (light gizmos will be disabled)\n";
        }

        // Create billboard resources (optional, failure doesn't prevent init)
        if (!createBillboardResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create billboard resources (light icons will be disabled)\n";
        }
    }

    // Create skybox resources (optional, failure doesn't prevent init)
    if (!createSkyboxResources()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create skybox resources (skybox will be disabled)\n";
    }

    // Create the runtime HUI overlay backend (used by packaged games; dormant
    // in the editor where Qt paints the HUI overlay).
    if (!createUIResources()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create HUI overlay resources (runtime UI will be disabled)\n";
    }
    
    LogDeviceCapabilities(*m_device);
    // HEPHAESTUS_GPU_TIMESTAMPS=0 turns pass timing off, to measure its overhead.
    const char* timestamps = std::getenv("HEPHAESTUS_GPU_TIMESTAMPS");
    if (!(timestamps && std::strcmp(timestamps, "0") == 0) &&
        !m_gpuTimer.Init(m_device->physicalDevice, m_device->device, m_device->graphicsFamily)) {
        std::cout << "[EngineFrameRenderer] GPU pass timing unavailable (no timestamp support on the graphics queue)\n";
    }
    if (const char* interval = std::getenv("HEPHAESTUS_RENDER_STATS_LOG")) {
        m_statsLogInterval = static_cast<uint32_t>(std::clamp(std::atoi(interval), 0,
                                                              static_cast<int>(FrameSampleHistory::kCapacity)));
    }
    if (const char* visibility = std::getenv("HEPHAESTUS_VISIBILITY")) {
        if (!ParseVisibilityMode(visibility, m_visibilityMode)) {
            std::cerr << "[EngineFrameRenderer] HEPHAESTUS_VISIBILITY must be off, linear or spatial\n";
        }
        std::cout << "[EngineFrameRenderer] Main-view visibility: " << VisibilityModeName(m_visibilityMode) << "\n";
    }
    if (const char* shadowCulling = std::getenv("HEPHAESTUS_SHADOW_CULLING")) {
        if (!ParseVisibilityMode(shadowCulling, m_shadowCullingMode)) {
            std::cerr << "[EngineFrameRenderer] HEPHAESTUS_SHADOW_CULLING must be off, linear or spatial\n";
        }
        std::cout << "[EngineFrameRenderer] Shadow caster culling: " << VisibilityModeName(m_shadowCullingMode) << "\n";
    }
    if (const char* materialCache = std::getenv("HEPHAESTUS_MATERIAL_CACHE")) {
        m_materialCacheEnabled = std::strcmp(materialCache, "0") != 0;
        std::cout << "[EngineFrameRenderer] Persistent material cache: " << (m_materialCacheEnabled ? "on" : "off") << "\n";
    }
    if (const char* instancing = std::getenv("HEPHAESTUS_INSTANCING")) {
        m_instancingEnabled = std::strcmp(instancing, "0") != 0;
        std::cout << "[EngineFrameRenderer] Automatic instancing: " << (m_instancingEnabled ? "on" : "off") << "\n";
    }

    m_initialized = true;
    std::cout << "[EngineFrameRenderer] Initialized successfully\n";
    return true;
}

void EngineFrameRenderer::OnResize(uint32_t width, uint32_t height)
{
    finishCapture();
    if (m_capture.requested || m_capture.submitted || !m_capture.pixels.empty()) {
        m_capture.requested = false;
        m_capture.pixels.clear();
        m_capture.error = "ViewportUnavailable: viewport resized during capture";
    }
    if (width == 0 || height == 0) return;
    
    m_swapchainDirty = true;
    m_pendingWidth = width;
    m_pendingHeight = height;
}

bool EngineFrameRenderer::RequestFrameCapture(std::string& outError)
{
    if (!m_initialized || !m_device || !m_swapchain || m_swapchainDirty ||
        !m_swapchain->swapchain || !m_swapchain->extent.width || !m_swapchain->extent.height) {
        outError = "ViewportUnavailable: no usable swapchain";
        return false;
    }
    if (!m_renderedFrameCount) { outError = "NoRenderedFrame"; return false; }
    if (!m_swapchain->supportsCapture) {
        outError = "ViewportUnavailable: surface does not support swapchain transfer-source capture";
        return false;
    }
    if (m_swapchain->format != VK_FORMAT_B8G8R8A8_SRGB &&
        m_swapchain->format != VK_FORMAT_B8G8R8A8_UNORM &&
        m_swapchain->format != VK_FORMAT_R8G8B8A8_SRGB &&
        m_swapchain->format != VK_FORMAT_R8G8B8A8_UNORM) {
        outError = "ViewportUnavailable: swapchain color format is not 8-bit RGBA";
        return false;
    }
    if (m_capture.requested || m_capture.submitted || !m_capture.pixels.empty()) {
        outError = "CaptureInProgress";
        return false;
    }
    CancelFrameCapture();
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(m_swapchain->extent.width) *
                               m_swapchain->extent.height * 4;
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = bytes;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
    if (vmaCreateBuffer(m_device->allocator, &info, &alloc, &m_capture.buffer,
                        &m_capture.allocation, nullptr) != VK_SUCCESS) {
        outError = "Failed to allocate framebuffer readback buffer";
        return false;
    }
    m_capture.width = m_swapchain->extent.width;
    m_capture.height = m_swapchain->extent.height;
    m_capture.requested = true;
    m_capture.error.clear();
    return true;
}

void EngineFrameRenderer::finishCapture()
{
    if (!m_capture.submitted || !m_device ||
        vkGetFenceStatus(m_device->device, m_capture.fence) != VK_SUCCESS) return;
    if (m_capture.cancelled) {
        m_capture.submitted = false;
        CancelFrameCapture();
        return;
    }
    const size_t bytes = static_cast<size_t>(m_capture.width) * m_capture.height * 4;
    void* mapped = nullptr;
    if (vmaMapMemory(m_device->allocator, m_capture.allocation, &mapped) == VK_SUCCESS) {
        vmaInvalidateAllocation(m_device->allocator, m_capture.allocation, 0, VK_WHOLE_SIZE);
        const auto* source = static_cast<const uint8_t*>(mapped);
        m_capture.pixels.assign(source, source + bytes);
        vmaUnmapMemory(m_device->allocator, m_capture.allocation);
        if (m_swapchain->format == VK_FORMAT_B8G8R8A8_SRGB ||
            m_swapchain->format == VK_FORMAT_B8G8R8A8_UNORM) {
            for (size_t i = 0; i < bytes; i += 4) std::swap(m_capture.pixels[i], m_capture.pixels[i+2]);
        }
    } else m_capture.error = "Failed to map completed framebuffer copy";
    m_capture.submitted = false;
    m_capture.fence = VK_NULL_HANDLE;
}

bool EngineFrameRenderer::PollFrameCapture(RendererFrameCapture& out, std::string& outError)
{
    finishCapture();
    if (!m_capture.error.empty()) {
        outError = m_capture.error;
        CancelFrameCapture();
        return true;
    }
    if (m_capture.pixels.empty()) return false;
    out.width = m_capture.width;
    out.height = m_capture.height;
    out.frame = m_capture.frame;
    out.rgba = std::move(m_capture.pixels);
    CancelFrameCapture();
    return true;
}

void EngineFrameRenderer::CancelFrameCapture()
{
    // A submitted copy must outlive its GPU fence; defer cancellation until completion.
    if (m_capture.submitted) { m_capture.cancelled = true; return; }
    if (m_capture.buffer && m_device) {
        vmaDestroyBuffer(m_device->allocator, m_capture.buffer, m_capture.allocation);
    }
    m_capture = {};
}

void EngineFrameRenderer::SetProjectRoot(const std::string& root)
{
    if (root != m_projectRoot) {
        m_materialCache.Invalidate(); // relative material paths may resolve elsewhere
        cancelTextureLoads();
        for (auto& [key, job] : m_texturePreparations) job->store(true);
        m_texturePreparations.clear();
        m_failedTextures.clear();
    }
    m_projectRoot = root;
    m_materialAssets.SetProjectRoot(root);
    if (m_uiOverlay) {
        m_uiOverlay->SetProjectRoot(root);
    }
}

void EngineFrameRenderer::SubmitHUICommands(
    const std::vector<Hephaestus::HephaestusUI::UIDrawCommand>& commands)
{
    if (!m_uiOverlay) {
        return;
    }
    m_uiCommands = &commands;
    m_uiCommandsSubmitted = true;
    m_uiOverlay->SetViewportSize({static_cast<float>(m_swapchain->extent.width),
                                  static_cast<float>(m_swapchain->extent.height)});
    m_uiOverlay->SetDrawCommands(commands);
}

bool EngineFrameRenderer::HasHUIOverlay() const
{
    return m_uiOverlay != nullptr;
}

bool EngineFrameRenderer::createUIResources()
{
    if (!m_device || !m_swapchain) {
        return false;
    }
    m_uiOverlay = std::make_unique<Hephaestus::HephaestusUI::VulkanHUIRenderer>();
    const bool ok = m_uiOverlay->Init(m_device, m_swapchain->renderPass,
                                      VulkanSwapchain::kOverlaySubpass, m_swapchain->format,
                                      m_swapchain->extent,
                                      static_cast<uint32_t>(m_swapchain->images.size()));
    if (!ok) {
        m_uiOverlay.reset();
        return false;
    }
    m_uiOverlay->SetProjectRoot(m_projectRoot);
    return true;
}

void EngineFrameRenderer::recordHUIOverlay(VkCommandBuffer cmd, uint32_t imageIndex)
{
    if (!m_uiOverlay || !m_uiCommandsSubmitted) {
        return;
    }
    m_uiOverlay->RecordDraw(cmd, imageIndex);
}

bool EngineFrameRenderer::mainViewCulls(const RenderObject& object) const
{
    // View models are drawn in the camera's own frame (and over-world meshes in its depth slice), so their world
    // bounds do not describe where they appear: never cull them.
    return m_mainVisibilityCulls && !object.Has(kRenderViewModel) && !object.Has(kRenderDrawOverWorld) &&
           !m_mainVisibility.IsVisible(object.id.index);
}

template <typename F> void EngineFrameRenderer::forEachCameraView(F&& visit)
{
    for (size_t i = 0; i < m_cameraViewRequests.size(); ++i) {
        const CameraViewRequest& request = m_cameraViewRequests[i];
        CameraViewTarget& view = m_cameraViewTargets[i];
        if (!request.width || !request.height || !view.frame) continue;
        swapCameraViewState(view);
        visit(request, view);
        swapCameraViewState(view);
    }
}

void EngineFrameRenderer::noteExtendedLighting(const RenderScene& scene, bool newScene, bool inspecting)
{
    // These stay on until another scene opens, so a light that toggles does not rebuild pipelines each time.
    m_lightsTrace = scene.Stats().tracedLights > 0 || (m_lightsTrace && !newScene);
    m_sceneExtends = scene.Stats().areaLights > 0 || inspecting ||
                     (m_quality.meshDetailError > 0 && m_meshes.HasSurfaceDetail()) || (m_sceneExtends && !newScene);
    if (m_pipeline && (m_pipeline->constants.extendedLighting != VK_FALSE) != extendedLightingWanted()) {
        m_swapchainDirty = true; // every surface pipeline is rebuilt before the next frame draws
    }
}

bool EngineFrameRenderer::recreateSwapchainResources()
{
    vkDeviceWaitIdle(m_device->device);
    finishCapture();
    if (m_capture.requested || !m_capture.pixels.empty()) {
        m_capture.requested = false;
        m_capture.pixels.clear();
        m_capture.error = "ViewportUnavailable: swapchain was recreated before capture";
    }

    const size_t previousImageCount = m_commandBuffers.size();
    const bool recreateSkyboxDescriptors =
        previousImageCount != m_swapchain->images.size();

    cleanupSwapchainResources();

    if (!createPipeline() ||
        !createSyncObjects() ||
        !createCommandBuffers() ||
        !createUniformBuffers()) {
        std::cerr << "[EngineFrameRenderer] Failed to recreate core swapchain resources\n";
        return false;
    }

    if (recreateSkyboxDescriptors) {
        m_skybox.Cleanup(m_device->allocator, m_device->device);
        m_lastSkyboxPath.clear();
        if (!createSkyboxResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate skybox resources\n";
        }
    } else if (m_skybox.initialized) {
        m_skybox.Recreate(m_device->device, m_swapchain->renderPass, m_swapchain->extent);
    }

    if (!createDescriptorSets()) {
        std::cerr << "[EngineFrameRenderer] Failed to recreate descriptor sets\n";
        return false;
    }
    if (!createToneMapResources()) {
        std::cerr << "[EngineFrameRenderer] Failed to recreate tone map resources\n";
        return false;
    }
    if (!m_probeGI.CreateSwapchainResources(m_swapchain->renderPass, VulkanSwapchain::kSceneSubpass,
                                            m_pipeline->descriptorSetLayout,
                                            static_cast<uint32_t>(m_swapchain->images.size()))) {
        std::cerr << "[EngineFrameRenderer] Failed to recreate probe GI resources\n";
        return false;
    }
    if (!createSkinnedMainPipelines()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate skinned mesh pipelines\n";
    }
    if (m_directionalShadow.pipeline && !createMaskedShadowPipeline()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate masked shadow pipeline\n";
    }
    if (!createRenderTargetPipeline()) {
        std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate the render target pipeline\n";
    }
    for (auto& pending : m_pendingTextureSlotUpdates) {
        for (uint32_t slotIndex = 0;
             slotIndex < static_cast<uint32_t>(m_materialTextureSlots.size());
             ++slotIndex) {
            if (m_materialTextureSlots[slotIndex].valid) {
                pending.push_back(slotIndex);
            }
        }
    }

    if (m_editorOverlays) {
        if (!createGridResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate grid resources\n";
        }
        if (!createDebugOverlayResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate debug overlay resources\n";
        }
        if (!createOutlineResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate outline resources\n";
        } else if (!createSkinnedOutlinePipeline()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate the skinned outline pipeline\n";
        }
        if (!createIdPickerResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate ID picker resources\n";
        } else if (!createSkinnedIdPipelines()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate skinned ID pipelines\n";
        }
        if (!createGizmoResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate gizmo resources\n";
        }
        if (!createLightGizmoResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate light gizmo resources\n";
        }
        if (!createBillboardResources()) {
            std::cerr << "[EngineFrameRenderer] Warning: Failed to recreate billboard resources\n";
        }
    }

    // Recreate the runtime HUI overlay for the new swapchain (the old
    // pipeline/vertex buffers were destroyed in cleanupSwapchainResources).
    if (m_uiOverlay) {
        m_uiOverlay->OnSwapchainRecreated(m_swapchain->renderPass,
                                          VulkanSwapchain::kOverlaySubpass, m_swapchain->format,
                                          m_swapchain->extent,
                                          static_cast<uint32_t>(m_swapchain->images.size()));
    }

    m_currentFrame = 0;
    m_swapchainDirty = false;
    return true;
}

bool EngineFrameRenderer::RenderFrame(const RenderScene* scene, const RenderCamera& camera, 
                                       const FrameRenderConfig& config, float deltaTime)
{
    m_pacedFrameSeconds = 0.0;
    if (!m_initialized) return false;
    m_shaderTime += deltaTime;
    if (m_deviceLost) {
        return false;
    }
    using ProfileClock = std::chrono::steady_clock;
    const auto frameStart = ProfileClock::now();
    auto msSince = [](ProfileClock::time_point start) {
        return std::chrono::duration<float, std::milli>(ProfileClock::now() - start).count();
    };
    FrameSample sample;
    float waitMs = 0.0f;
    RenderCommandCounters& counters = CommandCounters();
    counters = {};
    
    if (scene) {
        noteExtendedLighting(*scene, scene->Stats().fullRebuild,
                             config.shadingMode == ViewShadingMode::Levels || config.shadingMode == ViewShadingMode::LightCost);
    }
    if (m_swapchainDirty && !recreateSwapchainResources()) return false;
    // The editor's overlays test against full-size, unjittered depth, so only Play and games draw smaller.
    const bool scaled = config.isPlaying && !(config.isEditorMode && (config.renderOutlines || config.renderGizmo));
    if (std::exchange(m_scaled, scaled) != scaled) {
        m_targetsStale = true;
        m_view.hasPrevious = false;
    }
    // The editor opens scenes without PrepareScene; the synchronization that rebuilt every record marks them.
    const bool newScene = scene && scene->Stats().fullRebuild;
    updateRenderTargets(scene, std::exchange(m_targetsStale, false) || newScene);

    // Wait for previous frame
    auto waitStart = ProfileClock::now();
    vkWaitForFences(m_device->device, 1, &m_inFlightFences[m_currentFrame], VK_TRUE, UINT64_MAX);
    waitMs += msSince(waitStart);
    finishCapture(); // Before a completed frame's fence can be reset for reuse.
    ++m_frameSerial;
    prepareCameraViews();
    RetireIdleEntries(m_characterBonePalettes, m_frameSerial, MAX_FRAMES_IN_FLIGHT,
                      [this](CharacterBoneGpu& gpu) { releaseCharacterBonePalette(gpu); });
    m_meshes.BeginFrame(m_frameSerial, MAX_FRAMES_IN_FLIGHT);
    applyFinishedWork(); // before anything reads the meshes and textures it changes
    destroyRetiredPipelines(false); // programs no material uses any more
    
    // Deferred readback fallback: if the immediate readback below didn't run
    // (e.g. submit failed), drain any pending pick on the next frame where the
    // GPU work is guaranteed complete.
    if (m_idPicker.pickReadPending && m_idPicker.mappedStagingBuffer) {
        m_idPicker.lastPickedEntity = resolvePickRegion();
        m_idPicker.pickReadPending = false;
        m_idPicker.pickJustCompleted = true;
    }
    
    // Acquire next image
    uint32_t imageIndex;
    waitStart = ProfileClock::now();
    VkResult result = vkAcquireNextImageKHR(
        m_device->device,
        m_swapchain->swapchain,
        UINT64_MAX,
        m_imageAvailableSemaphores[m_currentFrame],
        VK_NULL_HANDLE,
        &imageIndex
    );
    waitMs += msSince(waitStart);
    
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        m_swapchainDirty = true;
        return false;
    } else if (result == VK_ERROR_DEVICE_LOST) {
        m_deviceLost = true;
        std::cerr << "[EngineFrameRenderer] vkAcquireNextImageKHR reported VK_ERROR_DEVICE_LOST\n";
        return false;
    } else if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        std::cerr << "[EngineFrameRenderer] Failed to acquire swapchain image\n";
        return false;
    }

    // Per-image synchronization: if this swapchain image is already in flight,
    // wait for the fence that owns it before reusing its command buffer/resources.
    if (imageIndex < m_imagesInFlight.size() && m_imagesInFlight[imageIndex] != VK_NULL_HANDLE) {
        waitStart = ProfileClock::now();
        vkWaitForFences(m_device->device, 1, &m_imagesInFlight[imageIndex], VK_TRUE, UINT64_MAX);
        waitMs += msSince(waitStart);
    }
    if (imageIndex < m_imagesInFlight.size()) {
        m_imagesInFlight[imageIndex] = m_inFlightFences[m_currentFrame];
    }
    const auto pacedNow = std::chrono::steady_clock::now();
    m_pacedFrameSeconds = m_hasPacedTime ? std::chrono::duration<double>(pacedNow - m_lastPacedTime).count() : 0.0;
    m_lastPacedTime = pacedNow;
    m_hasPacedTime = true;
    flushPendingTextureDescriptorUpdates(imageIndex);
    
    vkResetFences(m_device->device, 1, &m_inFlightFences[m_currentFrame]);
    const auto prepareStart = ProfileClock::now();
    m_previousBoneSlot = m_boneSlot;
    m_boneSlot = m_targets.motion ? static_cast<uint32_t>(m_renderedFrameCount % kBoneSlots) : m_currentFrame;
    beginPicture();

    m_programStats.framePipelineMs = 0.0f;
    m_programStats.framePrepareMs = 0.0f;
    m_programStats.framePrepareRecords = 0;

    // Shader overrides of entity materials follow the entity's material copy in this frame's render scene. A record
    // whose override was set, rebound or removed since the last frame is rebuilt; no other record is.
    m_frameMaterialOverrides.clear();
    if (scene) {
        for (const auto& [entityId, program] : m_materialShaderOverrides) {
            const RenderObject* object = scene->FindByEntity(static_cast<entt::entity>(entityId));
            // The override is this renderer's consumer of the record's identity: created here on first use.
            const Hephaestus::MaterialId id = object ? scene->RequestMaterialId(object->id) : Hephaestus::MaterialId{};
            if (id) {
                m_frameMaterialOverrides[id] = program.get();
            }
            auto [applied, added] = m_appliedOverrideVersions.try_emplace(entityId, 0);
            if (object && applied->second != program->version) {
                m_materialCache.InvalidateRecord(object->id.index);
                applied->second = program->version;
            }
        }
        for (auto applied = m_appliedOverrideVersions.begin(); applied != m_appliedOverrideVersions.end();) {
            if (m_materialShaderOverrides.count(applied->first)) {
                ++applied;
                continue;
            }
            if (const RenderObject* object = scene->FindByEntity(static_cast<entt::entity>(applied->first))) {
                m_materialCache.InvalidateRecord(object->id.index);
            }
            applied = m_appliedOverrideVersions.erase(applied);
        }
    }
    beginMaterialFrame(scene);
    // Before anything is collected or recorded: new records' materials and every program's missing pipelines.
    preparePipelines(scene, false, config.isPlaying);

    // Update uniform buffers
    updateCameraUBO(imageIndex, scene, camera, config);
    forEachCameraView([&](const CameraViewRequest& request, CameraViewTarget&) {
        updateCameraUBO(imageIndex, scene, request.camera, cameraViewConfig(config));
    });
    if (scene) {
        updateLightingUBO(imageIndex, scene, camera, config.isPlaying, deltaTime);
    }
    m_hasShadowCascades = scene && computeShadowCascades(*scene, camera);

    // Main-view visibility from the matrices the camera uniforms now hold. Only the main and ID passes use it:
    // shadows, probe GI, reflections and ray-traced instances keep every eligible record.
    m_frameVisibility = {};
    m_mainVisibilityCulls = false;
    if (scene) {
        // Bounds from a sync that predates the current mesh library may be stale: draw everything this frame.
        m_frameVisibility.mode =
            scene->SyncedMeshBoundsRevision() == m_meshes.MeshBoundsRevision() ? m_visibilityMode : VisibilityMode::Off;
        const Frustum frustum = Frustum::FromViewProjection(m_view.view, m_view.projection);
        m_frameVisibility.query = QueryVisibility(*scene, frustum, m_frameVisibility.mode, m_mainVisibility);
        m_mainVisibilityCulls = m_frameVisibility.mode != VisibilityMode::Off && frustum.valid;
        forEachCameraView([&](const CameraViewRequest&, CameraViewTarget&) {
            const Frustum viewFrustum = Frustum::FromViewProjection(m_view.view, m_view.projection);
            QueryVisibility(*scene, viewFrustum, m_frameVisibility.mode, m_mainVisibility);
            m_mainVisibilityCulls = m_frameVisibility.mode != VisibilityMode::Off && viewFrustum.valid;
        });
    }
    prepareEnvironment(scene, config, imageIndex);
    if (m_history.Exists()) writeHistoryDescriptor(m_descriptorSets[imageIndex]); // its fence was waited on
    {
        Vec3 sunDirection;
        const bool hasSun = scene && FindShadowCastingSun(scene, sunDirection);
        m_probeGI.Prepare(scene, m_projectRoot, imageIndex, m_lightingBuffers[imageIndex].buffer,
                          hasSun ? &sunDirection : nullptr, scene && (m_traceShadows || rayReflectionMode() != 0),
                          Vec3(camera.positionX, camera.positionY, camera.positionZ),
                          [&]() -> Hephaestus::ProbeTraceScene& { return traceScene(*scene); });
        if (!m_probeGI.SceneTraced() && m_traceSync != 0) {
            m_traceScene = {};
            m_tracedObjects = {};
            m_tracedSkinned = {};
            m_traceSync = 0;
        }
    }

    // Before the overlay is prepared: it draws the images render targets fill.
    syncRenderTargets();
    serviceScreenshots();

    // Prepare the runtime HUI overlay geometry/uploads (queue work is allowed
    // here; the command buffer has not been recorded yet).
    if (m_uiOverlay && m_uiCommandsSubmitted) {
        m_uiOverlay->PrepareFrame();
    }

    // Every pass's instances and batches, and the buffers they read, before anything is recorded.
    prepareDrawLists(scene, config, imageIndex);
    flushPendingTextureDescriptorUpdates(imageIndex); // textures it loaded: written before this set is first bound
    writeCameraViewDescriptors(imageIndex);

    // Record command buffer
    sample.cpuPrepareMs = msSince(prepareStart);
    const auto recordStart = ProfileClock::now();
    VkCommandBuffer cmd = m_commandBuffers[imageIndex];
    vkResetCommandBuffer(cmd, 0);
    
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    vkBeginCommandBuffer(cmd, &beginInfo);

    // This image's previous timestamps completed before its fence signalled (waited above).
    GpuPassTimer::Result gpuResult;
    if (m_gpuTimer.Begin(cmd, imageIndex, m_renderedFrameCount + 1, gpuResult)) {
        if (FrameSample* completed = m_frameHistory.Find(gpuResult.frame)) {
            completed->gpuFrameMs = gpuResult.totalMs;
            completed->gpuPassMs = gpuResult.passMs;
            m_latestGpuFrame = std::max(m_latestGpuFrame, gpuResult.frame);
        }
    }
    if (m_uiOverlay && m_uiCommandsSubmitted) {
        m_uiOverlay->RecordUploads(cmd);
    }
    
    // Record the ID pass only for a pending pick (editor only). Its sole consumer is the
    // pick readback below, so other frames skip it; each pick renders the current camera,
    // scene and viewport, leaving nothing cached to invalidate.
    if (config.isEditorMode && m_idPicker.initialized && m_idPicker.pickCopyRequested) {
        recordIdPass(cmd, imageIndex, scene, config);
        
        // Copy a small region around the click to staging for multi-pixel sampling.
        if (m_idPicker.pickX < m_idPicker.width &&
            m_idPicker.pickY < m_idPicker.height) {
            const uint32_t R = IdPicker::SAMPLE_RADIUS;
            uint32_t x0 = (m_idPicker.pickX > R) ? (m_idPicker.pickX - R) : 0;
            uint32_t y0 = (m_idPicker.pickY > R) ? (m_idPicker.pickY - R) : 0;
            uint32_t x1 = std::min(m_idPicker.pickX + R + 1, m_idPicker.width);
            uint32_t y1 = std::min(m_idPicker.pickY + R + 1, m_idPicker.height);
            uint32_t copyW = x1 - x0;
            uint32_t copyH = y1 - y0;

            m_idPicker.sampleOriginX = x0;
            m_idPicker.sampleOriginY = y0;
            m_idPicker.sampleW = copyW;
            m_idPicker.sampleH = copyH;

            VkBufferImageCopy region{};
            region.bufferOffset = 0;
            region.bufferRowLength = copyW;
            region.bufferImageHeight = copyH;
            region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.imageSubresource.mipLevel = 0;
            region.imageSubresource.baseArrayLayer = 0;
            region.imageSubresource.layerCount = 1;
            region.imageOffset = {static_cast<int32_t>(x0), static_cast<int32_t>(y0), 0};
            region.imageExtent = {copyW, copyH, 1};

            vkCmdCopyImageToBuffer(cmd, m_idPicker.colorImage,
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   m_idPicker.stagingBuffer, 1, &region);
            m_idPicker.pickCopyRequested = false;
            m_idPicker.pickReadPending = true;
        } else {
            m_idPicker.pickCopyRequested = false; // target shrank since the request; drop it
        }
        m_gpuTimer.Mark(cmd, GpuPass::IdPicking);
    } else if (m_idPicker.pickCopyRequested) {
        // No ID pass this frame — drop the request so the UI does not wait forever.
        m_idPicker.pickCopyRequested = false;
    }
    
    // Record shadow pass (before main pass)
    const uint32_t drawsBeforeShadows = counters.draws;
    const uint64_t trianglesBeforeShadows = counters.indexedTriangles;
    float shadowRecordMs = 0.0f;
    if (config.renderShadows && m_directionalShadow.IsValid() && !(scene && m_sunRayTraced)) {
        const auto shadowStart = ProfileClock::now();
        recordShadowPass(cmd, imageIndex, scene, camera, config);
        shadowRecordMs += msSince(shadowStart);
        m_gpuTimer.Mark(cmd, GpuPass::DirectionalShadow);
    }
    if (m_probeGI.SceneTraced()) {
        m_probeGI.RecordScene(cmd, imageIndex);
        m_gpuTimer.Mark(cmd, GpuPass::ProbeScene);
    }
    uint32_t shadowDraws = counters.draws - drawsBeforeShadows;
    uint64_t shadowTriangles = counters.indexedTriangles - trianglesBeforeShadows;
    if (config.renderShadows && m_localShadow.IsValid() && !m_localShadowDraws.empty()) {
        const uint32_t drawsBefore = counters.draws;
        const uint64_t trianglesBefore = counters.indexedTriangles;
        const auto shadowStart = ProfileClock::now();
        recordLocalShadowPass(cmd, imageIndex, scene, config);
        shadowRecordMs += msSince(shadowStart);
        shadowDraws += counters.draws - drawsBefore;
        shadowTriangles += counters.indexedTriangles - trianglesBefore;
        m_gpuTimer.Mark(cmd, GpuPass::LocalShadows);
    }
    if (m_probeGI.Active()) {
        m_probeGI.BeginTiming(cmd, imageIndex);
        if (m_probeGI.HasSunMap()) {
            recordProbeGISunPass(cmd, imageIndex);
        }
        m_probeGI.RecordUpdate(cmd, imageIndex);
        m_gpuTimer.Mark(cmd, GpuPass::ProbeGI);
    }
    
    m_outlineRenderer.maskReady = config.isEditorMode && config.renderOutlines && recordOutlineMask(cmd, imageIndex);

    // Record main render pass
    const uint32_t drawsBeforeMain = counters.draws;
    const uint64_t trianglesBeforeMain = counters.indexedTriangles;
    recordMainPass(cmd, imageIndex, scene, config);
    m_frameVisibility.mainDraws = counters.draws - drawsBeforeMain;
    m_frameVisibility.mainTriangles = counters.indexedTriangles - trianglesBeforeMain;
    recordCameraViews(cmd, imageIndex, scene, cameraViewConfig(config));
    recordCameraViewOverlays(cmd, imageIndex);
    m_lastFrameStats.probeGIGpuMs = m_probeGI.Active() ? m_probeGI.LastGpuMilliseconds() : -1.0f;
    if (m_lastFrameStats.probeGIGpuMs >= 0.0f && m_renderedFrameCount % 600 == 0) {
        std::cout << "[ProbeGI] " << m_probeGI.ProbeCount() << " probes updated in "
                  << m_lastFrameStats.probeGIGpuMs << " ms GPU\n";
    }

    if (m_capture.requested) {
        VkImageMemoryBarrier before{};
        before.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        before.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        before.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        before.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        before.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        before.image = m_swapchain->images[imageIndex];
        before.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &before);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {m_capture.width, m_capture.height, 1};
        vkCmdCopyImageToBuffer(cmd, before.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               m_capture.buffer, 1, &region);
        VkImageMemoryBarrier after = before;
        after.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        after.dstAccessMask = 0;
        after.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        after.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &after);
        m_gpuTimer.Mark(cmd, GpuPass::Capture);
    }

    VkResult endResult = vkEndCommandBuffer(cmd);
    if (endResult != VK_SUCCESS) {
        std::cerr << "[EngineFrameRenderer] Failed to end command buffer (VkResult: " << endResult << ")\n";
        return false;
    }
    sample.cpuRecordMs = msSince(recordStart);
    const auto submitStart = ProfileClock::now();

    // Drop the HUI command reference now that the frame has consumed it.
    if (m_uiOverlay) {
        m_uiOverlay->ClearDrawCommands();
    }
    m_uiCommands = nullptr;
    m_uiCommandsSubmitted = false;

    // Submit
    VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.waitSemaphoreCount = 1;
    submitInfo.pWaitSemaphores = &m_imageAvailableSemaphores[m_currentFrame];
    submitInfo.pWaitDstStageMask = &waitStage;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmd;
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = &m_renderFinishedSemaphores[imageIndex];
    
    VkResult submitResult = vkQueueSubmit(m_device->graphicsQueue, 1, &submitInfo, m_inFlightFences[m_currentFrame]);
    if (submitResult != VK_SUCCESS) {
        if (m_capture.requested) {
            m_capture.requested = false;
            m_capture.error = "Framebuffer copy submission failed";
        }
        if (submitResult == VK_ERROR_DEVICE_LOST) {
            m_deviceLost = true;
            std::cerr << "[EngineFrameRenderer] vkQueueSubmit reported VK_ERROR_DEVICE_LOST\n";
        }
        std::cerr << "[EngineFrameRenderer] Failed to submit draw command buffer (VkResult: " << submitResult << ")\n";
        return false;
    }
    m_gpuTimer.Submitted();
    if (m_capture.requested) {
        m_capture.requested = false;
        m_capture.submitted = true;
        m_capture.fence = m_inFlightFences[m_currentFrame];
        m_capture.frame = ++m_renderedFrameCount;
    } else {
        ++m_renderedFrameCount;
    }
    
    // Present
    VkPresentInfoKHR presentInfo{};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &m_renderFinishedSemaphores[imageIndex];
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &m_swapchain->swapchain;
    presentInfo.pImageIndices = &imageIndex;
    
    result = vkQueuePresentKHR(m_device->presentQueue, &presentInfo);
    
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        m_swapchainDirty = true;
    } else if (result == VK_ERROR_DEVICE_LOST) {
        m_deviceLost = true;
        std::cerr << "[EngineFrameRenderer] vkQueuePresentKHR reported VK_ERROR_DEVICE_LOST\n";
        return false;
    }

    sample.cpuSubmitMs = msSince(submitStart);

    // Immediate pick readback: wait on the fence we just submitted so the
    // staging buffer is safe to read, then resolve the result this frame.
    // Only stalls the CPU on frames where the user actually clicked.
    if (m_idPicker.pickReadPending && m_idPicker.mappedStagingBuffer) {
        waitStart = ProfileClock::now();
        vkWaitForFences(m_device->device, 1, &m_inFlightFences[m_currentFrame], VK_TRUE, UINT64_MAX);
        waitMs += msSince(waitStart);
        m_idPicker.lastPickedEntity = resolvePickRegion();
        m_idPicker.pickReadPending = false;
        m_idPicker.pickJustCompleted = true;
    }

    m_currentFrame = (m_currentFrame + 1) % MAX_FRAMES_IN_FLIGHT;

    sample.frame = m_renderedFrameCount;
    sample.cpuWaitMs = waitMs;
    sample.frameIntervalMs = static_cast<float>(m_pacedFrameSeconds * 1000.0);
    sample.draws = counters.draws;
    sample.dispatches = counters.dispatches;
    sample.accelerationStructureBuilds = counters.accelerationStructureBuilds;
    sample.indexedTriangles = counters.indexedTriangles;
    sample.uploadBytes = counters.uploadBytes;
    if (scene) {
        const RenderSceneStats& sceneStats = scene->Stats();
        sample.sceneSyncMs = sceneStats.syncMs;
        sample.sceneObjects = sceneStats.objects;
        sample.sceneCreated = sceneStats.created;
        sample.sceneDestroyed = sceneStats.destroyed;
        sample.sceneTransformChanged = sceneStats.transformChanged;
        sample.sceneContentChanged = sceneStats.contentChanged;
        sample.scenePosesChanged = sceneStats.posesChanged;
        sample.sceneMemoryBytes = sceneStats.memoryBytes;
        m_lastFrameStats.renderScene = sceneStats;
        const RenderSpatialIndex::Stats& spatial = scene->Spatial().GetStats();
        sample.visibilityMode = static_cast<uint8_t>(m_frameVisibility.mode);
        sample.visibilityCandidates = m_frameVisibility.query.candidates;
        sample.visibilityEligible = m_frameVisibility.eligible;
        sample.visibilityCulled = m_frameVisibility.culled;
        sample.visibilityFallback = m_frameVisibility.query.fallback;
        sample.visibilityBoxesTested = m_frameVisibility.query.boxesTested;
        sample.visibilityQueryMs = m_frameVisibility.query.ms;
        sample.spatialUpdateMs = spatial.updateMs;
        sample.spatialBuildMs = spatial.rebuiltThisSync ? spatial.lastBuildMs : 0.0f;
        sample.spatialTreeObjects = spatial.treeObjects;
        sample.spatialListObjects = spatial.listObjects;
        sample.spatialMemoryBytes = spatial.memoryBytes + m_mainVisibility.MemoryBytes();
        sample.mainDraws = m_frameVisibility.mainDraws;
        sample.mainTriangles = m_frameVisibility.mainTriangles;
        sample.mainCulledDraws = m_frameVisibility.culledDraws;
        sample.mainCulledTriangles = m_frameVisibility.culledTriangles;
    }
    sample.instancing = m_instancingEnabled;
    sample.mainInstances = m_drawLists.mainStats.items;
    sample.mainBatches = m_drawLists.mainStats.batches;
    sample.mainInstancedBatches = m_drawLists.mainStats.instancedBatches;
    sample.mainLargestBatch = m_drawLists.mainStats.largestBatch;
    sample.translucentDraws = static_cast<uint32_t>(m_drawLists.translucent.size());
    sample.shadowInstances = m_drawLists.shadowInstances;
    sample.shadowBatches = m_drawLists.shadowBatches;
    sample.shadowCullingMode = static_cast<uint8_t>(m_drawLists.shadowMode);
    sample.shadowViews = m_drawLists.shadowViews;
    sample.shadowCasters = m_drawLists.shadowCasterRecords;
    sample.shadowEligibleRecords = m_drawLists.shadowEligible;
    sample.shadowKeptRecords = m_drawLists.shadowKept;
    sample.shadowCollectedRecords = m_drawLists.shadowCollectedRecords;
    sample.shadowFallback = m_drawLists.shadowFallback;
    sample.shadowDraws = shadowDraws;
    sample.shadowTriangles = shadowTriangles;
    sample.shadowCollectMs = m_drawLists.shadowCollectMs;
    sample.shadowQueryMs = m_drawLists.shadowQueryMs;
    sample.shadowBatchMs = m_drawLists.shadowBatchMs;
    sample.shadowRecordMs = shadowRecordMs;
    size_t shadowSetBytes = m_drawLists.shadowQueries.capacity() * sizeof(FrameDrawLists::ShadowViewQuery);
    for (const auto& set : m_drawLists.shadowViewSets) shadowSetBytes += set.MemoryBytes();
    sample.shadowCullMemoryBytes = m_drawLists.shadowCasters.capacity() * sizeof(Hephaestus::DrawItem) +
                                   shadowSetBytes +
                                   m_shadowViewStats.capacity() * sizeof(ShadowViewStats);
    const RenderMaterialRegistry::Stats& registryStats = m_materialRegistry.GetStats();
    sample.materialCache = m_materialCacheEnabled;
    sample.uniqueMaterials = m_materialRegistry.LiveCount();
    sample.materialIds = m_materialRegistry.Capacity();
    sample.materialRecordHits = m_materialCache.Frame().recordHits;
    sample.materialRecordMisses = m_materialCache.Frame().recordMisses;
    sample.materialSharedMisses = m_materialCache.Frame().sharedMisses;
    sample.materialEntriesUploaded = m_materialFrame.entriesUploaded;
    sample.materialUploadBytes = m_materialFrame.uploadBytes;
    sample.materialFullUpload = m_materialFrame.fullUpload;
    sample.materialsCreated = registryStats.created;
    sample.materialsFreed = registryStats.freed;
    sample.materialResolveMs = m_materialFrame.sourcesMs + m_materialCache.Frame().resolveMs;
    sample.materialSyncMs = m_materialFrame.syncMs;
    sample.materialRegistryBytes = m_materialRegistry.MemoryBytes();
    sample.materialCacheBytes = m_materialCache.MemoryBytes();
    sample.materialIdentities = m_materialStore->LiveCount();
    sample.materialIdentityBytes = m_materialStore->MemoryBytes();
    sample.graphPrograms = static_cast<uint32_t>(m_graphPrograms.size());
    sample.graphBindings = static_cast<uint32_t>(m_materialShaderPrograms.size() + m_materialShaderOverrides.size());
    sample.programLoadsTotal = m_programStats.loads;
    sample.programReusesTotal = m_programStats.reuses;
    sample.pipelinesCreatedTotal = m_programStats.pipelinesCreated;
    sample.pipelineCreateMs = m_programStats.framePipelineMs;
    sample.pipelinesPreparedTotal = m_programStats.pipelinesPrepared;
    sample.pipelinesLateTotal = m_programStats.pipelinesLate;
    sample.pipelinesDrawTimeTotal = m_programStats.pipelinesDrawTime;
    sample.pipelinePrepareMs = m_programStats.framePrepareMs;
    sample.pipelinePrepareRecords = m_programStats.framePrepareRecords;
    sample.pipelinesRetiredTotal = m_programStats.pipelinesRetired;
    sample.pipelinesRetiredPending = static_cast<uint32_t>(m_retiredPipelines.size());
    sample.parameterBlocks = m_parameterBlocks.LiveBlocks();
    sample.parameterValues = m_parameterBlocks.LiveValues();
    sample.parameterBlocksUploaded = m_materialFrame.parameterBlocksUploaded;
    sample.parameterUploadBytes = m_materialFrame.parameterUploadBytes;
    for (const InstanceBuffers& buffers : m_instanceBuffers) {
        sample.parameterBufferBytes += uint64_t(buffers.parameterCapacity) * sizeof(Hephaestus::RenderParameterBlocks::Value);
    }
    sample.invalidationsTotal = m_materialCache.GetTotals().invalidations;
    sample.materialInvalidationsTotal = m_materialCache.GetTotals().materialInvalidations;
    sample.recordsInvalidatedTotal = m_materialCache.GetTotals().recordsInvalidated;
    sample.mainPrepareMs = m_drawLists.mainPrepareMs;
    sample.mainBatchMs = m_drawLists.mainBatchMs;
    sample.materialCapacity = imageIndex < m_instanceBuffers.size() ? m_instanceBuffers[imageIndex].materialCapacity : 0;
    sample.materialOverflow = m_drawLists.materialOverflow;
    sample.instanceOverflow = m_drawLists.streamOverflow;
    sample.pipelineBinds = counters.pipelineBinds;
    sample.descriptorBinds = counters.descriptorBinds;
    sample.instanceRowsWritten = m_drawLists.rowsWritten;
    sample.instanceUploadBytes = m_drawLists.uploadBytes;
    sample.instanceBufferBytes = instanceBufferBytes();
    sample.batchBuildMs = m_drawLists.buildMs;
    sample.instanceUploadMs = m_drawLists.uploadMs;
    if (m_drawLists.materialOverflow > 0 && !m_materialOverflowLogged) {
        std::cerr << "[EngineFrameRenderer] Material table full: " << m_drawLists.materialOverflow
                  << " draws used the default material (" << sample.uniqueMaterials << " materials, capacity "
                  << sample.materialCapacity << ")\n";
    }
    m_materialOverflowLogged = m_drawLists.materialOverflow > 0;
    const VkPhysicalDeviceMemoryProperties* memory = nullptr;
    vmaGetMemoryProperties(m_device->allocator, &memory);
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(m_device->allocator, budgets);
    for (uint32_t heap = 0; heap < memory->memoryHeapCount; ++heap) {
        sample.vmaBytes += budgets[heap].statistics.blockBytes;
        sample.vmaUsedBytes += budgets[heap].statistics.allocationBytes;
        if (memory->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) sample.vmaBudgetBytes += budgets[heap].budget;
    }
    sample.pointLights = m_lightCounts.points;
    sample.spotLights = m_lightCounts.spots;
    sample.lightsDropped = m_lightCounts.dropped;
    if (config.renderShadows && m_localShadow.IsValid()) {
        sample.localShadowTiles = static_cast<uint32_t>(m_localShadowJobs.size());
        sample.localShadowTilesCached = static_cast<uint32_t>(m_localShadowJobs.size() - m_localShadowDraws.size());
    }
    sample.areaLights = m_lightCounts.areas;
    sample.emissiveLights = m_lightCounts.glowing;
    sample.emissiveReads = m_materialsGlow ? m_emissiveLights.LastRead() : 0;
    sample.sceneWidth = SceneExtent().width;
    sample.sceneHeight = SceneExtent().height;
    sample.meshesReduced = m_drawLists.meshesReduced;
    sample.trianglesSaved = m_drawLists.trianglesSaved;
    sample.cpuFrameMs = msSince(frameStart);
    m_lastFrameStats.sample = sample;
    m_frameHistory.Push(sample);
    if (m_statsLogInterval && sample.frame % m_statsLogInterval == 0 && sample.frame > m_statsLogInterval + 4) {
        // GPU times arrive a few frames late, so summarize the interval that ended a few frames ago.
        const uint64_t first = sample.frame - m_statsLogInterval - 4 + 1;
        std::cout << "[RenderStats] " << SummarizeRendererProfile(*this, first, m_statsLogInterval).dump() << std::endl; // flushed: runs are often killed
    }
    if (m_statsLogInterval && sample.frame == 14) {
        // Once: the first ten frames (startup work such as texture loads and pipeline builds lands there).
        std::cout << "[RenderStats] first frames " << SummarizeRendererProfile(*this, 1, 10).dump() << std::endl;
    }
    return true;
}

void EngineFrameRenderer::Shutdown()
{
    if (!m_initialized) return;
    
    if (m_device && m_device->device) {
        vkDeviceWaitIdle(m_device->device);
    }
    // Background work ends before what it is for; its results are dropped.
    m_jobs.CancelAll();
    cancelTextureLoads();
    m_loadedTextures.clear();
    m_texturePreparations.clear();
    m_environmentCompressions.clear();
    m_skyJob.reset();
    m_preparedSky.reset();
    m_skyRequested.clear();
    m_lastSkyboxPath.clear();
    if (m_device && m_device->device) retireUploadBatches(true);
    finishCapture();
    m_capture.submitted = false;
    CancelFrameCapture();
    
    destroyAllResources();
    m_initialized = false;
    std::cout << "[EngineFrameRenderer] Shutdown complete\n";
}

// ============================================================================
// Mesh Library Management
// ============================================================================

// ============================================================================
// Private: Resource Creation
// ============================================================================

bool EngineFrameRenderer::createPipeline()
{
    try {
        m_pipeline = std::make_unique<VulkanPipeline>();
        m_pipeline->constants = {m_features.fastShadows ? VK_TRUE : VK_FALSE,
                                 extendedLightingWanted() ? VK_TRUE : VK_FALSE};
        const bool enableWireframe = m_device && m_device->SupportsFillModeNonSolid();
        m_pipeline->Init(m_device->device, m_swapchain->renderPass, m_swapchain->extent, enableWireframe,
                         {m_probeGI.EmptySetLayout(), m_probeGI.SetLayout()}, surfaceFragmentShader());
        return true;
    } catch (const std::exception& e) {
        std::cerr << "[EngineFrameRenderer] Pipeline creation failed: " << e.what() << "\n";
        return false;
    }
}

void EngineFrameRenderer::allocateSkinnedBoneDescriptor(MeshGPU& mesh)
{
    if (!mesh.skinned || mesh.boneBuffer.buffer == VK_NULL_HANDLE ||
        mesh.boneDescriptorSet != VK_NULL_HANDLE || !m_skinned.layoutReady ||
        m_skinned.bonePool == VK_NULL_HANDLE) {
        return;
    }

    VkDescriptorSetAllocateInfo alloc{};
    alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    alloc.descriptorPool = m_skinned.bonePool;
    alloc.descriptorSetCount = 1;
    alloc.pSetLayouts = &m_skinned.boneSetLayout;
    if (vkAllocateDescriptorSets(m_device->device, &alloc, &mesh.boneDescriptorSet) != VK_SUCCESS) {
        std::cerr << "[EngineFrameRenderer] Failed to allocate bone descriptor set\n";
        mesh.boneDescriptorSet = VK_NULL_HANDLE;
        return;
    }

    VkDescriptorBufferInfo bufferInfo{};
    bufferInfo.buffer = mesh.boneBuffer.buffer;
    bufferInfo.offset = 0;
    bufferInfo.range = kBoneUboSize;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = mesh.boneDescriptorSet;
    write.dstBinding = 0;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.descriptorCount = 1;
    write.pBufferInfo = &bufferInfo;
    vkUpdateDescriptorSets(m_device->device, 1, &write, 0, nullptr);
}

void EngineFrameRenderer::destroyCharacterBonePalettes()
{
    if (!m_device) {
        m_characterBonePalettes.clear();
        return;
    }
    for (auto& [id, gpu] : m_characterBonePalettes) {
        releaseCharacterBonePalette(gpu);
    }
    m_characterBonePalettes.clear();
}

void EngineFrameRenderer::releaseCharacterBonePalette(CharacterBoneGpu& gpu)
{
    for (int slot = 0; slot < kBoneSlots; ++slot) {
        if (gpu.sets[slot] != VK_NULL_HANDLE && m_skinned.bonePool != VK_NULL_HANDLE) {
            vkFreeDescriptorSets(m_device->device, m_skinned.bonePool, 1, &gpu.sets[slot]);
        }
        gpu.sets[slot] = VK_NULL_HANDLE;
        gpu.buffers[slot].Destroy(m_device->allocator);
    }
}

VkDescriptorSet EngineFrameRenderer::resolveSkinnedBoneSet(const RenderObject& object, const MeshGPU& mesh)
{
    const RenderPose* pose = object.pose.get();
    if (!pose || !m_skinned.layoutReady || m_skinned.bonePool == VK_NULL_HANDLE || !m_device) {
        return mesh.boneDescriptorSet;
    }

    CharacterBoneGpu& gpu = m_characterBonePalettes[object.id.Key()];
    if (gpu.lastUsedFrame != m_frameSerial) gpu.previousUsedFrame = std::exchange(gpu.lastUsedFrame, m_frameSerial);
    const uint32_t slot = m_boneSlot;
    VulkanBuffer& buffer = gpu.buffers[slot];
    VkDescriptorSet& set = gpu.sets[slot];
    if (buffer.buffer == VK_NULL_HANDLE) {
        buffer.Create(m_device->allocator, kBoneUboSize,
                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                          (m_device->SupportsRayQuery() ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0u),
                      VMA_MEMORY_USAGE_CPU_TO_GPU);
        VkDescriptorSetAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc.descriptorPool = m_skinned.bonePool;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &m_skinned.boneSetLayout;
        if (vkAllocateDescriptorSets(m_device->device, &alloc, &set) != VK_SUCCESS) {
            std::cerr << "[EngineFrameRenderer] Failed to allocate a character bone descriptor set\n";
            set = VK_NULL_HANDLE;
            buffer.Destroy(m_device->allocator);
            return mesh.boneDescriptorSet;
        }
        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = buffer.buffer;
        bufferInfo.offset = 0;
        bufferInfo.range = kBoneUboSize;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = 0;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.descriptorCount = 1;
        write.pBufferInfo = &bufferInfo;
        vkUpdateDescriptorSets(m_device->device, 1, &write, 0, nullptr);
    }

    // This frame slot's buffer still holds an older pose (or none): rewrite it. An unchanged pose is not uploaded.
    void* mapped = nullptr;
    if (gpu.writtenVersion[slot] != pose->version &&
        vmaMapMemory(m_device->allocator, buffer.allocation, &mapped) == VK_SUCCESS) {
        gpu.writtenVersion[slot] = pose->version;
        std::vector<Mat4> palette(128, Mat4::Identity());
        const size_t copyCount = std::min(pose->bonePalette.size(), palette.size());
        for (size_t i = 0; i < copyCount; ++i) {
            palette[i] = pose->bonePalette[i];
        }
        std::memcpy(mapped, palette.data(), static_cast<size_t>(kBoneUboSize));
        vmaFlushAllocation(m_device->allocator, buffer.allocation, 0, VK_WHOLE_SIZE);
        vmaUnmapMemory(m_device->allocator, buffer.allocation);
        Hephaestus::CountUpload(kBoneUboSize);
    }
    return set != VK_NULL_HANDLE ? set : mesh.boneDescriptorSet;
}

VkDescriptorSet EngineFrameRenderer::previousBoneSet(const RenderObject& object, VkDescriptorSet current,
                                                     bool& changed) const
{
    changed = false;
    const auto found = m_characterBonePalettes.find(object.id.Key());
    if (!object.pose || found == m_characterBonePalettes.end() || m_previousBoneSlot == m_boneSlot) return current;
    const CharacterBoneGpu& gpu = found->second;
    const VkDescriptorSet previous = gpu.sets[m_previousBoneSlot];
    if (current != gpu.sets[m_boneSlot] || !previous || gpu.previousUsedFrame + 1 != m_frameSerial) return current;
    changed = gpu.writtenVersion[m_previousBoneSlot] != object.pose->version;
    return changed ? previous : current;
}

void EngineFrameRenderer::dropTracedObject(uint32_t index)
{
    if (index >= m_tracedObjects.size() || m_tracedObjects[index].generation == 0) return;
    const TracedObject traced = std::exchange(m_tracedObjects[index], {});
    --m_tracedCount;
    m_unusedPlaces += traced.count;
    for (uint32_t place = traced.first; place < traced.first + traced.count; ++place) {
        m_traceScene.instances[place] = {};
        m_traceScene.changed.push_back(place);
    }
    for (size_t i = m_traceScene.skinned.size(); i-- > 0;) {
        if (m_traceScene.skinned[i] - traced.first >= traced.count) continue;
        m_traceScene.skinned.erase(m_traceScene.skinned.begin() + static_cast<ptrdiff_t>(i));
        m_tracedSkinned.erase(m_tracedSkinned.begin() + static_cast<ptrdiff_t>(i));
    }
}

void EngineFrameRenderer::traceObject(const RenderScene& scene, const RenderObject& object)
{
    auto& instances = m_traceScene.instances;
    const uint32_t index = object.id.index;
    if (index >= m_tracedObjects.size()) m_tracedObjects.resize(index + 1);
    if (m_tracedObjects[index].generation == object.id.generation &&
        m_tracedObjects[index].contentSync == object.contentSync) { // it moved
        const TracedObject& traced = m_tracedObjects[index];
        for (uint32_t place = traced.first; place < traced.first + traced.count; ++place) {
            instances[place].world = object.model;
            m_traceScene.changed.push_back(place);
        }
        return;
    }

    // Its content changed. Animated materials land here every frame, so the usual case keeps its places.
    std::vector<ProbeTraceInstance> fresh;
    if (object.RayTraceEligible()) {
        const auto* material =
            reinterpret_cast<const MaterialUBO*>(m_materialRegistry.Data(resolvedMaterial(scene, object, 0).entry));
        for (size_t meshHandle : object.meshParts) {
            if (meshHandle >= m_meshes.Entries().size()) continue;
            if (!m_meshes.Entries()[meshHandle].vertexBuffer.buffer) continue; // still loading: its arrival rebuilds this
            ProbeTraceInstance instance;
            instance.mesh = &m_meshes.Entries()[meshHandle];
            instance.world = object.model;
            instance.albedo = material->albedo;
            instance.emissive = vscale(material->emissive, material->emissiveStrength);
            instance.poseKey = (static_cast<uint64_t>(index) << 32) | meshHandle;
            fresh.push_back(instance);
        }
    }
    const bool known = m_tracedObjects[index].generation == object.id.generation;
    const bool samePlaces = known && m_tracedObjects[index].count == fresh.size() &&
                            std::equal(fresh.begin(), fresh.end(), instances.begin() + m_tracedObjects[index].first,
                                       [](const ProbeTraceInstance& a, const ProbeTraceInstance& b) { return a.mesh == b.mesh; });
    if (!samePlaces) {
        dropTracedObject(index);
        m_tracedObjects[index] = {object.id.generation, static_cast<uint32_t>(instances.size()),
                                  static_cast<uint32_t>(fresh.size())};
        ++m_tracedCount;
        instances.resize(instances.size() + fresh.size());
    }
    TracedObject& traced = m_tracedObjects[index];
    traced.contentSync = object.contentSync;
    for (uint32_t i = 0; i < traced.count; ++i) {
        const uint32_t place = traced.first + i;
        instances[place] = fresh[i];
        m_traceScene.changed.push_back(place);
        if (!samePlaces && fresh[i].mesh->skinned) {
            m_traceScene.skinned.push_back(place);
            m_tracedSkinned.push_back(object.id);
        }
    }
}

// Hardware tracing sees every visible mesh, animated ones in this frame's pose, so moving objects and characters block,
// bounce and reflect light too.
Hephaestus::ProbeTraceScene& EngineFrameRenderer::traceScene(const RenderScene& scene)
{
    const TraceSources sources{scene.SceneIdentity(), scene.Generation(), m_meshes.MeshBoundsRevision(), m_materialCache.Stamp()};
    const uint64_t sync = scene.SyncSerial();
    bool all = m_traceSync == 0 || sources != m_traceSources || sync < m_traceSync || sync > m_traceSync + 1 ||
               (sync != m_traceSync && scene.Stats().fullRebuild) ||
               m_unusedPlaces > m_traceScene.instances.size() / 2 + 64;
    if (!all && sync != m_traceSync) {
        for (const Hephaestus::RenderObjectId id : scene.DestroyedObjects()) dropTracedObject(id.index);
        for (const Hephaestus::RenderObjectId id : scene.ChangedObjects()) {
            if (const RenderObject* object = scene.Find(id)) traceObject(scene, *object);
        }
        all = m_tracedCount != scene.Objects().size();
    }
    if (all) {
        m_traceScene.instances.clear();
        m_traceScene.skinned.clear();
        m_tracedObjects.assign(scene.SlotCount(), {});
        m_tracedSkinned.clear();
        m_tracedCount = m_unusedPlaces = 0;
        for (const RenderObject* object : scene.Objects()) traceObject(scene, *object);
        m_traceScene.changed.clear();
        m_traceScene.rebuilt = true;
    }
    m_traceSources = sources;
    m_traceSync = sync;

    // The palette the skinned draw uses: the character's live pose, else the mesh's rest pose.
    for (size_t i = 0; i < m_tracedSkinned.size(); ++i) {
        ProbeTraceInstance& instance = m_traceScene.instances[m_traceScene.skinned[i]];
        const RenderObject* object = scene.Find(m_tracedSkinned[i]);
        if (!object) continue;
        const VkDescriptorSet bones = resolveSkinnedBoneSet(*object, *instance.mesh);
        const auto palette = m_characterBonePalettes.find(object->id.Key());
        const bool live = palette != m_characterBonePalettes.end() && bones == palette->second.sets[m_boneSlot];
        instance.bones = live ? palette->second.buffers[m_boneSlot].buffer : instance.mesh->boneBuffer.buffer;
        instance.poseVersion = live && object->pose ? object->pose->version : 0;
    }
    return m_traceScene;
}

VkPipeline EngineFrameRenderer::getSkinnedPipeline(bool backfaceCulling, bool wireframe) const
{
    if (wireframe) {
        VkPipeline pipe = backfaceCulling ? m_skinned.pipelineWireframeBackface
                                          : m_skinned.pipelineWireframe;
        if (pipe != VK_NULL_HANDLE) {
            return pipe;
        }
    }
    return backfaceCulling ? m_skinned.pipelineBackface : m_skinned.pipeline;
}

bool EngineFrameRenderer::createSkinnedBoneLayout()
{
    if (!m_device || m_skinned.layoutReady) {
        return m_skinned.layoutReady;
    }

    VkDescriptorSetLayoutBinding boneBinding{};
    boneBinding.binding = 0;
    boneBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    boneBinding.descriptorCount = 1;
    boneBinding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 1;
    layoutInfo.pBindings = &boneBinding;
    if (vkCreateDescriptorSetLayout(m_device->device, &layoutInfo, nullptr,
                                    &m_skinned.boneSetLayout) != VK_SUCCESS) {
        return false;
    }

    // Mesh bind-pose sets plus one set per bone slot for each animated character.
    constexpr uint32_t kBoneSets = 256 * kBoneSlots;
    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kBoneSets};
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    poolInfo.maxSets = kBoneSets;
    if (vkCreateDescriptorPool(m_device->device, &poolInfo, nullptr, &m_skinned.bonePool) !=
        VK_SUCCESS) {
        return false;
    }

    m_skinned.layoutReady = true;
    return true;
}

bool EngineFrameRenderer::createSkinnedMainPipelines()
{
    if (!m_device || !m_swapchain || !m_pipeline || !m_skinned.layoutReady) {
        return false;
    }

    DestroyPipeline(m_device->device, m_skinned.pipeline);
    DestroyPipeline(m_device->device, m_skinned.pipelineBackface);
    DestroyPipeline(m_device->device, m_skinned.pipelineWireframe);
    DestroyPipeline(m_device->device, m_skinned.pipelineWireframeBackface);
    DestroyPipelineLayout(m_device->device, m_skinned.pipelineLayout);

    VkDescriptorSetLayout setLayouts[] = {m_pipeline->descriptorSetLayout, m_skinned.boneSetLayout,
                                          m_probeGI.SetLayout()};
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    push.size = 64;
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 3;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(m_device->device, &layoutInfo, nullptr, &m_skinned.pipelineLayout) !=
        VK_SUCCESS) {
        return false;
    }

    VkShaderModule vert = LoadSpvModule(m_device->device, "triangle_skinned.vert.spv");
    VkShaderModule frag = LoadSpvModule(m_device->device, surfaceFragmentShader());
    if (!vert || !frag) {
        std::cerr << "[EngineFrameRenderer] Failed to load skinned triangle shaders\n";
        if (vert) vkDestroyShaderModule(m_device->device, vert, nullptr);
        if (frag) vkDestroyShaderModule(m_device->device, frag, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";
    stages[1].pSpecializationInfo = m_pipeline->SurfaceSpecialization();
    stages[0].pSpecializationInfo = stages[1].pSpecializationInfo;

    auto binding = SkinnedVertex::getBindingDescription();
    auto attribs = SkinnedVertex::getAttributeDescriptions();
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(attribs.size());
    vertexInput.pVertexAttributeDescriptions = attribs.data();

    VkPipelineInputAssemblyStateCreateInfo inputAsm{};
    inputAsm.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAsm.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rasterBase{};
    rasterBase.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterBase.polygonMode = VK_POLYGON_MODE_FILL;
    rasterBase.cullMode = VK_CULL_MODE_NONE;
    rasterBase.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rasterBase.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;

    VkPipelineColorBlendAttachmentState colorAttach{};
    colorAttach.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &colorAttach;

    VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamics;

    VkGraphicsPipelineCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.stageCount = 2;
    pci.pStages = stages;
    pci.pVertexInputState = &vertexInput;
    pci.pInputAssemblyState = &inputAsm;
    pci.pViewportState = &viewportState;
    pci.pMultisampleState = &ms;
    pci.pDepthStencilState = &depth;
    pci.pColorBlendState = &blend;
    pci.pDynamicState = &dyn;
    pci.layout = m_skinned.pipelineLayout;
    pci.renderPass = m_swapchain->renderPass;

    auto build = [&](VkCullModeFlags cull, VkPolygonMode fill) -> VkPipeline {
        VkPipelineRasterizationStateCreateInfo raster = rasterBase;
        raster.cullMode = cull;
        raster.polygonMode = fill;
        pci.pRasterizationState = &raster;
        VkPipeline handle = VK_NULL_HANDLE;
        if (Hephaestus::CreateGraphicsPipelinesCounted(m_device->device, VK_NULL_HANDLE, 1, &pci, nullptr, &handle) !=
            VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return handle;
    };

    m_skinned.pipeline = build(VK_CULL_MODE_NONE, VK_POLYGON_MODE_FILL);
    m_skinned.pipelineBackface = build(VK_CULL_MODE_FRONT_BIT, VK_POLYGON_MODE_FILL);
    if (m_device->SupportsFillModeNonSolid()) {
        m_skinned.pipelineWireframe = build(VK_CULL_MODE_NONE, VK_POLYGON_MODE_LINE);
        m_skinned.pipelineWireframeBackface = build(VK_CULL_MODE_FRONT_BIT, VK_POLYGON_MODE_LINE);
    }

    vkDestroyShaderModule(m_device->device, vert, nullptr);
    vkDestroyShaderModule(m_device->device, frag, nullptr);
    if (m_skinned.pipeline == VK_NULL_HANDLE) {
        std::cerr << "[EngineFrameRenderer] Failed to create skinned graphics pipeline\n";
        return false;
    }
    std::cout << "[EngineFrameRenderer] Skinned mesh pipelines ready\n";
    return true;
}

bool EngineFrameRenderer::createSkinnedShadowPipeline()
{
    if (!m_device || !m_directionalShadow.renderPass || !m_skinned.layoutReady) {
        return false;
    }
    DestroyPipeline(m_device->device, m_skinned.shadowPipeline);
    DestroyPipelineLayout(m_device->device, m_skinned.shadowLayout);

    // Set 0: the main set (instance rows), set 1: the bone palette. Push: light view-projection.
    VkDescriptorSetLayout setLayouts[] = {m_pipeline->descriptorSetLayout, m_skinned.boneSetLayout};
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    push.size = sizeof(Mat4);
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 2;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(m_device->device, &layoutInfo, nullptr, &m_skinned.shadowLayout) !=
        VK_SUCCESS) {
        return false;
    }

    VkShaderModule vert = LoadSpvModule(m_device->device, "shadowmap_skinned.vert.spv");
    VkShaderModule frag = LoadSpvModule(m_device->device, "shadowmap.frag.spv");
    if (!vert || !frag) {
        if (vert) vkDestroyShaderModule(m_device->device, vert, nullptr);
        if (frag) vkDestroyShaderModule(m_device->device, frag, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    auto binding = SkinnedVertex::getBindingDescription();
    VkVertexInputAttributeDescription attribs[3]{};
    attribs[0].binding = 0;
    attribs[0].location = 0;
    attribs[0].format = VK_FORMAT_R32G32B32_SFLOAT;
    attribs[0].offset = offsetof(SkinnedVertex, pos);
    attribs[1].binding = 0;
    attribs[1].location = 4;
    attribs[1].format = VK_FORMAT_R16G16B16A16_UINT;
    attribs[1].offset = offsetof(SkinnedVertex, joints);
    attribs[2].binding = 0;
    attribs[2].location = 5;
    attribs[2].format = VK_FORMAT_R32G32B32A32_SFLOAT;
    attribs[2].offset = offsetof(SkinnedVertex, weights);

    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = 3;
    vertexInput.pVertexAttributeDescriptions = attribs;

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.lineWidth = 1.0f;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_TRUE;
    rasterizer.depthBiasConstantFactor = 1.5f;
    rasterizer.depthBiasSlopeFactor = 1.5f;

    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;

    VkPipelineColorBlendStateCreateInfo colorBlending{};
    colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;

    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlending;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = m_skinned.shadowLayout;
    pipelineInfo.renderPass = m_directionalShadow.renderPass;

    const VkResult result = Hephaestus::CreateGraphicsPipelinesCounted(m_device->device, VK_NULL_HANDLE, 1,
                                                      &pipelineInfo, nullptr, &m_skinned.shadowPipeline);
    vkDestroyShaderModule(m_device->device, vert, nullptr);
    vkDestroyShaderModule(m_device->device, frag, nullptr);
    return result == VK_SUCCESS;
}

bool EngineFrameRenderer::createMaskedShadowPipeline()
{
    if (!m_device || !m_pipeline || !m_directionalShadow.renderPass) {
        return false;
    }
    destroyMaskedShadowPipeline();

    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    push.size = sizeof(MaskedShadowPushConstants);
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &m_pipeline->descriptorSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(m_device->device, &layoutInfo, nullptr, &m_maskedShadowLayout) != VK_SUCCESS) {
        return false;
    }

    VkShaderModule vert = LoadSpvModule(m_device->device, "shadowmap_masked.vert.spv");
    VkShaderModule frag = LoadSpvModule(m_device->device, "shadowmap_masked.frag.spv");
    if (!vert || !frag) {
        if (vert) vkDestroyShaderModule(m_device->device, vert, nullptr);
        if (frag) vkDestroyShaderModule(m_device->device, frag, nullptr);
        destroyMaskedShadowPipeline();
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    const VkVertexInputBindingDescription binding = Vertex::getBindingDescription();
    std::vector<VkVertexInputAttributeDescription> attribs;
    for (const VkVertexInputAttributeDescription& attribute : Vertex::getAttributeDescriptions()) {
        if (attribute.location == 0 || attribute.location == 1 || attribute.location == 3) {
            attribs.push_back(attribute);
        }
    }

    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(attribs.size());
    vertexInput.pVertexAttributeDescriptions = attribs.data();

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rasterizer{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.lineWidth = 1.0f;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_TRUE;
    rasterizer.depthBiasConstantFactor = 1.5f;
    rasterizer.depthBiasSlopeFactor = 1.5f;

    VkPipelineMultisampleStateCreateInfo multisampling{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depthStencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendStateCreateInfo colorBlending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};

    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    VkGraphicsPipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlending;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = m_maskedShadowLayout;
    pipelineInfo.renderPass = m_directionalShadow.renderPass;

    const VkResult result = Hephaestus::CreateGraphicsPipelinesCounted(m_device->device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr,
                                                      &m_maskedShadowPipeline);
    vkDestroyShaderModule(m_device->device, vert, nullptr);
    vkDestroyShaderModule(m_device->device, frag, nullptr);
    if (result != VK_SUCCESS) {
        destroyMaskedShadowPipeline();
        return false;
    }
    return true;
}

void EngineFrameRenderer::destroyMaskedShadowPipeline()
{
    if (!m_device || !m_device->device) return;
    DestroyPipeline(m_device->device, m_maskedShadowPipeline);
    DestroyPipelineLayout(m_device->device, m_maskedShadowLayout);
}

// Layout must match shaders/render_target.vert:RenderTargetPush.
struct RenderTargetPushConstants {
    Mat4 modelViewProj;
    uint32_t encodeSrgb = 0;
    uint32_t pad[3] = {};
};

bool EngineFrameRenderer::createRenderTargetPipeline()
{
    if (!m_device || !m_pipeline || !m_swapchain) {
        return false;
    }
    destroyRenderTargetPipeline();
    // The UI samples its images as it does its own: sRGB when the swapchain is.
    m_renderTargetFormat = IsSrgbFormat(m_swapchain->format) ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;

    VkAttachmentDescription attachments[2]{};
    attachments[0].format = m_renderTargetFormat;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    attachments[1].format = VK_FORMAT_D32_SFLOAT;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference colourRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colourRef;
    subpass.pDepthStencilAttachment = &depthRef;
    // In: the UI's sampling of last frame's image is done before it is drawn again. Out: the drawing is done before
    // the UI samples it, in the next frame's main pass.
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo passInfo{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    passInfo.attachmentCount = 2;
    passInfo.pAttachments = attachments;
    passInfo.subpassCount = 1;
    passInfo.pSubpasses = &subpass;
    passInfo.dependencyCount = 2;
    passInfo.pDependencies = dependencies;
    if (vkCreateRenderPass(m_device->device, &passInfo, nullptr, &m_renderTargetPass) != VK_SUCCESS) {
        return false;
    }

    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    push.size = sizeof(RenderTargetPushConstants);
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &m_pipeline->descriptorSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(m_device->device, &layoutInfo, nullptr, &m_renderTargetLayout) != VK_SUCCESS) {
        destroyRenderTargetPipeline();
        return false;
    }

    VkShaderModule vert = LoadSpvModule(m_device->device, "render_target.vert.spv");
    VkShaderModule frag = LoadSpvModule(m_device->device, "render_target.frag.spv");
    if (!vert || !frag) {
        if (vert) vkDestroyShaderModule(m_device->device, vert, nullptr);
        if (frag) vkDestroyShaderModule(m_device->device, frag, nullptr);
        destroyRenderTargetPipeline();
        return false;
    }
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    const VkVertexInputBindingDescription binding = Vertex::getBindingDescription();
    std::vector<VkVertexInputAttributeDescription> attribs;
    for (const VkVertexInputAttributeDescription& attribute : Vertex::getAttributeDescriptions()) {
        if (attribute.location == 0 || attribute.location == 2 || attribute.location == 3 || attribute.location == 4) {
            attribs.push_back(attribute);
        }
    }
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(attribs.size());
    vertexInput.pVertexAttributeDescriptions = attribs.data();
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rasterizer{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.lineWidth = 1.0f;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkPipelineMultisampleStateCreateInfo multisampling{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depthStencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                           VK_COLOR_COMPONENT_A_BIT;
    blend.blendEnable = VK_TRUE; // straight alpha over the transparent clear, as the UI expects
    blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    VkPipelineColorBlendStateCreateInfo colorBlending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    colorBlending.attachmentCount = 1;
    colorBlending.pAttachments = &blend;
    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;
    VkGraphicsPipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = stages;
    pipelineInfo.pVertexInputState = &vertexInput;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlending;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = m_renderTargetLayout;
    pipelineInfo.renderPass = m_renderTargetPass;
    const VkResult result = vkCreateGraphicsPipelines(m_device->device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr,
                                                      &m_renderTargetPipeline);
    vkDestroyShaderModule(m_device->device, vert, nullptr);
    vkDestroyShaderModule(m_device->device, frag, nullptr);
    if (result != VK_SUCCESS) {
        destroyRenderTargetPipeline();
        return false;
    }

    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = 0.0f;
    if (vkCreateSampler(m_device->device, &sampler, nullptr, &m_renderTargetSampler) != VK_SUCCESS) {
        destroyRenderTargetPipeline();
        return false;
    }
    return true;
}

void EngineFrameRenderer::destroyRenderTargetPipeline()
{
    if (!m_device || !m_device->device) return;
    while (!m_renderTargets.empty()) {
        destroyRenderTarget(m_renderTargets.begin()->first);
    }
    m_renderTargetDraws.clear();
    DestroyPipeline(m_device->device, m_renderTargetPipeline);
    DestroyPipelineLayout(m_device->device, m_renderTargetLayout);
    if (m_renderTargetPass) vkDestroyRenderPass(m_device->device, m_renderTargetPass, nullptr);
    m_renderTargetPass = VK_NULL_HANDLE;
    if (m_renderTargetSampler) vkDestroySampler(m_device->device, m_renderTargetSampler, nullptr);
    m_renderTargetSampler = VK_NULL_HANDLE;
}

bool EngineFrameRenderer::createRenderTarget(const std::string& imageId, uint32_t width, uint32_t height)
{
    RenderTargetGpu target;
    target.width = width;
    target.height = height;
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.extent = {width, height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.format = m_renderTargetFormat;
    image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    bool ok = vmaCreateImage(m_device->allocator, &image, &alloc, &target.colour, &target.colourAllocation, nullptr) ==
              VK_SUCCESS;
    image.format = VK_FORMAT_D32_SFLOAT;
    image.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    ok = ok && vmaCreateImage(m_device->allocator, &image, &alloc, &target.depth, &target.depthAllocation, nullptr) ==
                   VK_SUCCESS;
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    if (ok) {
        view.image = target.colour;
        view.format = m_renderTargetFormat;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        ok = vkCreateImageView(m_device->device, &view, nullptr, &target.colourView) == VK_SUCCESS;
    }
    if (ok) {
        view.image = target.depth;
        view.format = VK_FORMAT_D32_SFLOAT;
        view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        ok = vkCreateImageView(m_device->device, &view, nullptr, &target.depthView) == VK_SUCCESS;
    }
    if (ok) {
        const VkImageView views[2] = {target.colourView, target.depthView};
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass = m_renderTargetPass;
        fb.attachmentCount = 2;
        fb.pAttachments = views;
        fb.width = width;
        fb.height = height;
        fb.layers = 1;
        ok = vkCreateFramebuffer(m_device->device, &fb, nullptr, &target.framebuffer) == VK_SUCCESS;
    }
    m_renderTargets[imageId] = target;
    if (!ok) {
        destroyRenderTarget(imageId);
        return false;
    }
    // The UI may sample it before its first drawing: transparent and readable from the start.
    VkCommandBufferAllocateInfo cmdAlloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cmdAlloc.commandPool = m_device->commandPool;
    cmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAlloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(m_device->device, &cmdAlloc, &cmd);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = target.colour;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                         1, &barrier);
    const VkClearColorValue clear{{0.0f, 0.0f, 0.0f, 0.0f}};
    vkCmdClearColorImage(cmd, target.colour, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &barrier.subresourceRange);
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &barrier);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    vkQueueSubmit(m_device->graphicsQueue, 1, &submit, VK_NULL_HANDLE);
    vkQueueWaitIdle(m_device->graphicsQueue);
    vkFreeCommandBuffers(m_device->device, m_device->commandPool, 1, &cmd);
    if (m_uiOverlay) {
        m_uiOverlay->SetExternalImage(imageId, target.colour, target.colourView, m_renderTargetSampler, width, height);
    }
    return true;
}

void EngineFrameRenderer::destroyRenderTarget(const std::string& imageId)
{
    const auto found = m_renderTargets.find(imageId);
    if (found == m_renderTargets.end()) return;
    vkDeviceWaitIdle(m_device->device); // the UI or a frame in flight may still use it
    if (m_uiOverlay) m_uiOverlay->RemoveExternalImage(imageId);
    RenderTargetGpu& target = found->second;
    if (target.framebuffer) vkDestroyFramebuffer(m_device->device, target.framebuffer, nullptr);
    if (target.colourView) vkDestroyImageView(m_device->device, target.colourView, nullptr);
    if (target.depthView) vkDestroyImageView(m_device->device, target.depthView, nullptr);
    if (target.colour) vmaDestroyImage(m_device->allocator, target.colour, target.colourAllocation);
    if (target.depth) vmaDestroyImage(m_device->allocator, target.depth, target.depthAllocation);
    m_renderTargets.erase(found);
}

bool EngineFrameRenderer::HasPendingScreenshots() const
{
    return m_screenshotCapturing || !ScreenshotRequests::Instance().Empty();
}

void EngineFrameRenderer::serviceScreenshots()
{
    if (m_screenshotCapturing) {
        RendererFrameCapture frame;
        std::string error;
        if (!PollFrameCapture(frame, error)) return; // not back yet
        m_screenshotCapturing = false;
        if (!error.empty() || !WriteScaledPng(frame.rgba.data(), frame.width, frame.height, m_screenshotMaxWidth,
                                              m_screenshotPath, error)) {
            std::cerr << "[EngineFrameRenderer] Screenshot " << m_screenshotPath << ": " << error << std::endl;
        }
        return;
    }
    ScreenshotRequest next;
    if (!ScreenshotRequests::Instance().Take(next)) return;
    std::string error;
    if (RequestFrameCapture(error)) {
        m_screenshotCapturing = true;
        m_screenshotPath = next.path;
        m_screenshotMaxWidth = next.maxWidth;
    } else if (error == "CaptureInProgress" || error == "NoRenderedFrame") {
        ScreenshotRequests::Instance().Return(next); // another capture first, or no frame yet: next frame
    } else {
        std::cerr << "[EngineFrameRenderer] Screenshot " << next.path << ": " << error << std::endl;
    }
}

// The GPU targets follow what game code asked for: made, remade at a new size, or dropped.
void EngineFrameRenderer::syncRenderTargets()
{
    if (!m_renderTargetPipeline) return;
    const std::map<std::string, RenderTargetRequest> wanted = RenderTargetRequests::Instance().Snapshot();
    std::vector<std::string> dropped;
    for (const auto& [id, target] : m_renderTargets) {
        const auto request = wanted.find(id);
        if (request == wanted.end() || request->second.width != target.width || request->second.height != target.height) {
            dropped.push_back(id);
        }
    }
    for (const std::string& id : dropped) destroyRenderTarget(id);
    for (const auto& [id, request] : wanted) {
        if (m_renderTargets.count(id) || request.width == 0 || request.height == 0) continue;
        if (!createRenderTarget(id, std::min(request.width, 4096u), std::min(request.height, 4096u))) {
            std::cerr << "[EngineFrameRenderer] Could not make render target '" << id << "'\n";
        }
    }
}

void EngineFrameRenderer::collectRenderTargetDraws(const RenderScene& scene, const RenderObject& object)
{
    const std::string& target = scene.Path(object.renderTarget);
    if (!object.Has(kRenderHasMesh) || !m_renderTargets.count(target)) return;
    for (size_t handle : object.meshParts) {
        if (handle >= m_meshes.Entries().size()) continue;
        const MeshGPU& mesh = m_meshes.Entries()[handle];
        if (mesh.indexCount == 0 || mesh.vertexBuffer.buffer == VK_NULL_HANDLE ||
            mesh.indexBuffer.buffer == VK_NULL_HANDLE || mesh.skinned) {
            continue;
        }
        const auto add = [&](uint32_t offset, uint32_t count, int slot) {
            if (count == 0) return;
            m_renderTargetDraws.push_back({target, &mesh, object.model, offset, count, resolvedMaterial(scene, object, slot).entry});
        };
        if (mesh.submeshes.empty()) {
            add(0, mesh.indexCount, 0);
        } else {
            for (const auto& submesh : mesh.submeshes) add(submesh.indexOffset, submesh.indexCount, submesh.materialSlot);
        }
    }
}

void EngineFrameRenderer::recordRenderTargets(VkCommandBuffer cmd, uint32_t imageIndex)
{
    if (m_renderTargets.empty() || !m_renderTargetPipeline) return;
    const std::map<std::string, RenderTargetRequest> requests = RenderTargetRequests::Instance().Snapshot();
    constexpr float kDegreesToRadians = 3.14159265f / 180.0f;
    for (const auto& [id, target] : m_renderTargets) {
        const auto request = requests.find(id);
        if (request == requests.end()) continue;
        VkClearValue clears[2]{};
        clears[0].color = {{0.0f, 0.0f, 0.0f, 0.0f}};
        clears[1].depthStencil = {1.0f, 0};
        VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        begin.renderPass = m_renderTargetPass;
        begin.framebuffer = target.framebuffer;
        begin.renderArea.extent = {target.width, target.height};
        begin.clearValueCount = 2;
        begin.pClearValues = clears;
        vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport viewport{0.0f, 0.0f, static_cast<float>(target.width), static_cast<float>(target.height), 0.0f, 1.0f};
        const VkRect2D scissor{{0, 0}, {target.width, target.height}};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_renderTargetPipeline);
        const RenderTargetRequest& camera = request->second;
        const Mat4 view = Mat4::LookAt(camera.eye, camera.target, Vec3(0.0f, 1.0f, 0.0f));
        const Mat4 projection = Mat4::Perspective(camera.fovDegrees * kDegreesToRadians,
                                                  static_cast<float>(target.width) / static_cast<float>(target.height),
                                                  camera.nearPlane, camera.farPlane);
        const Mat4 viewProj = Mat4::Multiply(projection, view);
        uint32_t boundEntry = UINT32_MAX;
        for (const RenderTargetDraw& draw : m_renderTargetDraws) {
            if (draw.target != id) continue;
            if (draw.materialEntry != boundEntry) {
                const uint32_t entry =
                    draw.materialEntry < m_instanceBuffers[imageIndex].materialCapacity ? draw.materialEntry : 0;
                const uint32_t dynOffset = static_cast<uint32_t>(static_cast<VkDeviceSize>(entry) * m_materialStride);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_renderTargetLayout, 0, 1,
                                        &m_descriptorSets[imageIndex], 1, &dynOffset);
                boundEntry = draw.materialEntry;
            }
            const VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &draw.mesh->vertexBuffer.buffer, &offset);
            vkCmdBindIndexBuffer(cmd, draw.mesh->indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
            RenderTargetPushConstants push{};
            push.modelViewProj = Mat4::Multiply(viewProj, draw.model);
            push.encodeSrgb = m_renderTargetFormat == VK_FORMAT_R8G8B8A8_UNORM ? 1u : 0u;
            vkCmdPushConstants(cmd, m_renderTargetLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                               sizeof(push), &push);
            Hephaestus::CountIndexedDraw(draw.indexCount, 1);
            vkCmdDrawIndexed(cmd, draw.indexCount, 1, draw.indexOffset, 0, 0);
        }
        vkCmdEndRenderPass(cmd);
    }
}

bool EngineFrameRenderer::createSkinnedOutlinePipeline()
{
    if (!m_device || !m_pipeline || !m_skinned.shadowLayout || !m_outlineRenderer.initialized) {
        return false;
    }
    DestroyPipeline(m_device->device, m_skinned.outlineMaskPipeline);

    VkShaderModule vert = LoadSpvModule(m_device->device, "shadowmap_skinned.vert.spv");
    if (!vert) {
        return false;
    }
    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
    stage.module = vert;
    stage.pName = "main";

    auto binding = SkinnedVertex::getBindingDescription();
    auto attribs = SkinnedVertex::getAttributeDescriptions();
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(attribs.size());
    vertexInput.pVertexAttributeDescriptions = attribs.data();

    VkPipelineInputAssemblyStateCreateInfo inputAsm{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    inputAsm.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamics;

    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pci.stageCount = 1;
    pci.pStages = &stage;
    pci.pVertexInputState = &vertexInput;
    pci.pInputAssemblyState = &inputAsm;
    pci.pViewportState = &viewportState;
    pci.pRasterizationState = &raster;
    pci.pMultisampleState = &ms;
    pci.pDepthStencilState = &depth;
    pci.pColorBlendState = &blend;
    pci.pDynamicState = &dyn;
    pci.layout = m_skinned.shadowLayout;
    pci.renderPass = m_outlineRenderer.maskPass;
    const VkResult result = Hephaestus::CreateGraphicsPipelinesCounted(m_device->device, VK_NULL_HANDLE, 1, &pci, nullptr,
                                                      &m_skinned.outlineMaskPipeline);
    vkDestroyShaderModule(m_device->device, vert, nullptr);
    return result == VK_SUCCESS;
}

bool EngineFrameRenderer::createSkinnedIdPipelines()
{
    if (!m_device || !m_idPicker.initialized || !m_pipeline || !m_skinned.layoutReady) {
        return false;
    }
    DestroyPipeline(m_device->device, m_skinned.idPipeline);
    DestroyPipeline(m_device->device, m_skinned.idPipelineBackface);
    DestroyPipelineLayout(m_device->device, m_skinned.idLayout);

    VkDescriptorSetLayout setLayouts[] = {m_pipeline->descriptorSetLayout, m_skinned.boneSetLayout};
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    push.size = sizeof(IdPicker::IdPushConstants);
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 2;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(m_device->device, &layoutInfo, nullptr, &m_skinned.idLayout) !=
        VK_SUCCESS) {
        return false;
    }

    VkShaderModule vert = LoadSpvModule(m_device->device, "entityid_skinned.vert.spv");
    VkShaderModule frag = LoadSpvModule(m_device->device, "entityid.frag.spv");
    if (!vert || !frag) {
        if (vert) vkDestroyShaderModule(m_device->device, vert, nullptr);
        if (frag) vkDestroyShaderModule(m_device->device, frag, nullptr);
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    auto binding = SkinnedVertex::getBindingDescription();
    VkVertexInputAttributeDescription attribs[3]{};
    attribs[0].binding = 0;
    attribs[0].location = 0;
    attribs[0].format = VK_FORMAT_R32G32B32_SFLOAT;
    attribs[0].offset = offsetof(SkinnedVertex, pos);
    attribs[1].binding = 0;
    attribs[1].location = 4;
    attribs[1].format = VK_FORMAT_R16G16B16A16_UINT;
    attribs[1].offset = offsetof(SkinnedVertex, joints);
    attribs[2].binding = 0;
    attribs[2].location = 5;
    attribs[2].format = VK_FORMAT_R32G32B32A32_SFLOAT;
    attribs[2].offset = offsetof(SkinnedVertex, weights);

    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = 3;
    vertexInput.pVertexAttributeDescriptions = attribs;

    VkPipelineInputAssemblyStateCreateInfo inputAsm{};
    inputAsm.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAsm.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;

    VkPipelineColorBlendAttachmentState colorAttach{};
    colorAttach.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &colorAttach;

    VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dyn{};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dynamics;

    VkGraphicsPipelineCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pci.stageCount = 2;
    pci.pStages = stages;
    pci.pVertexInputState = &vertexInput;
    pci.pInputAssemblyState = &inputAsm;
    pci.pViewportState = &viewportState;
    pci.pRasterizationState = &raster;
    pci.pMultisampleState = &ms;
    pci.pDepthStencilState = &depth;
    pci.pColorBlendState = &blend;
    pci.pDynamicState = &dyn;
    pci.layout = m_skinned.idLayout;
    pci.renderPass = m_idPicker.renderPass;

    if (Hephaestus::CreateGraphicsPipelinesCounted(m_device->device, VK_NULL_HANDLE, 1, &pci, nullptr,
                                  &m_skinned.idPipeline) != VK_SUCCESS) {
        vkDestroyShaderModule(m_device->device, vert, nullptr);
        vkDestroyShaderModule(m_device->device, frag, nullptr);
        return false;
    }
    raster.cullMode = VK_CULL_MODE_FRONT_BIT;
    pci.pRasterizationState = &raster;
    const VkResult backface = Hephaestus::CreateGraphicsPipelinesCounted(m_device->device, VK_NULL_HANDLE, 1, &pci,
                                                        nullptr, &m_skinned.idPipelineBackface);
    vkDestroyShaderModule(m_device->device, vert, nullptr);
    vkDestroyShaderModule(m_device->device, frag, nullptr);
    return backface == VK_SUCCESS;
}

void EngineFrameRenderer::cleanupSkinnedGraphicsPipelines()
{
    if (!m_device || !m_device->device) return;
    DestroyPipeline(m_device->device, m_skinned.pipeline);
    DestroyPipeline(m_device->device, m_skinned.pipelineBackface);
    DestroyPipeline(m_device->device, m_skinned.pipelineWireframe);
    DestroyPipeline(m_device->device, m_skinned.pipelineWireframeBackface);
    DestroyPipelineLayout(m_device->device, m_skinned.pipelineLayout);
    DestroyPipeline(m_device->device, m_skinned.outlineMaskPipeline);
    DestroyPipeline(m_device->device, m_skinned.idPipeline);
    DestroyPipeline(m_device->device, m_skinned.idPipelineBackface);
    DestroyPipelineLayout(m_device->device, m_skinned.idLayout);
}

void EngineFrameRenderer::cleanupSkinnedResources()
{
    cleanupSkinnedGraphicsPipelines();
    if (!m_device || !m_device->device) return;
    destroyCharacterBonePalettes();
    DestroyPipeline(m_device->device, m_skinned.shadowPipeline);
    DestroyPipelineLayout(m_device->device, m_skinned.shadowLayout);
    if (m_skinned.bonePool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(m_device->device, m_skinned.bonePool, nullptr);
        m_skinned.bonePool = VK_NULL_HANDLE;
    }
    if (m_skinned.boneSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(m_device->device, m_skinned.boneSetLayout, nullptr);
        m_skinned.boneSetLayout = VK_NULL_HANDLE;
    }
    m_skinned.layoutReady = false;
    for (auto& mesh : m_meshes.Entries()) {
        mesh.boneDescriptorSet = VK_NULL_HANDLE;
    }
}

bool EngineFrameRenderer::createSyncObjects()
{
    VkSemaphoreCreateInfo semaphoreInfo{};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    
    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    
    m_imageAvailableSemaphores.resize(MAX_FRAMES_IN_FLIGHT);
    m_renderFinishedSemaphores.resize(m_swapchain->images.size());
    m_inFlightFences.resize(MAX_FRAMES_IN_FLIGHT);
    m_imagesInFlight.resize(m_swapchain->images.size(), VK_NULL_HANDLE);
    
    for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        if (vkCreateSemaphore(m_device->device, &semaphoreInfo, nullptr, &m_imageAvailableSemaphores[i]) != VK_SUCCESS ||
            vkCreateFence(m_device->device, &fenceInfo, nullptr, &m_inFlightFences[i]) != VK_SUCCESS) {
            return false;
        }
    }
    // Presentation holds a signal semaphore until its image is acquired again, so these are per swapchain image.
    for (VkSemaphore& semaphore : m_renderFinishedSemaphores) {
        if (vkCreateSemaphore(m_device->device, &semaphoreInfo, nullptr, &semaphore) != VK_SUCCESS) {
            return false;
        }
    }
    
    return true;
}

bool EngineFrameRenderer::createCommandBuffers()
{
    m_commandBuffers.resize(m_swapchain->images.size());
    
    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = m_device->commandPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = static_cast<uint32_t>(m_commandBuffers.size());
    
    return vkAllocateCommandBuffers(m_device->device, &allocInfo, m_commandBuffers.data()) == VK_SUCCESS;
}

bool EngineFrameRenderer::createUniformBuffers()
{
    size_t imageCount = m_swapchain->images.size();
    
    // Camera UBO
    m_uniformBuffers.resize(imageCount);
    for (auto& buffer : m_uniformBuffers) {
        buffer.Create(m_device->allocator, sizeof(UniformBufferObject),
                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                      VMA_MEMORY_USAGE_CPU_TO_GPU);
    }
    
    // Lighting UBO
    m_lightingBuffers.resize(imageCount);
    for (auto& buffer : m_lightingBuffers) {
        buffer.Create(m_device->allocator, sizeof(LightingUBO),
                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                      VMA_MEMORY_USAGE_CPU_TO_GPU);
    }
    
    // Material table (dynamic UBO, one aligned entry per distinct material) and the instance buffers, per image.
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(m_device->physicalDevice, &props);
    VkDeviceSize minUboAlignment = props.limits.minUniformBufferOffsetAlignment;
    VkDeviceSize materialUboSize = sizeof(MaterialUBO);
    VkDeviceSize materialStride = (minUboAlignment > 0) 
        ? ((materialUboSize + minUboAlignment - 1) & ~(minUboAlignment - 1))
        : materialUboSize;
    m_materialStride = materialStride; // Store for per-frame use

    m_lightGrids.resize(imageCount);
    for (uint32_t image = 0; image < static_cast<uint32_t>(imageCount); ++image) {
        if (!growLightGrid(image, 64 * sizeof(GridLight), 4096)) { // grown when a scene has more
            std::cerr << "[EngineFrameRenderer] Failed to create the light grid buffers\n";
            return false;
        }
    }

    m_materialBuffers.resize(imageCount);
    m_instanceBuffers.clear();
    m_instanceBuffers.resize(imageCount);
    for (uint32_t image = 0; image < static_cast<uint32_t>(imageCount); ++image) {
        if (!growInstanceBuffers(image, kInitialInstanceCapacity, kInitialInstanceCapacity, kInitialMaterialCapacity,
                                 kInitialParameterCapacity)) {
            std::cerr << "[EngineFrameRenderer] Failed to create the instance and material buffers\n";
            return false;
        }
    }

    return true;
}

namespace {
// Doubling from the current (or initial) capacity until it holds needed, never above limit.
uint32_t GrownCapacity(uint32_t current, uint32_t needed, uint32_t initial, uint64_t limit)
{
    uint64_t capacity = std::max<uint64_t>(current, initial);
    while (capacity < needed) capacity *= 2;
    return static_cast<uint32_t>(std::min<uint64_t>({capacity, limit, UINT32_MAX}));
}

template <typename Handle>
uint64_t HandleKey(Handle handle)
{
    return reinterpret_cast<uint64_t>(handle);
}

template <typename Handle>
Handle KeyHandle(uint64_t key)
{
    return reinterpret_cast<Handle>(key);
}

// Replaces a mapped buffer only once its successor exists and is mapped, so a failed growth keeps the old one.
bool ReplaceMapped(VmaAllocator allocator, VulkanBuffer& buffer, void*& mapped, VkDeviceSize bytes, VkBufferUsageFlags usage)
{
    VulkanBuffer fresh;
    void* freshMapped = nullptr;
    try {
        fresh.Create(allocator, bytes, usage, VMA_MEMORY_USAGE_CPU_TO_GPU);
    } catch (const std::exception&) {
        return false;
    }
    if (vmaMapMemory(allocator, fresh.allocation, &freshMapped) != VK_SUCCESS) {
        fresh.Destroy(allocator);
        return false;
    }
    if (mapped) vmaUnmapMemory(allocator, buffer.allocation);
    buffer.Destroy(allocator);
    buffer = fresh;
    mapped = freshMapped;
    return true;
}
} // namespace

bool EngineFrameRenderer::growLightGrid(uint32_t imageIndex, VkDeviceSize lights, VkDeviceSize cells)
{
    LightGridBuffers& grid = m_lightGrids[imageIndex];
    const auto grow = [&](VulkanBuffer& buffer, void*& mapped, VkDeviceSize& has, uint64_t& version, VkDeviceSize needed) {
        if (needed <= has) return true;
        const VkDeviceSize bytes = std::max(needed, has * 2);
        if (!ReplaceMapped(m_device->allocator, buffer, mapped, bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return false;
        has = bytes;
        version = 0; // a new buffer holds nothing
        return true;
    };
    return grow(grid.lights, grid.lightsMapped, grid.lightsBytes, grid.lightsVersion, lights) &&
           grow(grid.cells, grid.cellsMapped, grid.cellsBytes, grid.cellsVersion, cells);
}

void EngineFrameRenderer::writeLightGrid(uint32_t imageIndex, LightingUBO& lighting)
{
    lighting.lightGridMin = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    lighting.lightGridCells = Vec4(1.0f, 1.0f, 1.0f, 1.0f);
    if (m_gridLights.empty()) return;
    const auto same = [](const auto& a, const auto& b) {
        return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0;
    };
    m_gridBounds.clear();
    for (const GridLight& light : m_gridLights) {
        const Vec4& at = light.positionRange;
        const Vec4& toward = light.directionInner;
        m_gridBounds.push_back(light.shadow.z == kGridSpot ? SpotLightBounds(Vec3(at.x, at.y, at.z), Vec3(toward.x, toward.y, toward.z),
                                                                           at.w, light.attenuation.w)
                                                         : at);
    }
    if (!same(m_gridLights, m_lastGridLights)) {
        m_lastGridLights = m_gridLights;
        ++m_gridLightsVersion;
    }
    if (!same(m_gridBounds, m_lastGridBounds)) {
        m_lastGridBounds = m_gridBounds;
        m_lightGrid.Build(m_gridBounds, kGridCellsPerAxis, kGridReferences);
        ++m_gridCellsVersion;
    }
    const LightGrid& grid = m_lightGrid;
    const VkDeviceSize lightBytes = m_gridLights.size() * sizeof(GridLight);
    const VkDeviceSize cellBytes = grid.cells.size() * sizeof(uint32_t);
    LightGridBuffers& buffers = m_lightGrids[imageIndex];
    if (lightBytes > buffers.lightsBytes || cellBytes > buffers.cellsBytes) {
        // This image's previous frame has finished and its set is not bound yet, so growing is safe here.
        const bool grown = growLightGrid(imageIndex, lightBytes, cellBytes);
        writeInstanceDescriptors(imageIndex);
        if (!grown) {
            std::cerr << "[EngineFrameRenderer] The light grid could not grow: no local lights this frame\n";
            return;
        }
    }
    if (buffers.lightsVersion != m_gridLightsVersion) {
        std::memcpy(buffers.lightsMapped, m_gridLights.data(), lightBytes);
        vmaFlushAllocation(m_device->allocator, buffers.lights.allocation, 0, lightBytes);
        Hephaestus::CountUpload(lightBytes);
        buffers.lightsVersion = m_gridLightsVersion;
    }
    if (buffers.cellsVersion != m_gridCellsVersion) {
        std::memcpy(buffers.cellsMapped, grid.cells.data(), cellBytes);
        vmaFlushAllocation(m_device->allocator, buffers.cells.allocation, 0, cellBytes);
        Hephaestus::CountUpload(cellBytes);
        buffers.cellsVersion = m_gridCellsVersion;
    }
    lighting.lightGridMin = Vec4(grid.min.x, grid.min.y, grid.min.z, 1.0f);
    lighting.lightGridCells = Vec4(static_cast<float>(grid.dims[0]), static_cast<float>(grid.dims[1]),
                                   static_cast<float>(grid.dims[2]), grid.cellSize);
}

bool EngineFrameRenderer::growInstanceBuffers(uint32_t imageIndex, uint32_t rows, uint32_t stream, uint32_t materials,
                                              uint32_t parameters)
{
    InstanceBuffers& buffers = m_instanceBuffers[imageIndex];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(m_device->physicalDevice, &props);
    const uint64_t storageLimit = props.limits.maxStorageBufferRange;
    const auto replace = [this](VulkanBuffer& buffer, void*& mapped, VkDeviceSize bytes, VkBufferUsageFlags usage) {
        return ReplaceMapped(m_device->allocator, buffer, mapped, bytes, usage);
    };
    bool ok = true;
    if (rows > buffers.rowCapacity) {
        const uint32_t capacity = GrownCapacity(buffers.rowCapacity, rows, kInitialInstanceCapacity,
                                                storageLimit / sizeof(Hephaestus::RenderInstanceRow));
        if (capacity > buffers.rowCapacity &&
            replace(buffers.rows, buffers.rowsMapped, VkDeviceSize(capacity) * sizeof(Hephaestus::RenderInstanceRow),
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
            buffers.rowCapacity = capacity;
            buffers.tracker.Clear(); // a new buffer holds nothing
        }
        ok &= buffers.rowCapacity >= rows;
    }
    if (stream > buffers.streamCapacity) {
        const uint32_t capacity =
            GrownCapacity(buffers.streamCapacity, stream, kInitialInstanceCapacity, storageLimit / sizeof(uint32_t));
        if (capacity > buffers.streamCapacity &&
            replace(buffers.stream, buffers.streamMapped, VkDeviceSize(capacity) * sizeof(uint32_t),
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
            buffers.streamCapacity = capacity;
        }
        ok &= buffers.streamCapacity >= stream;
    }
    if (materials > buffers.materialCapacity) {
        // Dynamic offsets are 32-bit: the table can address 4 GiB of entries.
        const uint32_t capacity = GrownCapacity(buffers.materialCapacity, materials, kInitialMaterialCapacity,
                                                UINT32_MAX / m_materialStride);
        if (capacity > buffers.materialCapacity &&
            replace(m_materialBuffers[imageIndex], buffers.materialsMapped, VkDeviceSize(capacity) * m_materialStride,
                    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) {
            buffers.materialCapacity = capacity;
            buffers.materialsWritten = false;
        }
        ok &= buffers.materialCapacity >= materials;
    }
    if (parameters > buffers.parameterCapacity) {
        using Value = Hephaestus::RenderParameterBlocks::Value;
        const uint32_t capacity = GrownCapacity(buffers.parameterCapacity, parameters, kInitialParameterCapacity,
                                                storageLimit / sizeof(Value));
        if (capacity > buffers.parameterCapacity &&
            replace(buffers.parameters, buffers.parametersMapped, VkDeviceSize(capacity) * sizeof(Value),
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
            buffers.parameterCapacity = capacity;
            buffers.parametersWritten = false;
        }
        ok &= buffers.parameterCapacity >= parameters;
    }
    return ok;
}

void EngineFrameRenderer::writeInstanceDescriptors(uint32_t imageIndex)
{
    if (imageIndex >= m_descriptorSets.size()) return;
    const InstanceBuffers& buffers = m_instanceBuffers[imageIndex];
    const VkDescriptorBufferInfo materialInfo{m_materialBuffers[imageIndex].buffer, 0, sizeof(MaterialUBO)};
    const VkDescriptorBufferInfo rowsInfo{buffers.rows.buffer, 0, VK_WHOLE_SIZE};
    const VkDescriptorBufferInfo streamInfo{buffers.stream.buffer, 0, VK_WHOLE_SIZE};
    const VkDescriptorBufferInfo parametersInfo{buffers.parameters.buffer, 0, VK_WHOLE_SIZE};
    const VkDescriptorBufferInfo lightsInfo{m_lightGrids[imageIndex].lights.buffer, 0, VK_WHOLE_SIZE};
    const VkDescriptorBufferInfo cellsInfo{m_lightGrids[imageIndex].cells.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet writes[6] = {};
    const VkDescriptorBufferInfo* infos[6] = {&materialInfo, &rowsInfo, &streamInfo, &parametersInfo, &lightsInfo, &cellsInfo};
    const uint32_t bindings[6] = {1, 7, 8, 9, 11, 12};
    for (int i = 0; i < 6; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = m_descriptorSets[imageIndex];
        writes[i].dstBinding = bindings[i];
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = infos[i];
    }
    vkUpdateDescriptorSets(m_device->device, 6, writes, 0, nullptr);
}

void EngineFrameRenderer::destroyInstanceBuffers()
{
    for (LightGridBuffers& grid : m_lightGrids) {
        if (grid.lightsMapped) vmaUnmapMemory(m_device->allocator, grid.lights.allocation);
        if (grid.cellsMapped) vmaUnmapMemory(m_device->allocator, grid.cells.allocation);
        grid.lights.Destroy(m_device->allocator);
        grid.cells.Destroy(m_device->allocator);
    }
    m_lightGrids.clear();
    for (size_t image = 0; image < m_instanceBuffers.size(); ++image) {
        InstanceBuffers& buffers = m_instanceBuffers[image];
        if (buffers.rowsMapped) vmaUnmapMemory(m_device->allocator, buffers.rows.allocation);
        if (buffers.streamMapped) vmaUnmapMemory(m_device->allocator, buffers.stream.allocation);
        if (buffers.parametersMapped) vmaUnmapMemory(m_device->allocator, buffers.parameters.allocation);
        buffers.parameters.Destroy(m_device->allocator);
        if (buffers.materialsMapped && image < m_materialBuffers.size()) {
            vmaUnmapMemory(m_device->allocator, m_materialBuffers[image].allocation);
        }
        buffers.rows.Destroy(m_device->allocator);
        buffers.stream.Destroy(m_device->allocator);
    }
    m_instanceBuffers.clear();
}

uint64_t EngineFrameRenderer::instanceBufferBytes() const
{
    uint64_t bytes = 0;
    for (const InstanceBuffers& buffers : m_instanceBuffers) {
        bytes += uint64_t(buffers.rowCapacity) * sizeof(Hephaestus::RenderInstanceRow) +
                 uint64_t(buffers.streamCapacity) * sizeof(uint32_t) + uint64_t(buffers.materialCapacity) * m_materialStride +
                 uint64_t(buffers.parameterCapacity) * sizeof(Hephaestus::RenderParameterBlocks::Value);
    }
    return bytes;
}

bool EngineFrameRenderer::createDescriptorSets()
{
    size_t imageCount = m_swapchain->images.size();
    
    // Create descriptor pool
    constexpr uint32_t kTextureArraySize = kMaxMaterialTextureSlots;
    VkDescriptorPoolSize poolSizes[] = {
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, static_cast<uint32_t>(imageCount) },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, static_cast<uint32_t>(imageCount) },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, static_cast<uint32_t>(imageCount) },
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, static_cast<uint32_t>(imageCount) * (kTextureArraySize + 4) },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, static_cast<uint32_t>(imageCount) * 5 }  // instance rows, stream, parameters; lights, their grid
    };
    
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.poolSizeCount = 5;
    poolInfo.pPoolSizes = poolSizes;
    poolInfo.maxSets = static_cast<uint32_t>(imageCount);
    
    if (vkCreateDescriptorPool(m_device->device, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS) {
        return false;
    }
    
    // Allocate descriptor sets
    std::vector<VkDescriptorSetLayout> layouts(imageCount, m_pipeline->descriptorSetLayout);
    
    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = m_descriptorPool;
    allocInfo.descriptorSetCount = static_cast<uint32_t>(imageCount);
    allocInfo.pSetLayouts = layouts.data();
    
    m_descriptorSets.resize(imageCount);
    if (vkAllocateDescriptorSets(m_device->device, &allocInfo, m_descriptorSets.data()) != VK_SUCCESS) {
        return false;
    }
    m_pendingTextureSlotUpdates.clear();
    m_pendingTextureSlotUpdates.resize(imageCount);
    
    // Create a dummy texture for the texture array (1x1 white pixel)
    // This is needed because descriptor sets must be valid even if not used
    
    // Update descriptor sets with buffer bindings AND texture bindings
    for (size_t i = 0; i < imageCount; ++i) {
        VkDescriptorBufferInfo cameraBufferInfo{};
        cameraBufferInfo.buffer = m_uniformBuffers[i].buffer;
        cameraBufferInfo.offset = 0;
        cameraBufferInfo.range = sizeof(UniformBufferObject);
        
        VkDescriptorBufferInfo materialBufferInfo{};
        materialBufferInfo.buffer = m_materialBuffers[i].buffer;
        materialBufferInfo.offset = 0;
        materialBufferInfo.range = sizeof(MaterialUBO);
        
        VkDescriptorBufferInfo lightingBufferInfo{};
        lightingBufferInfo.buffer = m_lightingBuffers[i].buffer;
        lightingBufferInfo.offset = 0;
        lightingBufferInfo.range = sizeof(LightingUBO);
        
        // Create image info array for texture array binding (128 slots all pointing to dummy)
        std::vector<VkDescriptorImageInfo> textureArrayInfos(kTextureArraySize);
        for (uint32_t t = 0; t < kTextureArraySize; ++t) {
            textureArrayInfos[t].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            textureArrayInfos[t].imageView = m_dummyTexture.imageView;
            textureArrayInfos[t].sampler = m_dummyTexture.sampler;
        }
        
        VkDescriptorImageInfo environmentMapInfo{};
        environmentMapInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        environmentMapInfo.imageView = m_dummyTexture.imageView;
        environmentMapInfo.sampler = m_dummyTexture.sampler;

        VkWriteDescriptorSet descriptorWrites[5] = {};
        
        descriptorWrites[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        descriptorWrites[0].dstSet = m_descriptorSets[i];
        descriptorWrites[0].dstBinding = 0;
        descriptorWrites[0].dstArrayElement = 0;
        descriptorWrites[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        descriptorWrites[0].descriptorCount = 1;
        descriptorWrites[0].pBufferInfo = &cameraBufferInfo;
        
        descriptorWrites[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        descriptorWrites[1].dstSet = m_descriptorSets[i];
        descriptorWrites[1].dstBinding = 1;
        descriptorWrites[1].dstArrayElement = 0;
        descriptorWrites[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        descriptorWrites[1].descriptorCount = 1;
        descriptorWrites[1].pBufferInfo = &materialBufferInfo;
        
        descriptorWrites[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        descriptorWrites[2].dstSet = m_descriptorSets[i];
        descriptorWrites[2].dstBinding = 2;
        descriptorWrites[2].dstArrayElement = 0;
        descriptorWrites[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        descriptorWrites[2].descriptorCount = 1;
        descriptorWrites[2].pBufferInfo = &lightingBufferInfo;
        
        // Binding 3: Texture array
        descriptorWrites[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        descriptorWrites[3].dstSet = m_descriptorSets[i];
        descriptorWrites[3].dstBinding = 3;
        descriptorWrites[3].dstArrayElement = 0;
        descriptorWrites[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        descriptorWrites[3].descriptorCount = kTextureArraySize;
        descriptorWrites[3].pImageInfo = textureArrayInfos.data();
        
        // Binding 5: Environment reflection map
        descriptorWrites[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        descriptorWrites[4].dstSet = m_descriptorSets[i];
        descriptorWrites[4].dstBinding = 5;
        descriptorWrites[4].dstArrayElement = 0;
        descriptorWrites[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        descriptorWrites[4].descriptorCount = 1;
        descriptorWrites[4].pImageInfo = &environmentMapInfo;
        
        vkUpdateDescriptorSets(m_device->device, 5, descriptorWrites, 0, nullptr);
        writeShadowDescriptors(i);
        writeInstanceDescriptors(static_cast<uint32_t>(i));
        writeHistoryDescriptor(m_descriptorSets[i]);
    }
    
    return true;
}

void EngineFrameRenderer::writeHistoryDescriptor(VkDescriptorSet set)
{
    const bool history = m_history.HasLastResult();
    const VkDescriptorImageInfo info{history ? m_temporal.LinearSampler() : m_dummyTexture.sampler,
                                     history ? m_history.LastResultView() : m_dummyTexture.imageView,
                                     history ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = 10;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &info;
    vkUpdateDescriptorSets(m_device->device, 1, &write, 0, nullptr);
}

void EngineFrameRenderer::releasePictureResources()
{
    m_temporal.DestroyHistory(m_history);
    if (m_outerSwapchain) return; // the rest is the main view's
    m_post.Release();
    m_fsr.Release();
    m_motion.Release();
}

void EngineFrameRenderer::updatePictureResources()
{
    releasePictureResources();
    m_view.hasPrevious = false;
    const bool main = !m_outerSwapchain;
    if (main && m_targets.motion && !m_motion.Create(m_device, *m_swapchain, m_skinned.boneSetLayout)) {
        m_motion.Release();
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create the motion vectors (moving objects follow the "
                     "camera's motion)\n";
    }
    const VkImageView motion = main ? m_motion.View() : VK_NULL_HANDLE;
    if (m_targets.history && ((!m_temporal.Ready() && !m_temporal.Init(m_device)) ||
                              !m_temporal.CreateHistory(*m_swapchain, motion, m_history))) {
        m_temporal.DestroyHistory(m_history);
        std::cerr << "[EngineFrameRenderer] Warning: Failed to create the temporal history (temporal accumulation and "
                     "screen-space reflections stay off)\n";
    }
    const PictureView hdr{m_swapchain->hdrImageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    PictureView histories[2], upscaled, lens;
    for (uint32_t i = 0; i < 2 && m_history.Exists(); ++i) histories[i].view = m_history.ResultView(i);
    if (main && m_targets.fsr != FsrMode::Off) {
        const PictureView inputs[FsrUpscaler::kInputs] = {hdr, histories[0], histories[1]};
        // FSR 3.1 reads the motion vectors every frame.
        if ((m_targets.fsr == FsrMode::Fsr3 && !motion) ||
            !m_fsr.Create(m_device, m_targets.fsr, *m_swapchain, inputs, motion)) {
            m_fsr.Release();
            if (m_targets.fsr == FsrMode::Fsr1) {
                std::cerr << "[EngineFrameRenderer] Warning: FSR 1 is unavailable; the picture is enlarged without it\n";
            }
        } else {
            upscaled.view = m_fsr.OutputView();
        }
    }
    if (main && m_targets.post) {
        const PictureView inputs[PostEffects::kInputs] = {hdr, histories[0], histories[1], upscaled};
        if (m_post.Create(m_device, *m_swapchain, inputs, motion)) {
            lens.view = m_post.OutputView();
        } else {
            m_post.Release();
            std::cerr << "[EngineFrameRenderer] Warning: Failed to create depth of field and motion blur (they stay off)\n";
        }
    }
    const std::pair<VkDescriptorSet, PictureView> shown[] = {{m_toneMap.historySets[0], histories[0]},
                                                             {m_toneMap.historySets[1], histories[1]},
                                                             {m_toneMap.upscaledSet, upscaled},
                                                             {m_toneMap.lensSet, lens}};
    for (const auto& [set, picture] : shown) {
        if (!picture.view) continue;
        const VkDescriptorImageInfo input{VK_NULL_HANDLE, hdr.view, hdr.layout};
        const VkDescriptorImageInfo result{m_toneMap.sampler, picture.view, picture.layout};
        VkWriteDescriptorSet writes[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET},
                                          {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
        for (VkWriteDescriptorSet& write : writes) {
            write.dstSet = set;
            write.descriptorCount = 1;
        }
        writes[0].dstBinding = 0;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        writes[0].pImageInfo = &input;
        writes[1].dstBinding = 2;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[1].pImageInfo = &result;
        vkUpdateDescriptorSets(m_device->device, 2, writes, 0, nullptr);
    }
    for (VkDescriptorSet set : m_descriptorSets) writeHistoryDescriptor(set); // none may name a released image
}

void EngineFrameRenderer::writeShadowDescriptors(size_t imageIndex)
{
    // The dummy texture stands in for a map that is not allocated; the lighting uniforms then sample neither.
    const std::pair<uint32_t, const ShadowMap*> maps[] = {{4, &m_directionalShadow}, {6, &m_localShadow}};
    for (const auto& [binding, map] : maps) {
        const VkDescriptorImageInfo info{map->IsValid() ? m_directionalShadow.sampler : m_dummyTexture.sampler,
                                         map->IsValid() ? map->imageView : m_dummyTexture.imageView,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = m_descriptorSets[imageIndex];
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(m_device->device, 1, &write, 0, nullptr);
    }
}

bool EngineFrameRenderer::createShadowResources()
{
    if (!m_device || !m_swapchain || !m_pipeline) return false;
    
    VkDevice device = m_device->device;
    // Create sampler with comparison function for PCF
    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE; // Far plane = 1.0
    samplerInfo.compareEnable = VK_FALSE; // We'll sample and compare in shader
    samplerInfo.maxAnisotropy = 1.0f;
    
    if (vkCreateSampler(device, &samplerInfo, nullptr, &m_directionalShadow.sampler) != VK_SUCCESS) {
        std::cerr << "[ShadowMap] Failed to create sampler\n";
        return false;
    }
    
    // Create render pass for shadow map
    VkAttachmentDescription depthAttachment{};
    depthAttachment.format = VK_FORMAT_D32_SFLOAT;
    depthAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depthAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depthAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depthAttachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    
    VkAttachmentReference depthAttachmentRef{};
    depthAttachmentRef.attachment = 0;
    depthAttachmentRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 0;
    subpass.pDepthStencilAttachment = &depthAttachmentRef;
    
    // Two subpass dependencies:
    // [0] Ensure previous frame's shader reads complete before depth writes begin
    // [1] Ensure depth writes complete before next render pass samples the shadow map
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependencies[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    // The local atlas's pass (below) also reads what earlier frames left in it.
    dependencies[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    dependencies[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    
    VkRenderPassCreateInfo renderPassInfo{};
    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    renderPassInfo.attachmentCount = 1;
    renderPassInfo.pAttachments = &depthAttachment;
    renderPassInfo.subpassCount = 1;
    renderPassInfo.pSubpasses = &subpass;
    renderPassInfo.dependencyCount = 2;
    renderPassInfo.pDependencies = dependencies;
    
    if (vkCreateRenderPass(device, &renderPassInfo, nullptr, &m_directionalShadow.renderPass) != VK_SUCCESS) {
        std::cerr << "[ShadowMap] Failed to create render pass\n";
        return false;
    }
    // The same pass keeping what the map holds: point and spot shadow tiles that did not change are not drawn again.
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depthAttachment.initialLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (vkCreateRenderPass(device, &renderPassInfo, nullptr, &m_localShadowLoadPass) != VK_SUCCESS) {
        std::cerr << "[ShadowMap] Failed to create render pass\n";
        return false;
    }
    
    // Set 0 is the main set (instance rows, shaders/shadowmap.vert); the push constant is the light view-projection.
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(Mat4);
    
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &m_pipeline->descriptorSetLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;
    
    if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_directionalShadow.pipelineLayout) != VK_SUCCESS) {
        std::cerr << "[ShadowMap] Failed to create pipeline layout\n";
        return false;
    }
    
    // Load shadow shaders - try multiple paths for compatibility
    auto loadShader = [device](const std::string& name) -> VkShaderModule {
        const std::string candidates[] = {
            "shaders/" + name,
            "../shaders/" + name,
            "build/Release/shaders/" + name,
            "../build/Release/shaders/" + name
        };
        for (const auto& path : candidates) {
            std::ifstream file(path, std::ios::ate | std::ios::binary);
            if (!file.is_open()) continue;
            size_t fileSize = static_cast<size_t>(file.tellg());
            std::vector<char> code(fileSize);
            file.seekg(0);
            file.read(code.data(), fileSize);
            file.close();
            
            VkShaderModuleCreateInfo createInfo{};
            createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            createInfo.codeSize = code.size();
            createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
            
            VkShaderModule shaderModule;
            if (Hephaestus::CreateShaderModuleCounted(device, &createInfo, nullptr, &shaderModule) != VK_SUCCESS) {
                return VK_NULL_HANDLE;
            }
            return shaderModule;
        }
        return VK_NULL_HANDLE;
    };
    
    VkShaderModule vertShader = loadShader("shadowmap.vert.spv");
    VkShaderModule fragShader = loadShader("shadowmap.frag.spv");
    
    if (vertShader == VK_NULL_HANDLE || fragShader == VK_NULL_HANDLE) {
        std::cerr << "[ShadowMap] Failed to load shadow shaders\n";
        if (vertShader) vkDestroyShaderModule(device, vertShader, nullptr);
        if (fragShader) vkDestroyShaderModule(device, fragShader, nullptr);
        return false;
    }
    
    VkPipelineShaderStageCreateInfo shaderStages[2]{};
    shaderStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    shaderStages[0].module = vertShader;
    shaderStages[0].pName = "main";
    shaderStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    shaderStages[1].module = fragShader;
    shaderStages[1].pName = "main";
    
    // Vertex input - only position needed
    VkVertexInputBindingDescription bindingDescription{};
    bindingDescription.binding = 0;
    bindingDescription.stride = sizeof(Vertex); // Same vertex format as main mesh
    bindingDescription.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    
    VkVertexInputAttributeDescription attributeDescription{};
    attributeDescription.binding = 0;
    attributeDescription.location = 0;
    attributeDescription.format = VK_FORMAT_R32G32B32_SFLOAT;
    attributeDescription.offset = 0;
    
    VkPipelineVertexInputStateCreateInfo vertexInputInfo{};
    vertexInputInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInputInfo.vertexBindingDescriptionCount = 1;
    vertexInputInfo.pVertexBindingDescriptions = &bindingDescription;
    vertexInputInfo.vertexAttributeDescriptionCount = 1;
    vertexInputInfo.pVertexAttributeDescriptions = &attributeDescription;
    
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    inputAssembly.primitiveRestartEnable = VK_FALSE;
    
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;
    
    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.lineWidth = 1.0f;
    // Match the main mesh pass: no culling so single-sided floors and
    // imported meshes with either winding still write shadow depth.
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_TRUE;
    rasterizer.depthBiasConstantFactor = 1.5f;
    rasterizer.depthBiasSlopeFactor = 1.5f;
    
    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.sampleShadingEnable = VK_FALSE;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    
    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;
    
    // No color blending - depth only
    VkPipelineColorBlendStateCreateInfo colorBlending{};
    colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlending.attachmentCount = 0;
    
    // Enable dynamic viewport and scissor for CSM atlas rendering
    VkDynamicState dynamicStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;
    
    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = shaderStages;
    pipelineInfo.pVertexInputState = &vertexInputInfo;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlending;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = m_directionalShadow.pipelineLayout;
    pipelineInfo.renderPass = m_directionalShadow.renderPass;
    pipelineInfo.subpass = 0;
    
    if (Hephaestus::CreateGraphicsPipelinesCounted(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_directionalShadow.pipeline) != VK_SUCCESS) {
        std::cerr << "[ShadowMap] Failed to create graphics pipeline\n";
        vkDestroyShaderModule(device, vertShader, nullptr);
        vkDestroyShaderModule(device, fragShader, nullptr);
        return false;
    }
    
    vkDestroyShaderModule(device, vertShader, nullptr);
    vkDestroyShaderModule(device, fragShader, nullptr);
    
    return true;
}

bool EngineFrameRenderer::createBillboardResources()
{
    if (!m_device || !m_swapchain || !m_pipeline) return false;

    VkDevice device = m_device->device;
    size_t imageCount = m_swapchain->images.size();

    // ── 1. Load icon textures ────────────────────────────────────────────
    auto loadTex = [&](VulkanTexture& tex, const std::string& filename) -> bool {
        const std::string candidates[] = {
            "editor/assets/billboards/" + filename,
            "../editor/assets/billboards/" + filename,
            "build/Release/editor/assets/billboards/" + filename,
            "../build/Release/editor/assets/billboards/" + filename
        };
        for (const auto& path : candidates) {
            if (tex.LoadFromFile(m_device->allocator, device, m_device->physicalDevice,
                                 m_device->commandPool, m_device->graphicsQueue, path, false)) {
                std::cout << "[Billboard] Loaded texture: " << path << "\n";
                return true;
            }
        }
        return false;
    };

    constexpr size_t kIconCount = static_cast<size_t>(Hephaestus::EditorIcon::Count);
    std::array<bool, kIconCount> iconLoaded{};
    size_t loadedIcons = 0;
    for (size_t i = 0; i < kIconCount; ++i) {
        const char* file = Hephaestus::EditorIconFileName(static_cast<Hephaestus::EditorIcon>(i));
        // Kept across swapchain recreation, so only the first call reads the files.
        iconLoaded[i] = m_editorIconTextures[i].image != VK_NULL_HANDLE || loadTex(m_editorIconTextures[i], file);
        if (iconLoaded[i]) {
            ++loadedIcons;
        } else {
            std::cerr << "[Billboard] No icon image " << file << "; that icon is not drawn\n";
        }
    }

    // ── 2. Descriptor set layout for billboard: binding 0 = UBO, binding 1 = sampler
    VkDescriptorSetLayoutBinding bindings[2] = {};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo layoutCI{};
    layoutCI.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutCI.bindingCount = 2;
    layoutCI.pBindings = bindings;

    if (vkCreateDescriptorSetLayout(device, &layoutCI, nullptr, &m_billboardPipeline.descriptorLayout) != VK_SUCCESS) {
        std::cerr << "[Billboard] Failed to create descriptor set layout\n";
        return false;
    }

    // ── 3. Descriptor pool (one set per loaded icon per frame)
    const uint32_t totalSets = static_cast<uint32_t>(imageCount * std::max<size_t>(loadedIcons, 1));
    VkDescriptorPoolSize poolSizes[2] = {};
    poolSizes[0] = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, totalSets };
    poolSizes[1] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, totalSets };

    VkDescriptorPoolCreateInfo poolCI{};
    poolCI.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolCI.poolSizeCount = 2;
    poolCI.pPoolSizes = poolSizes;
    poolCI.maxSets = totalSets;

    if (vkCreateDescriptorPool(device, &poolCI, nullptr, &m_billboardDescriptorPool) != VK_SUCCESS) {
        std::cerr << "[Billboard] Failed to create descriptor pool\n";
        return false;
    }

    // ── 4. Allocate + write descriptor sets per light type per frame
    auto allocAndWrite = [&](std::vector<VkDescriptorSet>& sets, const VulkanTexture& tex) -> bool {
        sets.resize(imageCount);
        std::vector<VkDescriptorSetLayout> layouts(imageCount, m_billboardPipeline.descriptorLayout);

        VkDescriptorSetAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_billboardDescriptorPool;
        allocInfo.descriptorSetCount = static_cast<uint32_t>(imageCount);
        allocInfo.pSetLayouts = layouts.data();

        if (vkAllocateDescriptorSets(device, &allocInfo, sets.data()) != VK_SUCCESS)
            return false;

        for (size_t i = 0; i < imageCount; ++i) {
            VkDescriptorBufferInfo bufInfo{};
            bufInfo.buffer = m_uniformBuffers[i].buffer;
            bufInfo.offset = 0;
            bufInfo.range  = sizeof(UniformBufferObject);

            VkDescriptorImageInfo imgInfo{};
            imgInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            imgInfo.imageView   = tex.imageView;
            imgInfo.sampler     = tex.sampler;

            VkWriteDescriptorSet writes[2] = {};
            writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[0].dstSet = sets[i];
            writes[0].dstBinding = 0;
            writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[0].descriptorCount = 1;
            writes[0].pBufferInfo = &bufInfo;

            writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[1].dstSet = sets[i];
            writes[1].dstBinding = 1;
            writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[1].descriptorCount = 1;
            writes[1].pImageInfo = &imgInfo;

            vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
        }
        return true;
    };

    for (size_t i = 0; i < kIconCount; ++i) {
        if (iconLoaded[i] && !allocAndWrite(m_editorIconSets[i], m_editorIconTextures[i])) {
            std::cerr << "[Billboard] Failed to allocate/write descriptor sets\n";
            return false;
        }
    }

    // ── 5. Create the billboard graphics pipeline (reuse VulkanPipeline helper)
    auto bbPipeline = std::make_unique<VulkanPipeline>();
    bbPipeline->CreateBillboardPipeline(device, m_swapchain->renderPass,
                                        m_swapchain->extent, m_billboardPipeline.descriptorLayout);
    m_billboardPipeline.pipeline = bbPipeline->pipeline;
    m_billboardPipeline.layout   = bbPipeline->layout;
    // Prevent the helper from destroying handles we just took ownership of
    bbPipeline->pipeline = VK_NULL_HANDLE;
    bbPipeline->layout = VK_NULL_HANDLE;
    bbPipeline->ownsDescriptorSetLayout = false;

    // ── 6. Create billboard ID pipeline for entity picking ───────────────
    if (m_idPicker.initialized) {
        // Load billboard_id shaders
        auto loadShader = [device](const std::string& name) -> VkShaderModule {
            const std::string candidates[] = {
                "shaders/" + name, "../shaders/" + name,
                "build/Release/shaders/" + name, "../build/Release/shaders/" + name
            };
            for (const auto& path : candidates) {
                std::ifstream file(path, std::ios::ate | std::ios::binary);
                if (!file.is_open()) continue;
                size_t sz = static_cast<size_t>(file.tellg());
                std::vector<char> code(sz);
                file.seekg(0);
                file.read(code.data(), sz);
                file.close();
                VkShaderModuleCreateInfo ci{};
                ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
                ci.codeSize = code.size();
                ci.pCode = reinterpret_cast<const uint32_t*>(code.data());
                VkShaderModule sm;
                if (Hephaestus::CreateShaderModuleCounted(device, &ci, nullptr, &sm) == VK_SUCCESS) return sm;
            }
            return VK_NULL_HANDLE;
        };

        VkShaderModule vertSM = loadShader("billboard_id.vert.spv");
        VkShaderModule fragSM = loadShader("billboard_id.frag.spv");

        if (vertSM && fragSM) {
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vertSM;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fragSM;
            stages[1].pName = "main";

            VkPipelineVertexInputStateCreateInfo vertInput{};
            vertInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

            VkPipelineInputAssemblyStateCreateInfo ia{};
            ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

            VkPipelineViewportStateCreateInfo vps{};
            vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            vps.viewportCount = 1;
            vps.scissorCount = 1;

            VkPipelineRasterizationStateCreateInfo rast{};
            rast.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            rast.polygonMode = VK_POLYGON_MODE_FILL;
            rast.lineWidth = 1.0f;
            rast.cullMode = VK_CULL_MODE_NONE;
            rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;

            VkPipelineMultisampleStateCreateInfo ms{};
            ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

            VkPipelineDepthStencilStateCreateInfo ds{};
            ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
            ds.depthTestEnable = VK_TRUE;
            ds.depthWriteEnable = VK_TRUE;
            ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

            VkPipelineColorBlendAttachmentState cba{};
            cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
            cba.blendEnable = VK_FALSE;

            VkPipelineColorBlendStateCreateInfo cb{};
            cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            cb.attachmentCount = 1;
            cb.pAttachments = &cba;

            VkDynamicState dynStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
            VkPipelineDynamicStateCreateInfo dynState{};
            dynState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dynState.dynamicStateCount = 2;
            dynState.pDynamicStates = dynStates;

            // Push constants: vec3 pos(12) + float size(4) + uint entityId(4) + uint[3] padding(12) = 32
            VkPushConstantRange pcRange{};
            pcRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
            pcRange.offset = 0;
            pcRange.size = sizeof(BillboardIdPipeline::PushConstants);

            VkDescriptorSetLayout camLayout = m_pipeline->descriptorSetLayout;
            VkPipelineLayoutCreateInfo plCI{};
            plCI.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            plCI.setLayoutCount = 1;
            plCI.pSetLayouts = &camLayout;
            plCI.pushConstantRangeCount = 1;
            plCI.pPushConstantRanges = &pcRange;

            if (vkCreatePipelineLayout(device, &plCI, nullptr, &m_billboardIdPipeline.layout) == VK_SUCCESS) {
                VkGraphicsPipelineCreateInfo pci{};
                pci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
                pci.stageCount = 2;
                pci.pStages = stages;
                pci.pVertexInputState = &vertInput;
                pci.pInputAssemblyState = &ia;
                pci.pViewportState = &vps;
                pci.pRasterizationState = &rast;
                pci.pMultisampleState = &ms;
                pci.pDepthStencilState = &ds;
                pci.pColorBlendState = &cb;
                pci.pDynamicState = &dynState;
                pci.layout = m_billboardIdPipeline.layout;
                pci.renderPass = m_idPicker.renderPass;
                pci.subpass = 0;

                if (Hephaestus::CreateGraphicsPipelinesCounted(device, VK_NULL_HANDLE, 1, &pci, nullptr,
                                              &m_billboardIdPipeline.pipeline) == VK_SUCCESS) {
                    m_billboardIdPipeline.initialized = true;
                    std::cout << "[Billboard] ID picking pipeline created\n";
                }
            }
        }
        if (vertSM) vkDestroyShaderModule(device, vertSM, nullptr);
        if (fragSM) vkDestroyShaderModule(device, fragSM, nullptr);
    }

    m_billboardPipeline.initialized = true;
    std::cout << "[Billboard] Resources initialized (" << imageCount << " frames)\n";
    return true;
}

// ============================================================================
// Private: Per-Frame Updates
// ============================================================================

void EngineFrameRenderer::updateCameraUBO(uint32_t imageIndex, const RenderScene* scene, const RenderCamera& camera,
                                          const FrameRenderConfig& config)
{
    const Mat4 lastViewProj = Mat4::Multiply(m_view.projection, m_view.view);
    constexpr float DEG_TO_RAD = 3.1415926535f / 180.0f;
    
    float yawR = camera.yawDeg * DEG_TO_RAD;
    float pitchR = camera.pitchDeg * DEG_TO_RAD;
    
    Vec3 position{camera.positionX, camera.positionY, camera.positionZ};
    Vec3 front{
        std::cos(yawR) * std::cos(pitchR),
        std::sin(pitchR),
        std::sin(yawR) * std::cos(pitchR)
    };
    front = vnorm(front);
    const float rollR = camera.rollDeg * DEG_TO_RAD;
    const Mat4 viewFrame = Hephaestus::MakeCameraViewFrame(position, yawR, pitchR, rollR);
    const Vec3 up = rollR == 0.0f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{viewFrame.m[4], viewFrame.m[5], viewFrame.m[6]};
    
    UniformBufferObject ubo{};
    ubo.view = Mat4::LookAt(position, vadd(position, front), up);
    
    uint32_t safeWidth = std::max(m_swapchain->extent.width, 1u);
    uint32_t safeHeight = std::max(m_swapchain->extent.height, 1u);
    float aspect = static_cast<float>(safeWidth) / static_cast<float>(safeHeight);
    
    if (camera.projectionMode == ProjectionMode::Orthographic) {
        const float halfH = std::max(camera.orthoHalfExtent, 0.01f);
        const float halfW = halfH * aspect;
        ubo.proj = Mat4::Orthographic(-halfW, halfW, -halfH, halfH, camera.nearPlane, camera.farPlane);
    } else {
        const float fovDeg = (camera.fovDeg > 0.1f) ? camera.fovDeg : 60.0f;
        ubo.proj = Mat4::Perspective(fovDeg * DEG_TO_RAD, aspect, camera.nearPlane, camera.farPlane);
    }
    ubo.viewPos = position;
    m_view.view = ubo.view;
    m_view.projection = ubo.proj;
    m_view.position = position;
    m_view.frame = viewFrame;
    m_view.cameraDepth = Vec4(camera.nearPlane, camera.farPlane,
                              camera.projectionMode == ProjectionMode::Orthographic ? 0.0f : 1.0f, 0.0f);
    ViewKey key;
    if (scene) {
        key.scene = scene->SceneIdentity();
        key.generation = scene->Generation();
        if (config.isPlaying && scene->ActiveCamera()) {
            key.camera = static_cast<uint32_t>(scene->ActiveCamera()->view.entity);
        }
    }
    key.position = position;
    key.forward = front;
    key.focalScale = std::fabs(ubo.proj.m[5]);
    key.perspective = camera.projectionMode != ProjectionMode::Orthographic;
    m_view.cut = !m_view.hasPrevious || IsCameraCut(m_view.key, key);
    m_view.key = key;
    m_view.hasPrevious = true;
    if (m_view.cut) m_history.Reset();
    m_view.previousViewProj = m_view.cut ? Mat4::Multiply(ubo.proj, ubo.view) : lastViewProj;
    const FramePicture picture = viewPicture();
    if (picture.jitter.x != 0.0f || picture.jitter.y != 0.0f) {
        // Clip x and y gain jitter * w, which moves the picture by the jitter in drawn pixels. Culling, shadows and
        // everything kept for the next frame use the unjittered projection (m_view).
        const int column = key.perspective ? 8 : 12;
        ubo.proj.m[column] += 2.0f * picture.jitter.x / static_cast<float>(picture.scene.width);
        ubo.proj.m[column + 1] += 2.0f * picture.jitter.y / static_cast<float>(picture.scene.height);
    }
    m_view.drawnProjection = ubo.proj;
    // Wireframe still uses Lit/Unlit shading branch; polygon mode is selected per draw.
    ubo.shadingMode = config.shadingMode == ViewShadingMode::Unlit       ? 1.0f
                      : config.shadingMode == ViewShadingMode::Levels    ? 2.0f
                      : config.shadingMode == ViewShadingMode::LightCost ? 3.0f
                                                                         : 0.0f;
    ubo.time = static_cast<float>(m_shaderTime);
    if (picture.scene.width < m_swapchain->extent.width) {
        ubo.mipBias = std::log2(static_cast<float>(picture.scene.width) / static_cast<float>(safeWidth));
    }
    
    void* mapped = nullptr;
    vmaMapMemory(m_device->allocator, m_uniformBuffers[imageIndex].allocation, &mapped);
    std::memcpy(mapped, &ubo, sizeof(ubo));
    Hephaestus::CountUpload(sizeof(ubo));
    vmaUnmapMemory(m_device->allocator, m_uniformBuffers[imageIndex].allocation);
}

LightView EngineFrameRenderer::lightView(const RenderCamera& camera) const
{
    constexpr float kDegrees = 3.14159265f / 180.0f;
    const float yaw = camera.yawDeg * kDegrees, pitch = camera.pitchDeg * kDegrees;
    LightView view;
    view.position = Vec3(camera.positionX, camera.positionY, camera.positionZ);
    view.forward = Vec3(std::cos(pitch) * std::cos(yaw), std::sin(pitch), std::cos(pitch) * std::sin(yaw));
    if (camera.projectionMode != ProjectionMode::Orthographic) {
        // Half the diagonal, so lights in the corners of a wide view still count.
        const float aspect = static_cast<float>(std::max(m_swapchain->extent.width, 1u)) /
                             static_cast<float>(std::max(m_swapchain->extent.height, 1u));
        const float halfFovY = (camera.fovDeg > 0.1f ? camera.fovDeg : 60.0f) * 0.5f * kDegrees;
        view.halfFov = std::atan(std::tan(halfFovY) * std::sqrt(1.0f + aspect * aspect));
    }
    return view;
}

const std::vector<GridLight>& EngineFrameRenderer::glowingLights(const RenderScene& scene, bool playing)
{
    static const std::vector<GridLight> none;
    if (!m_materialsGlow) return none;
    // The stamp without the retries for textures that did not load: they change no glow.
    const uint64_t materials = m_materialCache.Epoch() + m_materialCache.GetTotals().materialInvalidations;
    m_emissiveLights.Update(
        scene, {scene.SceneIdentity(), scene.Generation(), materials, playing}, m_meshes.MeshBoundsRevision(),
        [&](const RenderObject& object) {
            EmissiveLights::Glow glow;
            const int slots = static_cast<int>(m_materialSource.SlotCount(object));
            for (int slot = 0; slot < slots && glow.intensity <= 0.0f; ++slot) {
                const auto& material =
                    *reinterpret_cast<const MaterialUBO*>(m_materialRegistry.Data(resolvedMaterial(scene, object, slot).entry));
                if (std::max({material.emissive.x, material.emissive.y, material.emissive.z}) <= 0.0f) continue;
                glow.color = material.emissive;
                glow.intensity = material.emissiveStrength * material.emissiveLight;
            }
            if (glow.intensity <= 0.0f) return glow;
            for (const size_t handle : object.meshParts) {
                Hephaestus::RenderMeshBounds bounds;
                if (m_meshes.MeshBounds(handle, bounds)) ExpandAabb(glow.bounds, bounds.bounds);
            }
            return glow;
        });
    return m_emissiveLights.Lights();
}

void EngineFrameRenderer::updateLightingUBO(uint32_t imageIndex, const RenderScene* scene, const RenderCamera& camera,
                                            bool playing, float deltaTime)
{
    LightingUBO lightUBO{};
    
    // Default ambient lighting
    lightUBO.ambientColorIntensity = Vec4(0.1f, 0.1f, 0.15f, 0.3f);
    lightUBO.environmentReflectionParams = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
    
    // Default directional light
    lightUBO.dirLightDirIntensity = Vec4(0.0f, -1.0f, 0.0f, 0.5f);
    lightUBO.dirLightColor = Vec4(1.0f, 1.0f, 1.0f, 1.0f);
    
    // Default shadow parameters - disabled
    lightUBO.dirShadowParams = Vec4(0.005f, 0.5f, 1.0f / m_directionalShadow.resolution, 0.0f);
    lightUBO.dirLightViewProj = Mat4::Identity();
    
    lightUBO.pointLightCount = 0;
    lightUBO.spotLightCount = 0;
    for (int i = 0; i < 16; ++i) {
        lightUBO.pointShadowParams[i] = Vec4(-1.0f, 0.0f, 0.0f, 0.0f);
        lightUBO.spotShadowParams[i] = Vec4(-1.0f, 0.0f, 0.0f, 0.0f);
    }
    m_localShadowJobs.clear();
    m_gridLights.clear();
    m_sampledCascadesValid = false;
    m_traceShadows = false;
    m_sunRayTraced = false;
    const bool canTrace = m_probeGI.HardwareRayTracingAvailable() && m_quality.rayTracing;
    // A scene with more lights than a setting allows keeps the nearest ones. Standard Fidelity at the full limits
    // keeps the first in scene order instead, as it always has. Area lights count as spot lights.
    std::vector<const RenderLight*> chosen[2]; // [spot]; empty: no selection needed
    bool limited[2] = {};
    if (scene) {
        const LightView view = lightView(camera);
        for (const bool spot : {false, true}) {
            auto& list = chosen[spot];
            std::vector<const RenderLight*> casters;
            for (const RenderLight& light : scene->Lights()) {
                const LightType type = light.light.type;
                if (!light.light.enabled || type == LightType::Directional || (type != LightType::Point) != spot) continue;
                list.push_back(&light);
            }
            if (list.size() > m_quality.localLights && (m_quality.localLights != kMaxLocalLights || m_features.nearestLights)) {
                const auto distance = [&](const RenderLight* light) {
                    const Vec3 d = vsub(light->position, view.position);
                    return vdot(d, d);
                };
                std::stable_sort(list.begin(), list.end(),
                                 [&](const RenderLight* a, const RenderLight* b) { return distance(a) < distance(b); });
                list.resize(m_quality.localLights);
                std::sort(list.begin(), list.end()); // by address: keeps() searches it
                limited[spot] = true;
            }
            for (const RenderLight* light : list) {
                if (light->light.castShadows && !(canTrace && light->light.rayTracedShadows)) casters.push_back(light);
            }
            constexpr float kShadowFadeSeconds = 0.25f;
            m_shadowSlots.Assign(!spot, casters, spot ? m_quality.shadowedSpotLights : m_quality.shadowedPointLights, view,
                                 m_view.cut ? 1.0f : deltaTime / kShadowFadeSeconds);
        }
    }
    const auto keeps = [&](const RenderLight& light) {
        const bool spot = light.light.type != LightType::Point;
        return !limited[spot] || std::binary_search(chosen[spot].begin(), chosen[spot].end(), &light);
    };
    constexpr float kLocalShadowNear = 0.05f;
    auto addShadowTile = [&](uint32_t tile, const Vec3& pos, const Vec3& forward, const Vec3& up, float fovY, float range,
                             int face) {
        const Mat4 view = Mat4::LookAt(pos, vadd(pos, forward), up);
        const Mat4 proj = Mat4::Perspective(fovY, 1.0f, kLocalShadowNear, std::max(range, kLocalShadowNear * 2.0f));
        lightUBO.localShadowViewProj[tile] = Mat4::Multiply(proj, view);
        m_localShadowJobs.push_back({lightUBO.localShadowViewProj[tile], pos, range, tile, face});
    };

    // If scene is provided, gather lights from it
    if (scene) {
        if (const EnvironmentComponent* firstEnvironment = scene->FirstEnvironment()) {
            const auto& env = *firstEnvironment;
            const bool enableReflections =
                env.type == EnvironmentComponent::BackgroundType::HDRI &&
                env.useAsIBL &&
                !env.hdriPath.empty() &&
                m_skybox.hasHDRI;
            if (enableReflections) {
                lightUBO.environmentReflectionParams = Vec4(std::max(0.0f, env.reflectionIntensity),
                                                            m_quality.reflections ? 1.0f : 0.0f,
                                                            1.0f, std::max(0.0f, env.hdriIntensity));
                for (int i = 0; i < 9; ++i) {
                    const auto& c = m_skybox.irradianceSH[i];
                    lightUBO.skyIrradianceSH[i] = Vec4(c[0], c[1], c[2], 0.0f);
                }
            }
        }

        // Every light goes into the light grid; the first ones of each kind also into the uniforms, which the probes and
        // older Material Graph programs read.
        uint32_t points = 0;
        uint32_t spots = 0;
        uint32_t areas = 0;
        const auto addGridLight = [&](const LightComponent& light, const Vec3& at, const Vec3& toward, const Vec4& shadow,
                                      float kind) {
            m_gridLights.push_back({Vec4(at.x, at.y, at.z, light.range),
                                    Vec4(light.color.x, light.color.y, light.color.z, light.intensity),
                                    Vec4(toward.x, toward.y, toward.z, light.innerConeAngle),
                                    Vec4(light.constant, light.linear, light.quadratic, light.outerConeAngle),
                                    Vec4(shadow.x, shadow.y, kind, shadow.w)});
        };
        // A light's shadow through one tile, over a square cone (spot and area lights).
        const auto coneShadow = [&](const RenderLight& renderLight, float fovY) {
            const LightComponent& light = renderLight.light;
            if (light.castShadows && canTrace && light.rayTracedShadows) {
                m_traceShadows = true;
                return Vec4(-2.0f, light.shadowStrength, light.range, 0.0f);
            }
            const int tile = light.castShadows && m_localShadow.IsValid() ? m_shadowSlots.Tile(renderLight) : -1;
            if (tile < 0) return Vec4(-1.0f, 0.0f, 0.0f, 0.0f);
            const Vec3& toward = renderLight.direction;
            const Vec3 up = std::fabs(toward.y) > 0.99f ? Vec3(1, 0, 0) : Vec3(0, 1, 0);
            addShadowTile(static_cast<uint32_t>(tile), renderLight.position, toward, up, fovY, light.range, -1);
            return Vec4(static_cast<float>(tile), light.shadowStrength * m_shadowSlots.Strength(renderLight), light.range,
                        std::tan(fovY * 0.5f));
        };

        for (const RenderLight& renderLight : scene->Lights()) {
            const LightComponent& light = renderLight.light;
            
            // Skip disabled lights
            if (!light.enabled) continue;

            // Match runtime semantics: directional and spot lights point along transformed local -Z.
            Vec3 lightPos{0.0f, 0.0f, 0.0f};
            Vec3 lightDir{0.0f, -1.0f, 0.0f};
            if (renderLight.hasTransform) {
                lightPos = renderLight.position;
                lightDir = renderLight.direction;
            }
            
            if (light.type == LightType::Directional) {
                lightUBO.dirLightDirIntensity = Vec4(lightDir.x, lightDir.y, 
                                                     lightDir.z, light.intensity);
                lightUBO.dirLightColor = Vec4(light.color.x, light.color.y, light.color.z, 1.0f);
                
                // Debug: check why shadows might not be enabled
                static bool shadowConditionDebugPrinted = false;
                if (!shadowConditionDebugPrinted) {
                    std::cout << "[ShadowMap] Directional light found: IsValid=" << m_directionalShadow.IsValid()
                              << " castShadows=" << light.castShadows << "\n";
                    shadowConditionDebugPrinted = true;
                }
                
                // Set up shadow matrix - CSM cascades
                m_sunRayTraced = light.castShadows && canTrace && light.rayTracedShadows;
                if (m_sunRayTraced ||
                    (light.castShadows && m_directionalShadow.IsValid() && m_quality.sunShadowCascades > 0)) {
                    const int cascades = cascadeCount();
                    constexpr float D2R = 3.1415926535f / 180.0f;
                    uint32_t sw = std::max(m_swapchain->extent.width, 1u);
                    uint32_t sh = std::max(m_swapchain->extent.height, 1u);
                    float aspect = static_cast<float>(sw) / static_cast<float>(sh);
                    const float fovDeg = camera.fovDeg > 0.1f ? camera.fovDeg : 60.0f;
                    float fovY = fovDeg * D2R;
                    
                    float maxRange = light.shadowAutoFit 
                        ? std::max(10.0f, std::min(camera.farPlane, light.shadowMaxDistance))
                        : light.shadowDistance;
                    
                    // Compute cascade splits
                    float splits[CSM_CASCADE_COUNT + 1];
                    ComputeCascadeSplits(camera.nearPlane, maxRange, splits, cascades);
                    
                    // Compute VP matrix for each cascade
                    float radii[CSM_CASCADE_COUNT] = {};
                    float depthRanges[CSM_CASCADE_COUNT] = {};
                    for (int c = 0; c < CSM_CASCADE_COUNT; c++) {
                        if (c >= cascades) { // unused: the same as the last
                            lightUBO.cascadeViewProj[c] = lightUBO.cascadeViewProj[c - 1];
                            radii[c] = radii[c - 1];
                            depthRanges[c] = depthRanges[c - 1];
                            continue;
                        }
                        lightUBO.cascadeViewProj[c] = ComputeCascadeShadowVP(
                            camera.positionX, camera.positionY, camera.positionZ,
                            camera.yawDeg, camera.pitchDeg,
                            splits[c], splits[c + 1],
                            fovY, aspect, lightDir, &radii[c], &depthRanges[c]);
                    }
                    const float tileResolution = static_cast<float>(m_directionalShadow.resolution / 2);
                    lightUBO.cascadeTexelWorld = Vec4(2.0f * radii[0] / tileResolution, 2.0f * radii[1] / tileResolution,
                                                      2.0f * radii[2] / tileResolution, 2.0f * radii[3] / tileResolution);
                    lightUBO.cascadeDepthRange = Vec4(depthRanges[0], depthRanges[1], depthRanges[2], depthRanges[3]);
                    const float sunHalfAngle = std::clamp(light.sunAngularDiameter, 0.0f, 10.0f) * 0.5f * 0.01745329252f;
                    m_traceShadows |= m_sunRayTraced;
                    lightUBO.shadowBiasWorld = Vec4(std::max(0.0f, light.shadowBias),
                                                    std::max(0.0f, light.shadowNormalBias),
                                                    // 0 filters a fixed width: no search for how far the caster is.
                                                    m_quality.softSunShadows ? std::tan(sunHalfAngle) : 0.0f,
                                                    m_sunRayTraced ? 1.0f : 0.0f);
                    lightUBO.cascadeSplits = Vec4(splits[1], splits[2], splits[3], splits[4]);
                    lightUBO.cascadeCount = cascades;
                    for (int c = 0; c < CSM_CASCADE_COUNT; ++c) {
                        m_sampledCascadeVP[c] = lightUBO.cascadeViewProj[c];
                        m_sampledCascadeSplits[c] = splits[c + 1];
                    }
                    m_sampledCascadesValid = true;
                    
                    // Set first cascade as the legacy dirLightViewProj (vertex shader backward compat)
                    lightUBO.dirLightViewProj = lightUBO.cascadeViewProj[0];
                    
                    // Enable shadows - bias, strength, texel size in atlas UV space (full resolution), enabled
                    float cascadeTexelSize = 1.0f / static_cast<float>(m_directionalShadow.resolution);
                    lightUBO.dirShadowParams = Vec4(light.shadowBias, light.shadowStrength,
                                                    cascadeTexelSize, 1.0f);
                }
            } else if (light.type == LightType::Point && points < kMaxLocalLights && keeps(renderLight)) {
                Vec4 shadow(-1.0f, 0.0f, 0.0f, 0.0f);
                if (light.castShadows && canTrace && light.rayTracedShadows) {
                    shadow = Vec4(-2.0f, light.shadowStrength, light.range, 0.0f);
                    m_traceShadows = true;
                } else if (const int base = light.castShadows && m_localShadow.IsValid() ? m_shadowSlots.Tile(renderLight) : -1;
                           base >= 0) {
                    const Vec3 faces[6] = {Vec3(1, 0, 0), Vec3(-1, 0, 0), Vec3(0, 1, 0),
                                           Vec3(0, -1, 0), Vec3(0, 0, 1), Vec3(0, 0, -1)};
                    for (int f = 0; f < 6; ++f) {
                        const Vec3 up = (f == 2 || f == 3) ? Vec3(0, 0, 1) : Vec3(0, 1, 0);
                        addShadowTile(static_cast<uint32_t>(base + f), lightPos, faces[f], up, 1.5707963f, light.range, f);
                    }
                    shadow = Vec4(static_cast<float>(base), light.shadowStrength * m_shadowSlots.Strength(renderLight), light.range,
                                  1.0f);
                }
                if (points < kUniformLights) {
                    lightUBO.pointLightPositions[points] = {lightPos.x, lightPos.y, lightPos.z, light.range};
                    lightUBO.pointLightColors[points] = {light.color.x, light.color.y, light.color.z, light.intensity};
                    lightUBO.pointLightAttenuation[points] = {
                        light.constant, light.linear, light.quadratic, light.addsToBakedLight ? 1.0f : 0.0f};
                    lightUBO.pointShadowParams[points] = shadow;
                }
                ++points;
                addGridLight(light, lightPos, lightDir, shadow, light.addsToBakedLight ? kGridBaked : kGridPoint);
            } else if (light.type == LightType::Spot && spots + areas < kMaxLocalLights && keeps(renderLight)) {
                // outerConeAngle is the full aperture; pad it so filtering at the cone edge stays in the tile.
                const Vec4 shadow = coneShadow(renderLight, std::min(light.outerConeAngle + 0.1f, 2.8f));
                if (spots < kUniformLights) {
                    lightUBO.spotLightPositions[spots] = {lightPos.x, lightPos.y, lightPos.z, light.range};
                    lightUBO.spotLightDirections[spots] = {lightDir.x, lightDir.y, lightDir.z, light.innerConeAngle};
                    lightUBO.spotLightColors[spots] = {light.color.x, light.color.y, light.color.z, light.intensity};
                    lightUBO.spotLightAttenuation[spots] = {light.constant, light.linear, light.quadratic,
                                                            light.outerConeAngle};
                    lightUBO.spotShadowParams[spots] = shadow;
                }
                ++spots;
                addGridLight(light, lightPos, lightDir, shadow, kGridSpot);
            } else if (light.type == LightType::Area && spots + areas < kMaxLocalLights && keeps(renderLight)) {
                // Only in the grid: the probes see the uniforms' points and spots. Its shadow is a spot shadow from the
                // panel's middle over the half-space it lights.
                addGridLight(light, lightPos, lightDir, coneShadow(renderLight, 2.8f), kGridArea);
                GridLight& area = m_gridLights.back();
                const float halfWidth = std::max(light.areaWidth, 0.01f) * 0.5f, halfHeight = std::max(light.areaHeight, 0.01f) * 0.5f;
                area.positionRange.w += std::sqrt(halfWidth * halfWidth + halfHeight * halfHeight); // reach from a corner
                area.directionInner.w = halfHeight;
                area.attenuation = Vec4(renderLight.right.x, renderLight.right.y, renderLight.right.z, halfWidth);
                ++areas;
            }
        }
        // Points before spots, the order the shaders have always added them up in.
        std::stable_partition(m_gridLights.begin(), m_gridLights.end(),
                              [](const GridLight& light) { return light.shadow.z < kGridSpot; });

        // Glowing meshes: the nearest when there are more than the setting allows.
        const std::vector<GridLight>& glows = glowingLights(*scene, playing);
        const size_t firstGlow = m_gridLights.size();
        for (const GridLight& glow : glows) {
            if (glow.positionRange.w > 0.0f) m_gridLights.push_back(glow);
        }
        uint32_t glowing = static_cast<uint32_t>(m_gridLights.size() - firstGlow), glowsDropped = 0;
        if (glowing > m_quality.localLights) {
            const auto distance = [&](const GridLight& light) {
                const Vec3 d(light.positionRange.x - camera.positionX, light.positionRange.y - camera.positionY,
                             light.positionRange.z - camera.positionZ);
                return vdot(d, d);
            };
            std::nth_element(m_gridLights.begin() + firstGlow, m_gridLights.begin() + firstGlow + m_quality.localLights,
                             m_gridLights.end(),
                             [&](const GridLight& a, const GridLight& b) { return distance(a) < distance(b); });
            glowsDropped = glowing - m_quality.localLights;
            glowing = m_quality.localLights;
            m_gridLights.resize(firstGlow + glowing);
        }

        lightUBO.pointLightCount = static_cast<int>(std::min(points, kUniformLights));
        lightUBO.spotLightCount = static_cast<int>(std::min(spots, kUniformLights));
        const auto enabled = std::count_if(scene->Lights().begin(), scene->Lights().end(), [](const RenderLight& light) {
            return light.light.enabled && light.light.type != LightType::Directional;
        });
        m_lightCounts = {points, spots, areas, glowing, static_cast<uint32_t>(enabled) - points - spots - areas + glowsDropped};
    }
    writeLightGrid(imageIndex, lightUBO);
    lightUBO.oldLightTiles[0] =
        ((1u << lightUBO.pointLightCount) - 1u) | (((1u << lightUBO.spotLightCount) - 1u) << 16);
    // The frame number moves the pattern of every noisy term, which only accumulation can average out.
    auto store = [&] {
        const FramePicture picture = viewPicture();
        lightUBO.rayReflectionParams = Vec4(static_cast<float>(rayReflectionMode()), 0.3f, 0.6f,
                                            picture.accumulate || picture.fsr == FsrMode::Fsr3
                                                ? static_cast<float>(m_frameSerial % 4096u) : 0.0f);
        const bool reflectPrevious = scene && screenSpaceReflectionsWanted() && m_view.cameraDepth.z > 0.5f &&
                                     m_history.HasLastResult({scene->SceneIdentity(), scene->Generation()});
        lightUBO.ssrParams = Vec4(reflectPrevious ? 1.0f : 0.0f, m_view.cameraDepth.x, m_view.cameraDepth.y, 0.0f);
        if (reflectPrevious) {
            lightUBO.previousViewProj = m_history.LastViewProj();
            lightUBO.ssrHistoryScale = Vec4(m_history.LastScaleX(), m_history.LastScaleY(), 0.0f, 0.0f);
        }
        void* mapped = nullptr;
        vmaMapMemory(m_device->allocator, m_lightingBuffers[imageIndex].allocation, &mapped);
        std::memcpy(mapped, &lightUBO, sizeof(lightUBO));
        Hephaestus::CountUpload(sizeof(lightUBO));
        vmaFlushAllocation(m_device->allocator, m_lightingBuffers[imageIndex].allocation, 0, VK_WHOLE_SIZE);
        vmaUnmapMemory(m_device->allocator, m_lightingBuffers[imageIndex].allocation);
    };
    store();
    // Camera views share the frame's lights, light grid and shadow maps.
    forEachCameraView([&](const CameraViewRequest&, CameraViewTarget&) {
        lightUBO.secondaryView = 1.0f;
        store();
    });
}

bool EngineFrameRenderer::computeShadowCascades(const RenderScene& scene, const RenderCamera& camera)
{
    if (m_quality.sunShadowCascades == 0) return false;
    for (const RenderLight& renderLight : scene.Lights()) {
        const LightComponent& light = renderLight.light;
        if (renderLight.hasTransform && light.type == LightType::Directional && light.castShadows && light.enabled) {
            const Vec3 lightDir = renderLight.direction;
            
            constexpr float D2R = 3.1415926535f / 180.0f;
            uint32_t sw = std::max(m_swapchain->extent.width, 1u);
            uint32_t sh = std::max(m_swapchain->extent.height, 1u);
            float aspect = static_cast<float>(sw) / static_cast<float>(sh);
            const float fovDeg = camera.fovDeg > 0.1f ? camera.fovDeg : 60.0f;
            float fovY = fovDeg * D2R;
            float maxRange = light.shadowAutoFit
                ? std::max(10.0f, std::min(camera.farPlane, light.shadowMaxDistance))
                : light.shadowDistance;
            
            float* splits = m_shadowCascadeSplits;
            ComputeCascadeSplits(camera.nearPlane, maxRange, splits, cascadeCount());
            
            for (int c = 0; c < cascadeCount(); c++) {
                m_shadowCascadeVP[c] = ComputeCascadeShadowVP(
                    camera.positionX, camera.positionY, camera.positionZ,
                    camera.yawDeg, camera.pitchDeg,
                    splits[c], splits[c + 1],
                    fovY, aspect, lightDir, &m_shadowCascadeRadius[c]);
            }
            m_shadowLightDirection = lightDir;
            m_shadowNormalBias = std::max(0.0f, light.shadowNormalBias);
            return true;
        }
    }
    return false;
}

void EngineFrameRenderer::recordShadowPass(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene, const RenderCamera& camera,
                                           const FrameRenderConfig& config)
{
    if (!m_directionalShadow.IsValid() || !scene) {
        static bool skipDebugPrinted = false;
        if (!skipDebugPrinted) {
            std::cout << "[ShadowPass] Skipping: IsValid=" << m_directionalShadow.IsValid()
                      << " scene=" << (scene != nullptr) << "\n";
            skipDebugPrinted = true;
        }
        return;
    }
    
    if (!m_hasShadowCascades) return;
    
    // Begin shadow render pass (clears the entire atlas)
    VkClearValue clearValue{};
    clearValue.depthStencil = {1.0f, 0};
    
    VkRenderPassBeginInfo renderPassInfo{};
    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    renderPassInfo.renderPass = m_directionalShadow.renderPass;
    renderPassInfo.framebuffer = m_directionalShadow.framebuffer;
    renderPassInfo.renderArea.offset = {0, 0};
    renderPassInfo.renderArea.extent = {m_directionalShadow.resolution, m_directionalShadow.resolution};
    renderPassInfo.clearValueCount = 1;
    renderPassInfo.pClearValues = &clearValue;
    
    vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    
    // 2x2 atlas offsets for 4 cascades
    uint32_t halfRes = m_directionalShadow.resolution / 2;
    int atlasOffsetX[4] = { 0, 1, 0, 1 };
    int atlasOffsetY[4] = { 0, 0, 1, 1 };
    
    // Render each cascade into its atlas quadrant
    for (int cascade = 0; cascade < cascadeCount(); cascade++) {
        // Set viewport and scissor to this cascade's quadrant
        VkViewport vp{};
        vp.x = static_cast<float>(atlasOffsetX[cascade] * halfRes);
        vp.y = static_cast<float>(atlasOffsetY[cascade] * halfRes);
        vp.width = static_cast<float>(halfRes);
        vp.height = static_cast<float>(halfRes);
        vp.minDepth = 0.0f;
        vp.maxDepth = 1.0f;
        vkCmdSetViewport(cmd, 0, 1, &vp);
        
        VkRect2D sc{};
        sc.offset = { static_cast<int32_t>(atlasOffsetX[cascade] * halfRes),
                      static_cast<int32_t>(atlasOffsetY[cascade] * halfRes) };
        sc.extent = { halfRes, halfRes };
        vkCmdSetScissor(cmd, 0, 1, &sc);
        
        // Each cascade draws the casters its own culling kept (prepareDrawLists).
        drawShadowBatches(cmd, imageIndex, m_shadowCascadeVP[cascade], m_drawLists.cascades[cascade]);
    }

    static bool shadowPassDebugPrinted = false;
    if (!shadowPassDebugPrinted) {
        std::cout << "[ShadowPass] CSM: Rendered " << cascadeCount() << " cascades\n";
        shadowPassDebugPrinted = true;
    }

    vkCmdEndRenderPass(cmd);
}

const MeshLodLevel* EngineFrameRenderer::chooseLevel(const RenderObject& object, size_t part, const MeshGPU& mesh,
                                                    bool remember)
{
    if (object.Has(kRenderViewModel)) return nullptr;
    // Pixels per mesh unit at the mesh's nearest point: projection scale over distance, times the object's scale.
    const Vec3 centre = vscale(vadd(mesh.bounds.min, mesh.bounds.max), 0.5f);
    const float* m = object.model.m;
    const Vec3 at(m[0] * centre.x + m[4] * centre.y + m[8] * centre.z + m[12],
                  m[1] * centre.x + m[5] * centre.y + m[9] * centre.z + m[13],
                  m[2] * centre.x + m[6] * centre.y + m[10] * centre.z + m[14]);
    const float scale =
        std::max({vlen(Vec3(m[0], m[1], m[2])), vlen(Vec3(m[4], m[5], m[6])), vlen(Vec3(m[8], m[9], m[10]))});
    const float radius = 0.5f * vlen(vsub(mesh.bounds.max, mesh.bounds.min)) * scale;
    float pixels = std::fabs(m_view.projection.m[5]) * static_cast<float>(SceneExtent().height) * 0.5f * scale;
    if (m_view.cameraDepth.z > 0.5f) {
        pixels /= std::max(vlen(vsub(at, m_view.position)) - radius, std::max(0.01f, m_view.cameraDepth.x));
    }
    const size_t key = object.id.index * kLevelParts + std::min(part, kLevelParts - 1);
    if (key >= m_drawnLevels.size()) m_drawnLevels.resize(key + kLevelParts, 0);
    const uint32_t current = std::min<uint32_t>(m_drawnLevels[key], static_cast<uint32_t>(mesh.lods.size()));
    const uint32_t chosen = SelectMeshLod(mesh.lods, pixels, static_cast<float>(m_quality.meshDetailError), current);
    if (remember) m_drawnLevels[key] = static_cast<uint8_t>(chosen);
    return chosen == 0 ? nullptr : &mesh.lods[chosen - 1];
}

void EngineFrameRenderer::noteLevel(uint32_t slot, size_t part, const MeshGPU& mesh, const MeshLodLevel* level)
{
    if (mesh.lods.empty() || m_quality.meshDetailError <= 0 || !m_localShadow.IsValid()) return;
    const size_t key = slot * kLevelParts + std::min(part, kLevelParts - 1);
    if (key >= m_notedLevels.size()) m_notedLevels.resize(key + kLevelParts, 0);
    const uint8_t drawn = level ? static_cast<uint8_t>(level - mesh.lods.data() + 1) : 0;
    if (std::exchange(m_notedLevels[key], drawn) != drawn) m_levelChanges.push_back(slot);
}

void EngineFrameRenderer::collectShadowCasters(const RenderScene& scene, const FrameRenderConfig& config)
{
    FrameDrawLists& lists = m_drawLists;
    lists.shadowCasters.clear();
    struct ShadowRange {
        uint32_t indexOffset = 0;
        uint32_t indexCount = 0;
        ResolvedMaterial material;
    };
    std::vector<ShadowRange> ranges;

    for (const RenderObject* object : scene.Objects()) {
        if (!IsEditorEntityVisible(object->entityId, config)) continue;
        if (!object->ShadowEligible()) continue;
        if (config.isPlaying && object->Has(kRenderHideInGame)) continue;
        ++lists.shadowCasterRecords;
        bool kept = false;
        for (size_t v = 0; v < lists.shadowQueries.size() && !kept; ++v) {
            kept = lists.shadowViewSets[v].IsVisible(object->id.index);
        }
        if (!kept) continue;
        ++lists.shadowCollectedRecords;
        const std::vector<ResolvedMaterial>* materials = &m_materialCache.Record(scene, *object, m_materialSource);
        auto slotMaterial = [&](int slot) {
            slot = std::max(slot, 0);
            if (static_cast<size_t>(slot) >= materials->size()) {
                materials = &m_materialCache.Record(scene, *object, m_materialSource, static_cast<size_t>(slot) + 1);
            }
            return (*materials)[slot];
        };
        const ResolvedMaterial surface = slotMaterial(0);

        for (size_t part = 0; part < object->meshParts.size(); ++part) {
            const size_t handle = object->meshParts[part];
            if (handle >= m_meshes.Entries().size()) continue;
            const MeshGPU& mesh = m_meshes.Entries()[handle];
            if (mesh.indexCount == 0 || mesh.vertexBuffer.buffer == VK_NULL_HANDLE) continue;
            // The level the main view draws, so a surface is never shadowed by another version of itself.
            const MeshLodLevel* level = drawnLevel(*object, part, mesh, false);
            noteLevel(object->id.index, part, mesh, level);
            const uint32_t firstIndex = level ? level->indexOffset : 0;
            const uint32_t indexCount = level ? level->indexCount : mesh.indexCount;
            VkDescriptorSet boneSet = resolveSkinnedBoneSet(*object, mesh);
            const bool skinned = mesh.skinned && boneSet != VK_NULL_HANDLE &&
                                 m_skinned.shadowPipeline != VK_NULL_HANDLE;

            ranges.clear();
            if (skinned || mesh.submeshes.empty()) {
                ranges.push_back({firstIndex, indexCount, surface});
            } else {
                bool allOpaque = true;
                for (const auto& submesh : level ? level->submeshes : mesh.submeshes) {
                    if (submesh.indexCount == 0) continue;
                    const ResolvedMaterial material = slotMaterial(submesh.materialSlot);
                    ranges.push_back({submesh.indexOffset, submesh.indexCount, material});
                    allOpaque &= entryBlendMode(material.entry) == StandardBlendMode(MaterialCoverage::Opaque);
                }
                if (allOpaque) {
                    ranges.assign(1, {firstIndex, indexCount, ResolvedMaterial{}});
                }
            }

            for (const ShadowRange& range : ranges) {
                const uint32_t mode = entryBlendMode(range.material.entry);
                if (IsStandardTranslucent(mode)) continue;
                const bool masked = !skinned && mode == StandardBlendMode(MaterialCoverage::Masked) &&
                                    m_maskedShadowPipeline != VK_NULL_HANDLE;
                Hephaestus::DrawItem item;
                item.key.pipeline = HandleKey(masked    ? m_maskedShadowPipeline
                                              : skinned ? m_skinned.shadowPipeline
                                                        : m_directionalShadow.pipeline);
                // Masked casters sample their material's albedo alpha: one batch per material.
                item.key.material = masked ? range.material.entry : 0;
                item.key.vertexBuffer = HandleKey(mesh.vertexBuffer.buffer);
                item.key.indexBuffer = HandleKey(mesh.indexBuffer.buffer);
                item.key.indexOffset = range.indexOffset;
                item.key.indexCount = range.indexCount;
                item.key.resourceSet = skinned ? HandleKey(boneSet) : 0;
                item.row = object->id.index;
                lists.shadowCasters.push_back(item);
            }
        }
    }
}

void EngineFrameRenderer::drawShadowBatches(VkCommandBuffer cmd, uint32_t imageIndex, const Mat4& viewProj,
                                            BatchRange range)
{
    VkPipeline boundPipeline = VK_NULL_HANDLE;
    VkPipelineLayout boundLayout = VK_NULL_HANDLE;
    VkPipelineLayout pushedLayout = VK_NULL_HANDLE;
    uint64_t boundBones = 0;
    VkBuffer currentVertexBuffer = VK_NULL_HANDLE;
    VkBuffer currentIndexBuffer = VK_NULL_HANDLE;
    for (uint32_t i = range.first; i < range.first + range.count; ++i) {
        const Hephaestus::DrawBatch& batch = m_drawLists.batches[i];
        const VkPipeline pipeline = KeyHandle<VkPipeline>(batch.key.pipeline);
        const bool outlined = pipeline == m_outlineRenderer.maskPipeline; // the outline mask's build of the masked shaders
        const bool masked = pipeline == m_maskedShadowPipeline || outlined;
        const bool skinned = batch.key.resourceSet != 0;
        const VkPipelineLayout layout = outlined  ? m_outlineRenderer.maskLayout
                                        : masked  ? m_maskedShadowLayout
                                        : skinned ? m_skinned.shadowLayout
                                                  : m_directionalShadow.pipelineLayout;
        if (pipeline != boundPipeline) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            Hephaestus::CountPipelineBind();
            boundPipeline = pipeline;
        }
        if (layout != boundLayout || (skinned && batch.key.resourceSet != boundBones)) {
            const uint32_t dynamicOffset = 0;
            const VkDescriptorSet sets[] = {m_descriptorSets[imageIndex], KeyHandle<VkDescriptorSet>(batch.key.resourceSet)};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, skinned ? 2 : 1, sets, 1,
                                    &dynamicOffset);
            Hephaestus::CountDescriptorBind();
            boundLayout = layout;
            boundBones = batch.key.resourceSet;
        }
        if (masked) {
            MaterialUBO material;
            std::memcpy(&material, m_materialRegistry.Data(batch.key.material), sizeof(material));
            MaskedShadowPushConstants pc{};
            pc.lightViewProj = viewProj;
            pc.albedoTextureIndex = material.albedoTextureIndex; // the default slot unless an albedo texture loaded
            pc.opacity = material.opacity;
            pc.clipThreshold =
                material.blendMode == StandardBlendMode(MaterialCoverage::Masked) ? material.opacityMask : 0.0f;
            pc.worldTextureScale = material.useWorldAlignedTexture ? material.worldTextureScale : 0.0f;
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc),
                               &pc);
            pushedLayout = layout;
        } else if (layout != pushedLayout) {
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(Mat4), viewProj.m);
            pushedLayout = layout;
        }
        const VkBuffer vertexBuffer = KeyHandle<VkBuffer>(batch.key.vertexBuffer);
        const VkBuffer indexBuffer = KeyHandle<VkBuffer>(batch.key.indexBuffer);
        if (vertexBuffer != currentVertexBuffer) {
            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &offset);
            currentVertexBuffer = vertexBuffer;
        }
        if (indexBuffer != currentIndexBuffer) {
            vkCmdBindIndexBuffer(cmd, indexBuffer, 0, VK_INDEX_TYPE_UINT32);
            currentIndexBuffer = indexBuffer;
        }
        Hephaestus::CountIndexedDraw(batch.key.indexCount, batch.instanceCount);
        vkCmdDrawIndexed(cmd, batch.key.indexCount, batch.instanceCount, batch.key.indexOffset, 0,
                         batch.firstInstance);
    }
}

bool EngineFrameRenderer::createShadowTarget(ShadowMap& map, uint32_t width, uint32_t height)
{
    map.resolution = width;
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_D32_SFLOAT;
    image.extent = {width, height, 1};
    image.mipLevels = 1;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    if (vmaCreateImage(m_device->allocator, &image, &alloc, &map.image, &map.allocation, nullptr) != VK_SUCCESS) {
        destroyShadowTarget(map);
        return false;
    }
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = map.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_D32_SFLOAT;
    view.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fb.renderPass = m_directionalShadow.renderPass;
    fb.attachmentCount = 1;
    fb.pAttachments = &map.imageView;
    fb.width = width;
    fb.height = height;
    fb.layers = 1;
    if (vkCreateImageView(m_device->device, &view, nullptr, &map.imageView) != VK_SUCCESS ||
        vkCreateFramebuffer(m_device->device, &fb, nullptr, &map.framebuffer) != VK_SUCCESS) {
        destroyShadowTarget(map);
        return false;
    }
    // Frames that draw no shadows into it (no light, shadows off, ray-traced sun) still bind the map.
    transitionShadowMapForSampling(map.image);
    return true;
}

void EngineFrameRenderer::destroyShadowTarget(ShadowMap& map)
{
    if (map.framebuffer) vkDestroyFramebuffer(m_device->device, map.framebuffer, nullptr);
    if (map.imageView) vkDestroyImageView(m_device->device, map.imageView, nullptr);
    if (map.image) vmaDestroyImage(m_device->allocator, map.image, map.allocation);
    map.framebuffer = VK_NULL_HANDLE;
    map.imageView = VK_NULL_HANDLE;
    map.image = VK_NULL_HANDLE;
    map.allocation = VK_NULL_HANDLE;
}

void EngineFrameRenderer::destroyShadowResources()
{
    destroyShadowTarget(m_localShadow);
    destroyShadowTarget(m_directionalShadow);
    DestroyPipeline(m_device->device, m_directionalShadow.pipeline);
    DestroyPipelineLayout(m_device->device, m_directionalShadow.pipelineLayout);
    if (m_directionalShadow.renderPass) vkDestroyRenderPass(m_device->device, m_directionalShadow.renderPass, nullptr);
    if (m_localShadowLoadPass) vkDestroyRenderPass(m_device->device, m_localShadowLoadPass, nullptr);
    m_localShadowLoadPass = VK_NULL_HANDLE;
    m_shadowTiles.Clear();
    if (m_directionalShadow.sampler) vkDestroySampler(m_device->device, m_directionalShadow.sampler, nullptr);
    m_directionalShadow = ShadowMap{};
}

void EngineFrameRenderer::transitionShadowMapForSampling(VkImage image)
{
    VkCommandBufferAllocateInfo cmdAlloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cmdAlloc.commandPool = m_device->commandPool;
    cmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmdAlloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(m_device->device, &cmdAlloc, &cmd);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
                         0, nullptr, 1, &barrier);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    vkQueueSubmit(m_device->graphicsQueue, 1, &submit, VK_NULL_HANDLE);
    vkQueueWaitIdle(m_device->graphicsQueue);
    vkFreeCommandBuffers(m_device->device, m_device->commandPool, 1, &cmd);
}

void EngineFrameRenderer::recordLocalShadowPass(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene,
                                                const FrameRenderConfig& config)
{
    if (!scene) return;
    const uint32_t tile = m_localShadow.resolution;
    // Tiles whose shadows did not change keep what an earlier frame drew into them.
    const bool keeps = m_shadowTilesKept;
    VkClearValue clear{};
    clear.depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = keeps ? m_localShadowLoadPass : m_directionalShadow.renderPass;
    begin.framebuffer = m_localShadow.framebuffer;
    begin.renderArea.extent = {tile * kLocalShadowColumns, tile * kLocalShadowRows};
    begin.clearValueCount = keeps ? 0 : 1;
    begin.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    for (size_t draw = 0; draw < m_localShadowDraws.size(); ++draw) {
        const LocalShadowJob& job = m_localShadowJobs[m_localShadowDraws[draw]];
        const uint32_t x = (job.tile % kLocalShadowColumns) * tile;
        const uint32_t y = (job.tile / kLocalShadowColumns) * tile;
        const VkViewport viewport{static_cast<float>(x), static_cast<float>(y), static_cast<float>(tile),
                                  static_cast<float>(tile), 0.0f, 1.0f};
        const VkRect2D scissor{{static_cast<int32_t>(x), static_cast<int32_t>(y)}, {tile, tile}};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        if (keeps) {
            const VkClearAttachment depth{VK_IMAGE_ASPECT_DEPTH_BIT, 0, clear};
            const VkClearRect rect{scissor, 0, 1};
            vkCmdClearAttachments(cmd, 1, &depth, 1, &rect);
        }
        if (draw < m_drawLists.localShadows.size()) {
            drawShadowBatches(cmd, imageIndex, job.viewProj, m_drawLists.localShadows[draw]);
        }
    }
    vkCmdEndRenderPass(cmd);
}

// ============================================================================
// Material system helpers
// ============================================================================

Hephaestus::MaterialRef EngineFrameRenderer::resolveMaterialFromPath(const std::string& materialPath)
{
    if (materialPath.empty()) return {};
    const auto now = std::chrono::steady_clock::now();
    auto known = m_materialPathChecks.find(materialPath);
    if (known != m_materialPathChecks.end() &&
        (!m_assetChangeChecks || now - known->second.checkedAt < kMaterialRecheckInterval)) {
        return known->second.material;
    }
    const Hephaestus::MaterialRef material = loadMaterialFromPath(materialPath);
    if (known != m_materialPathChecks.end() && known->second.material.id != material.id) m_materialCache.Invalidate();
    m_materialPathChecks[materialPath] = {material, now};
    return material;
}

Hephaestus::MaterialRef EngineFrameRenderer::loadMaterialFromPath(const std::string& materialPath)
{
    using Load = Hephaestus::MaterialAssetLibrary::LoadResult;
    Load result = Load::Missing;
    const Hephaestus::MaterialAssetLibrary::Asset* asset = m_materialAssets.Load(materialPath, &result);
    if (!asset) return {};
    // Reloaded in place (values, graph or compiled program changed): only the records drawing it rebuild.
    if (result == Load::Reloaded) m_materialCache.InvalidateMaterial(asset->id);
    if (result != Load::Unchanged) loadMaterialShaderProgram(*asset);
    // An author-chosen diagnostic fallback is drawn instead of the material (reported when the asset loaded, or when
    // its compiled program turned out unreadable).
    const bool diagnostic = asset->compatibility.drawDiagnostic || m_unreadableProgramDiagnostics.count(asset->id);
    const Hephaestus::UniversalMaterial* universal = diagnostic ? &Hephaestus::DiagnosticMaterial() : &asset->universal;
    return {asset->id, &asset->values, universal};
}

void EngineFrameRenderer::loadMaterialShaderProgram(const Hephaestus::MaterialAssetLibrary::Asset& asset)
{
    std::optional<CompiledMaterialShader> compiled;
    m_unreadableProgramDiagnostics.erase(asset.id);
    if (asset.shaderTime != std::filesystem::file_time_type{} && !asset.compatibility.drawDiagnostic) {
        std::string shaderError;
        // A cooked package stores each program once under its content root (A4.8); editor projects hold whole files.
        const std::filesystem::path programs =
            std::filesystem::path(m_projectRoot.empty() ? std::string(".") : m_projectRoot) /
            kCookedMaterialProgramDirectory;
        if (!ReadCompiledMaterialShader(CompiledMaterialShaderPath(asset.path), compiled.emplace(), shaderError,
                                        programs)) {
            // Compatibility counted the program as present (its bindings exist), so apply the author's fallback here.
            const bool diagnostic = asset.universal.fallback == Hephaestus::MaterialFallback::Diagnostic;
            if (diagnostic) m_unreadableProgramDiagnostics.insert(asset.id);
            std::cerr << "[EngineFrameRenderer] " << shaderError << "; drawing " << asset.path.generic_string()
                      << (diagnostic ? " with the diagnostic material (its fallback)\n"
                                     : " with the standard surface shader\n");
            compiled.reset();
        } else if (StandardProgramOutdated(asset.universal, *compiled)) {
            std::cerr << "[EngineFrameRenderer] The compiled graph of " << asset.path.generic_string()
                      << " predates lightmaps, layers and multiply blending, which the material uses; drawn with the "
                         "standard surface shader until the material is saved again\n";
            compiled.reset();
        }
    }
    auto existing = m_materialShaderPrograms.find(asset.id);
    if (!compiled) {
        if (existing != m_materialShaderPrograms.end()) {
            unbindMaterialProgram(*existing->second);
            m_materialShaderPrograms.erase(existing);
        }
        return;
    }
    if (existing == m_materialShaderPrograms.end()) {
        existing = m_materialShaderPrograms.emplace(asset.id, std::make_unique<MaterialShaderProgram>()).first;
    }
    bindMaterialProgram(*existing->second, std::move(*compiled), &asset.universal);
}

uint32_t EngineFrameRenderer::acquireParameterBlock(const MaterialShaderProgram& binding)
{
    std::vector<Hephaestus::RenderParameterBlocks::Value> values;
    StandardGraphParameterValues(binding.universal, binding.compiled, values);
    return m_parameterBlocks.Acquire(values.data(), static_cast<uint32_t>(values.size()));
}

void EngineFrameRenderer::bindMaterialProgram(MaterialShaderProgram& binding, CompiledMaterialShader&& compiled,
                                              const Hephaestus::UniversalMaterial* universal)
{
    // The program: shared with every binding of the same graph code, engine shaders and interface (equal SPIR-V).
    const uint64_t key = MaterialProgramKey(compiled);
    GraphProgram* program = nullptr;
    for (auto [it, end] = m_graphPrograms.equal_range(key); it != end; ++it) {
        if (it->second->spirv == compiled.spirv && it->second->spirvRayTraced == compiled.spirvRayTraced) {
            program = it->second.get();
            break;
        }
    }
    if (program) {
        ++m_programStats.reuses;
    } else {
        auto created = std::make_unique<GraphProgram>();
        created->key = key;
        created->spirv = std::move(compiled.spirv);
        created->spirvRayTraced = std::move(compiled.spirvRayTraced);
        program = m_graphPrograms.emplace(key, std::move(created))->second.get();
        ++m_programStats.loads;
    }
    ++program->users;
    compiled.spirv = {};
    compiled.spirvRayTraced = {};

    // Its runtime parameter values, one vec4 each, in a block shared with every material holding equal values. Taken
    // before the old ones go, so a program or block the binding keeps is never retired and remade.
    const uint32_t oldBase = binding.parameterBase;
    GraphProgram* oldProgram = binding.program;
    binding.compiled = std::move(compiled);
    binding.universal = universal;
    binding.parameterBase = acquireParameterBlock(binding);
    binding.program = program;
    if (oldProgram && oldProgram->needed && !program->needed) {
        // Rebound (hot reload, edit): the records drawing the old program draw this one; prepared before they do.
        program->needed = true;
        m_pipelinesPending = true;
    }
    m_parameterBlocks.Release(oldBase);
    MaterialShaderProgram old;
    old.program = oldProgram;
    unbindMaterialProgram(old);
    ++binding.version;
}

void EngineFrameRenderer::unbindMaterialProgram(MaterialShaderProgram& binding)
{
    m_parameterBlocks.Release(binding.parameterBase);
    binding.parameterBase = 0;
    GraphProgram* program = std::exchange(binding.program, nullptr);
    ++binding.version;
    if (!program || --program->users > 0) return;
    retirePipelines(program->pipelines);
    for (auto [it, end] = m_graphPrograms.equal_range(program->key); it != end; ++it) {
        if (it->second.get() == program) {
            m_graphPrograms.erase(it);
            break;
        }
    }
}

void EngineFrameRenderer::retirePipelines(SurfacePipelines& pipelines)
{
    if (pipelines.opaque == VK_NULL_HANDLE && pipelines.opaqueBackface == VK_NULL_HANDLE &&
        pipelines.alphaBlend == VK_NULL_HANDLE && pipelines.additive == VK_NULL_HANDLE) {
        return;
    }
    m_retiredPipelines[m_nextRetiredPipelines++] = {pipelines, m_frameSerial};
    pipelines = {};
    ++m_programStats.pipelinesRetired;
}

void EngineFrameRenderer::destroyRetiredPipelines(bool all)
{
    const auto destroy = [this](RetiredPipelines& retired) {
        if (m_pipeline) m_pipeline->DestroySurfacePipelines(retired.pipelines);
    };
    if (!all) {
        RetireIdleEntries(m_retiredPipelines, m_frameSerial, MAX_FRAMES_IN_FLIGHT, destroy);
        return;
    }
    for (auto& [key, retired] : m_retiredPipelines) destroy(retired);
    m_retiredPipelines.clear();
}

double EngineFrameRenderer::buildProgramPipelines(GraphProgram& program, bool rayTraced)
{
    const auto start = std::chrono::steady_clock::now();
    program.pipelinesFailed =
        !m_pipeline->CreateSurfacePipelines(rayTraced ? program.spirvRayTraced : program.spirv, program.pipelines);
    program.buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    return program.buildMs;
}

std::string EngineFrameRenderer::programMaterialName(const GraphProgram* program) const
{
    for (const auto& [id, binding] : m_materialShaderPrograms) {
        if (binding->program != program) continue;
        const auto* asset = m_materialAssets.Find(id);
        return asset ? asset->path.generic_string() : "material " + std::to_string(id.index);
    }
    for (const auto& [entity, binding] : m_materialShaderOverrides) {
        if (binding->program == program) return "shader override of entity " + std::to_string(entity);
    }
    return "an unbound program";
}

double EngineFrameRenderer::PrepareScene(const RenderScene& scene, bool playing)
{
    if (m_initialized) {
        noteExtendedLighting(scene, true, false);
        if (m_swapchainDirty && !recreateSwapchainResources()) return 0.0; // the next frame tries again
        updateRenderTargets(&scene, true); // releases what only the previous scene used
    }
    const double ms = preparePipelines(&scene, true, playing);
    RequestSceneResources(scene);
    return ms;
}

double EngineFrameRenderer::preparePipelines(const RenderScene* scene, bool sceneLoad, bool playing)
{
    if (!m_pipeline || m_pipelinePrepareThreads == 0) return 0.0;
    const auto start = std::chrono::steady_clock::now();
    using Scope = Hephaestus::RenderPreparationTracker::Scope;
    Scope scope = Scope::None;
    if (scene) {
        // Resolve what new and changed records name, exactly as drawing will: material assets load and their compiled
        // programs bind. Records that would draw with graph pipelines (visible, a rigid mesh part: skinned parts and
        // particles use the standard surface) mark their programs needed. Neighbours with the same flags, mesh and
        // material paths resolve the same way. A record hidden now is prepared when it shows (a flags change).
        m_preparationRecords.clear();
        scope = m_preparationTracker.Collect(*scene, m_preparationRecords);
        if (scope == Scope::Scene) {
            // A new scene: forget the previous scene's file checks (they would keep being rechecked); the resolves
            // below check this scene's files again.
            m_materialPathChecks.clear();
            m_meshDefaultMaterials.clear();
            m_failedTextures.clear();
            if (!m_asyncResources) loadSceneTextures(*scene);
        }
        const RenderObject* previous = nullptr;
        for (const RenderObject* object : m_preparationRecords) {
            // Render targets draw without graph programs.
            if (!object->Has(kRenderVisible) || !object->Has(kRenderHasMesh) || object->Has(kRenderToTarget) ||
                (playing && object->Has(kRenderHideInGame))) {
                continue;
            }
            const bool rigid = std::any_of(object->meshParts.begin(), object->meshParts.end(), [this](size_t handle) {
                return handle < m_meshes.Entries().size() && !m_meshes.Entries()[handle].skinned;
            });
            if (!rigid) continue;
            if (previous && previous->flags == object->flags && previous->meshAsset == object->meshAsset &&
                previous->materialPaths == object->materialPaths && previous->meshParts == object->meshParts &&
                previous->submeshCount == object->submeshCount) {
                continue;
            }
            const size_t slots = m_materialSource.SlotCount(*object);
            for (size_t slot = 0; slot < slots; ++slot) {
                const Hephaestus::MaterialRef material = resolveMaterialForSlot(*scene, *object, static_cast<int>(slot));
                MaterialShaderProgram* binding = material.values ? materialShaderProgram(material.id) : nullptr;
                if (binding && binding->program && !binding->program->needed) {
                    binding->program->needed = true;
                    m_pipelinesPending = true;
                }
            }
            previous = object;
        }
        m_programStats.framePrepareRecords += static_cast<uint32_t>(m_preparationRecords.size());
    }
    const auto resolved = std::chrono::steady_clock::now();
    std::vector<GraphProgram*> pending;
    if (m_pipelinesPending) {
        for (auto& [key, program] : m_graphPrograms) {
            if (program->needed && program->pipelines.opaque == VK_NULL_HANDLE && !program->pipelinesFailed) {
                pending.push_back(program.get());
            }
        }
    }
    const PipelinePrepareReason reason = m_pipelinesRecreated ? PipelinePrepareReason::Recreated
                                         : sceneLoad || scope == Scope::Scene ? PipelinePrepareReason::SceneLoad
                                                                              : PipelinePrepareReason::Incremental;
    m_pipelinesPending = m_pipelinesRecreated = false;

    unsigned threads = 0;
    Hephaestus::RenderCosts& costs = Hephaestus::Costs();
    const uint64_t hitsBefore = costs.pipelineCacheHits.load(), missesBefore = costs.pipelineCacheMisses.load();
    if (!pending.empty()) {
        // Programs build independently (each writes only its own pipelines), so they are spread over a few threads;
        // this thread works too and waits for the rest. The persistent pipeline cache is internally synchronized.
        const unsigned automatic = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u);
        threads = static_cast<unsigned>(std::min<size_t>(
            pending.size(), m_pipelinePrepareThreads > 0 ? static_cast<unsigned>(m_pipelinePrepareThreads) : automatic));
        const bool rayTraced = m_probeGI.HardwareRayTracingAvailable();
        std::atomic<size_t> next{0};
        auto work = [&] {
            for (size_t i; (i = next.fetch_add(1)) < pending.size();) {
                buildProgramPipelines(*pending[i], rayTraced && !pending[i]->spirvRayTraced.empty());
            }
        };
        std::vector<std::thread> workers;
        for (unsigned t = 1; t < threads; ++t) {
            try {
                workers.emplace_back(work);
            } catch (const std::system_error&) {
                break; // fewer threads; this one still builds everything left
            }
        }
        work();
        for (std::thread& worker : workers) worker.join();
        threads = static_cast<unsigned>(workers.size()) + 1;
    }

    double longest = 0.0, building = 0.0;
    std::vector<std::string> failed;
    for (GraphProgram* program : pending) {
        building += program->buildMs;
        longest = std::max(longest, program->buildMs);
        if (program->pipelinesFailed) failed.push_back(programMaterialName(program));
    }
    const auto end = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(end - start).count();
    m_programStats.prepareMs += ms;
    m_programStats.framePrepareMs += static_cast<float>(ms);
    if (pending.empty()) return ms;

    const size_t built = pending.size() - failed.size();
    ++m_programStats.preparePasses;
    m_programStats.pipelinesCreated += built;
    m_programStats.pipelinesPrepared += built;
    if (reason == PipelinePrepareReason::Incremental) m_programStats.pipelinesLate += built;
    m_programStats.pipelineMs += building;
    m_programStats.framePipelineMs += static_cast<float>(building);
    if (longest > m_programStats.longestSetMs) {
        m_programStats.longestSetMs = longest;
        m_programStats.longestSetFrame = m_frameSerial;
    }
    static constexpr const char* kReasons[] = {"scene load", "new requirements", "swapchain recreation"};
    std::cout << "[EngineFrameRenderer] Prepared " << built << " material pipeline set" << (built == 1 ? "" : "s")
              << " (" << kReasons[static_cast<int>(reason)] << ") in " << ms << " ms on " << threads << " thread"
              << (threads == 1 ? "" : "s") << " (materials "
              << std::chrono::duration<double, std::milli>(resolved - start).count() << " ms, pipelines "
              << std::chrono::duration<double, std::milli>(end - resolved).count() << " ms), longest set " << longest
              << " ms (" << (sceneLoad ? "before frame " : "frame ") << m_frameSerial + (sceneLoad ? 1 : 0) << ")";
    // Other threads create no pipelines meanwhile, so the difference is this preparation's (none without a cache).
    const uint64_t hits = costs.pipelineCacheHits.load() - hitsBefore;
    const uint64_t misses = costs.pipelineCacheMisses.load() - missesBefore;
    if (hits + misses > 0) std::cout << ", application cache " << hits << " hit / " << misses << " miss";
    if (reason == PipelinePrepareReason::Incremental) {
        // Requirements that appeared after the scene was prepared: name them, since they cost this gameplay frame.
        std::cout << ":";
        for (size_t i = 0; i < pending.size() && i < 4; ++i) std::cout << " " << programMaterialName(pending[i]);
        if (pending.size() > 4) std::cout << " and " << pending.size() - 4 << " more";
    }
    std::cout << "\n";
    for (const std::string& material : failed) {
        std::cerr << "[EngineFrameRenderer] The compiled graph of " << material
                  << " failed to build its pipelines; drawing it with the standard surface shader\n";
    }
    return ms;
}

const SurfacePipelines* EngineFrameRenderer::materialShaderPipelines(Hephaestus::MaterialId material, const char* pass)
{
    if (!m_pipeline) return nullptr;
    MaterialShaderProgram* found = materialShaderProgram(material);
    if (!found || !found->program) return nullptr;
    GraphProgram& program = *found->program;
    if (program.pipelines.opaque == VK_NULL_HANDLE && !program.pipelinesFailed) {
        // Preparation runs before recording, so this is a requirement it did not see (or preparation is off). Needed
        // from now on: rebuilt by preparation after a swapchain recreation.
        program.needed = true;
        const double ms = buildProgramPipelines(
            program, m_probeGI.HardwareRayTracingAvailable() && !program.spirvRayTraced.empty());
        const std::string name = programMaterialName(&program);
        if (program.pipelinesFailed) {
            std::cerr << "[EngineFrameRenderer] The compiled graph of " << name
                      << " failed to build its pipelines; drawing it with the standard surface shader\n";
        } else {
            ++m_programStats.pipelinesCreated;
            ++m_programStats.pipelinesDrawTime;
        }
        std::cout << "[EngineFrameRenderer] Built material pipelines at draw time for " << name << " (program "
                  << std::hex << program.key << std::dec << ", " << pass << " pass) in " << ms << " ms (frame "
                  << m_frameSerial << "): not prepared before recording\n";
        m_programStats.pipelineMs += ms;
        m_programStats.framePipelineMs += static_cast<float>(ms);
        if (ms > m_programStats.longestSetMs) {
            m_programStats.longestSetMs = ms;
            m_programStats.longestSetFrame = m_frameSerial;
        }
    }
    return program.pipelinesFailed ? nullptr : &program.pipelines;
}

void EngineFrameRenderer::SetMaterialShaderOverride(entt::entity entity, const CompiledMaterialShader* shader)
{
    if (entity == entt::null) return;
    // The entity's record is rebuilt at the next frame, when its binding version differs from the one applied.
    const uint32_t entityId = static_cast<uint32_t>(entity);
    auto existing = m_materialShaderOverrides.find(entityId);
    if (!shader) {
        if (existing != m_materialShaderOverrides.end()) {
            unbindMaterialProgram(*existing->second);
            m_materialShaderOverrides.erase(existing);
        }
        return;
    }
    if (existing == m_materialShaderOverrides.end()) {
        existing = m_materialShaderOverrides.emplace(entityId, std::make_unique<MaterialShaderProgram>()).first;
    }
    CompiledMaterialShader copy = *shader;
    bindMaterialProgram(*existing->second, std::move(copy), nullptr);
    // An override is drawn by its entity (the Material Editor preview): prepared before the next frame records.
    if (GraphProgram* program = existing->second->program; program && !program->needed) {
        program->needed = true;
        m_pipelinesPending = true;
    }
}

EngineFrameRenderer::MaterialShaderProgram* EngineFrameRenderer::materialShaderProgram(Hephaestus::MaterialId material) const
{
    if (!material) return nullptr;
    if (const auto own = m_frameMaterialOverrides.find(material); own != m_frameMaterialOverrides.end()) {
        return own->second;
    }
    const auto it = m_materialShaderPrograms.find(material);
    return it != m_materialShaderPrograms.end() ? it->second.get() : nullptr;
}

void EngineFrameRenderer::destroyMaterialShaderPipelines()
{
    destroyRetiredPipelines(true); // callers have waited for the device
    if (!m_pipeline) return;
    for (auto& [key, program] : m_graphPrograms) {
        m_pipeline->DestroySurfacePipelines(program->pipelines);
        program->pipelinesFailed = false;
    }
    // The pipeline layout and render pass they used are recreated with the swapchain: rebuilt by the next preparation.
    m_pipelinesPending = m_pipelinesRecreated = !m_graphPrograms.empty();
}

void EngineFrameRenderer::markTexturesInUse()
{
    if (m_textureUseMarkedFrame == m_frameSerial) return;
    m_textureUseMarkedFrame = m_frameSerial;
    // Materials resolved in earlier frames do not look their textures up again: their entries say what they read.
    const auto mark = [this](uint32_t slot) {
        if (slot < m_materialTextureSlots.size()) m_materialTextureSlots[slot].lastUsedFrame = m_frameSerial;
    };
    for (uint32_t id = 0; id < m_materialRegistry.Capacity(); ++id) {
        if (!m_materialRegistry.IsLive(id)) continue;
        const auto& data = *reinterpret_cast<const MaterialUBO*>(m_materialRegistry.Data(id));
        for (const uint32_t slot : {data.albedoTextureIndex, data.normalTextureIndex, data.roughnessTextureIndex,
                                    data.metallicTextureIndex, data.aoTextureIndex, data.lightmapTextureIndex}) {
            mark(slot);
        }
        for (const uint32_t slot : data.graphTextureSlots) mark(slot);
        if (data.layerCount) ForEachStandardLayerTexture(m_parameterBlocks.Data() + data.layerBase, data.layerCount, mark);
    }
}

namespace {

std::string MaterialTextureKey(const std::string& path, Hephaestus::TextureUsage usage)
{
    std::string key = std::filesystem::path(path).lexically_normal().generic_string();
    return usage == Hephaestus::TextureUsage::Colour ? key : key + "|" + Hephaestus::TextureUsageName(usage);
}

/// Every texture a material's own values name, as CompileStandardMaterial asks for it: fn(path, usage).
template <typename Fn>
void ForEachMaterialTexture(const MaterialComponent& material, Fn&& fn)
{
    using enum Hephaestus::TextureUsage;
    const auto map = [&](bool use, const std::string& path, Hephaestus::TextureUsage usage) {
        if (use && !path.empty()) fn(path, usage);
    };
    map(material.useAlbedoTexture, material.albedoTexturePath, Colour);
    map(material.useNormalTexture, material.normalTexturePath, TangentNormal);
    map(material.useRoughnessTexture, material.roughnessTexturePath, Mask);
    map(material.useMetallicTexture, material.metallicTexturePath, Mask);
    map(material.useAoTexture, material.aoTexturePath, Mask);
    map(material.useLightmap, material.lightmapTexturePath, Colour);
    for (const MaterialLayer& layer : material.layers) {
        for (const std::string& frame : layer.frames) map(true, frame, Colour);
    }
}

} // namespace

std::filesystem::path EngineFrameRenderer::resolveTexturePath(const std::string& rawPath) const
{
    namespace fs = std::filesystem;
    const fs::path normalizedInput = fs::path(rawPath).lexically_normal();
    // Resolve path relative to project root
    std::vector<fs::path> candidates;
    candidates.push_back(normalizedInput);
    if (!m_projectRoot.empty()) {
        fs::path pr(m_projectRoot);
        candidates.push_back((pr / normalizedInput).lexically_normal());
        // Strip leading "assets/" if present and try under assets root
        std::string normalizedKey = normalizedInput.generic_string();
        bool startsWithAssets = (normalizedKey.rfind("assets/", 0) == 0 || normalizedKey.rfind("assets\\", 0) == 0);
        if (!startsWithAssets) {
            candidates.push_back((pr / "assets" / normalizedInput).lexically_normal());
        }
    }

    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (fs::exists(candidate, ec) && fs::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }
    return {};
}

template <typename Fn>
void EngineFrameRenderer::forEachTexture(const RenderScene& scene, const RenderObject& object, Fn&& fn)
{
    using Hephaestus::TextureUsage;
    if (!object.Has(kRenderHasMesh)) return;
    const size_t slots = m_materialSource.SlotCount(object);
    for (size_t slot = 0; slot < slots; ++slot) {
        const Hephaestus::MaterialRef material = resolveMaterialForSlot(scene, object, static_cast<int>(slot));
        if (!material.values) continue;
        ForEachMaterialTexture(*material.values, fn);
        if (const MaterialShaderProgram* program = materialShaderProgram(material.id)) {
            for (const auto& texture : program->compiled.textures) {
                if (!texture.path.empty()) fn(texture.path, texture.linear ? TextureUsage::Mask : TextureUsage::Colour);
            }
        }
    }
    for (const size_t handle : object.meshParts) {
        if (const MeshGPU* mesh = m_meshes.GetMesh(handle); mesh && !mesh->detailNormals.empty()) {
            fn(mesh->detailNormals, TextureUsage::ObjectNormal);
        }
    }
}

void EngineFrameRenderer::loadSceneTextures(const RenderScene& scene)
{
    // A scene's first textures, read on every core together and uploaded one by one: a few at a time, so their
    // pixels never pile up in memory.
    std::vector<LoadedTexture> pending;
    std::unordered_set<std::string> seen;
    const RenderObject* previous = nullptr;
    for (const RenderObject* object : m_preparationRecords) {
        if (previous && !previous->material && !object->material && previous->meshAsset == object->meshAsset &&
            previous->materialPaths == object->materialPaths && previous->submeshCount == object->submeshCount) {
            continue; // neighbours that resolve the same way
        }
        previous = object;
        forEachTexture(scene, *object, [&](const std::string& path, Hephaestus::TextureUsage usage) {
            std::string key = MaterialTextureKey(path, usage);
            if (m_materialTextureLookup.count(key) || !seen.insert(key).second) return;
            std::string file = resolveTexturePath(path).string();
            if (!file.empty()) pending.push_back({std::move(key), std::move(file), usage});
        });
    }
    if (pending.size() < 2) return;
    const size_t room = kMaxMaterialTextureSlots - m_materialTextureSlots.size();
    if (pending.size() > room) pending.resize(room);
    const size_t cores = std::max(1u, std::thread::hardware_concurrency());
    for (size_t first = 0; first < pending.size(); first += cores) {
        const size_t count = std::min(cores, pending.size() - first);
        std::atomic<size_t> next{0};
        const auto work = [&] {
            for (size_t i; (i = next.fetch_add(1)) < count;) {
                loadTexture(pending[first + i], m_maxMaterialTextureSize, preparedTextureCache());
            }
        };
        std::vector<std::thread> workers;
        for (size_t t = 1; t < count; ++t) {
            try {
                workers.emplace_back(work);
            } catch (const std::system_error&) {
                break; // fewer threads
            }
        }
        work();
        for (std::thread& worker : workers) worker.join();
        for (size_t i = first; i < first + count; ++i) {
            commitTexture(pending[i]);
            pending[i] = {};
        }
    }
}

bool EngineFrameRenderer::loadTexture(LoadedTexture& texture, uint32_t maxDimension, const DerivedDataCache* cache)
{
    using Hephaestus::TextureUsage;
    try {
        if (Hephaestus::LoadPackagedTexture(texture.file, texture.usage, texture.prepared) ||
            Hephaestus::LoadCachedPreparedTexture(texture.file, texture.usage, cache, texture.prepared)) {
            return true;
        }
        texture.prepared = {};
        if (VulkanTexture::DecodeFile(texture.file, maxDimension, texture.image)) return true;
        texture.image = {};
        // A package that left a texture asset's own image out has only its cooked copies: any of them will do.
        for (const TextureUsage other : {TextureUsage::Colour, TextureUsage::TangentNormal, TextureUsage::Mask,
                                         TextureUsage::ObjectNormal, TextureUsage::Hdr}) {
            if (other != texture.usage && Hephaestus::LoadPackagedTexture(texture.file, other, texture.prepared)) return true;
        }
    } catch (const std::exception& e) {
        std::cerr << "[EngineFrameRenderer] Exception loading texture " << texture.file << ": " << e.what() << "\n";
    }
    texture.prepared = {};
    texture.image = {};
    return false;
}

bool EngineFrameRenderer::uploadTexture(VulkanTexture& texture, const LoadedTexture& loaded)
{
    if (loaded.prepared.levels > 0) {
        return texture.LoadPrepared(m_device->allocator, m_device->device, m_device->physicalDevice, m_device->commandPool,
                                    m_device->graphicsQueue, loaded.prepared, m_maxMaterialTextureSize);
    }
    return loaded.image.width > 0 &&
           texture.LoadFromDecoded(m_device->allocator, m_device->device, m_device->physicalDevice, m_device->commandPool,
                                   m_device->graphicsQueue, loaded.image, true,
                                   loaded.usage == Hephaestus::TextureUsage::Colour);
}

bool EngineFrameRenderer::findTextureSlot(uint32_t& slot)
{
    slot = kNoMaterialTextureSlot;
    if (m_materialTextureSlots.size() < kMaxMaterialTextureSlots) return true;
    markTexturesInUse();
    std::vector<uint64_t> lastUsed;
    lastUsed.reserve(m_materialTextureSlots.size());
    for (const auto& used : m_materialTextureSlots) lastUsed.push_back(used.lastUsedFrame);
    slot = PickIdleMaterialTextureSlot(lastUsed, m_defaultMaterialTextureSlot, m_frameSerial, MAX_FRAMES_IN_FLIGHT);
    if (slot != kNoMaterialTextureSlot) return true;
    m_textureSlotsShort = true;
    static bool overflowLogged = false;
    if (!overflowLogged) {
        std::cerr << "[EngineFrameRenderer] Material texture cache full (" << kMaxMaterialTextureSlots
                  << ") with every texture in use. Using default.\n";
        overflowLogged = true;
    }
    return false;
}

uint32_t EngineFrameRenderer::ensureMaterialTextureSlot(const std::string& rawPath, Hephaestus::TextureUsage usage)
{
    if (rawPath.empty()) return m_defaultMaterialTextureSlot;
    const std::string key = MaterialTextureKey(rawPath, usage);
    if (const auto existing = m_materialTextureLookup.find(key); existing != m_materialTextureLookup.end()) {
        m_materialTextureSlots[existing->second].lastUsedFrame = m_frameSerial;
        return existing->second;
    }
    uint32_t reuse;
    if (m_textureLoads.count(key) || m_failedTextures.count(key) || !findTextureSlot(reuse)) {
        return m_defaultMaterialTextureSlot;
    }
    const std::string file = resolveTexturePath(rawPath).string();
    if (file.empty()) {
        static int texFailCount = 0;
        if (texFailCount < 10) {
            std::cerr << "[EngineFrameRenderer] Texture not found: " << rawPath << "\n";
            texFailCount++;
        }
        m_failedTextures.insert(key);
        return m_defaultMaterialTextureSlot;
    }
    if (m_asyncResources) {
        requestTexture(key, file, usage);
        return m_defaultMaterialTextureSlot;
    }
    LoadedTexture loaded{key, file, usage};
    loadTexture(loaded, m_maxMaterialTextureSize, preparedTextureCache());
    return commitTexture(loaded);
}

uint32_t EngineFrameRenderer::commitTexture(const LoadedTexture& loaded)
{
    uint32_t slotIndex;
    if (!findTextureSlot(slotIndex)) return m_defaultMaterialTextureSlot;
    MaterialTextureSlot newSlot;
    bool uploaded = false;
    try {
        uploaded = uploadTexture(newSlot.texture, loaded);
    } catch (const std::exception& e) {
        std::cerr << "[EngineFrameRenderer] Exception uploading texture " << loaded.file << ": " << e.what() << "\n";
    }
    if (!uploaded) {
        std::cerr << "[EngineFrameRenderer] Failed to load texture: " << loaded.file << "\n";
        m_failedTextures.insert(loaded.key);
        return m_defaultMaterialTextureSlot;
    }
    newSlot.prepared = loaded.prepared.levels > 0;
    newSlot.descriptor.sampler = newSlot.texture.sampler;
    newSlot.descriptor.imageView = newSlot.texture.imageView;
    newSlot.descriptor.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    newSlot.key = loaded.key;
    newSlot.resolvedPath = loaded.file;
    newSlot.usage = loaded.usage;
    newSlot.valid = true;
    newSlot.lastUsedFrame = m_frameSerial;
    if (!newSlot.prepared) requestPreparation(loaded);

    if (slotIndex != kNoMaterialTextureSlot) {
        // The idle texture's view stays alive until every descriptor set has been rewritten to the new one.
        MaterialTextureSlot& old = m_materialTextureSlots[slotIndex];
        m_materialTextureLookup.erase(old.key);
        m_retiredTextures.emplace(m_nextRetiredTexture++, RetiredTexture{old.texture, m_frameSerial});
        old = std::move(newSlot);
    } else {
        slotIndex = static_cast<uint32_t>(m_materialTextureSlots.size());
        m_materialTextureSlots.push_back(std::move(newSlot));
    }
    m_materialTextureLookup.emplace(loaded.key, slotIndex);

    // Defer descriptor writes and apply them when each swapchain image is acquired.
    // This avoids updating descriptor sets that may still be in flight on the GPU.
    for (auto& pending : m_pendingTextureSlotUpdates) {
        pending.push_back(slotIndex);
    }

    std::cout << "[EngineFrameRenderer] Loaded material texture [" << slotIndex << "]: " << loaded.file << "\n";
    return slotIndex;
}

void EngineFrameRenderer::requestTexture(const std::string& key, const std::string& file, Hephaestus::TextureUsage usage)
{
    auto texture = std::make_shared<LoadedTexture>(LoadedTexture{key, file, usage});
    m_textureLoads[key] = m_jobs.Submit(
        1,
        [texture, size = m_maxMaterialTextureSize, prepared = m_texturePreparer != nullptr,
         cache = m_derivedData](const std::atomic<bool>&) { loadTexture(*texture, size, prepared ? &cache : nullptr); },
        [this, texture] { m_loadedTextures.push_back(std::move(*texture)); });
}

void EngineFrameRenderer::requestPreparation(const LoadedTexture& texture)
{
    if (!m_texturePreparer || m_texturePreparations.count(texture.key)) return;
    auto out = std::make_shared<LoadedTexture>(LoadedTexture{texture.key, texture.file, texture.usage, true});
    // Lowest priority: compressing is slow, and the decoded texture shows meanwhile.
    m_texturePreparations[texture.key] = m_jobs.Submit(
        -1,
        [out, prepare = m_texturePreparer, cache = m_derivedData,
         writable = m_derivedDataWritable](const std::atomic<bool>&) mutable {
            std::string error;
            if (!prepare(out->file, out->usage, &cache, writable, out->prepared, error, nullptr)) {
                std::cerr << "[EngineFrameRenderer] Could not prepare texture " << out->file << ": " << error << "\n";
                out->prepared = {};
            }
        },
        [this, out] {
            if (out->prepared.levels > 0) m_loadedTextures.push_back(std::move(*out));
        });
}

void EngineFrameRenderer::replaceWithPrepared(const LoadedTexture& loaded)
{
    m_texturePreparations.erase(loaded.key);
    const auto lookup = m_materialTextureLookup.find(loaded.key);
    if (lookup == m_materialTextureLookup.end()) return; // no longer loaded: used next time it is
    MaterialTextureSlot& slot = m_materialTextureSlots[lookup->second];
    VulkanTexture prepared;
    try {
        if (!uploadTexture(prepared, loaded)) return;
    } catch (const std::exception& e) {
        std::cerr << "[EngineFrameRenderer] Exception uploading texture " << loaded.file << ": " << e.what() << "\n";
        return;
    }
    m_retiredTextures.emplace(m_nextRetiredTexture++, RetiredTexture{slot.texture, m_frameSerial});
    slot.texture = prepared;
    slot.prepared = true;
    slot.descriptor.sampler = slot.texture.sampler;
    slot.descriptor.imageView = slot.texture.imageView;
    for (auto& pending : m_pendingTextureSlotUpdates) pending.push_back(lookup->second);
}

void EngineFrameRenderer::cancelTextureLoads()
{
    for (auto& [key, job] : m_textureLoads) job->store(true);
    m_textureLoads.clear();
    std::erase_if(m_loadedTextures, [](const LoadedTexture& texture) { return !texture.replacement; });
    m_texturesArrived = true;
}

void EngineFrameRenderer::applyFinishedWork()
{
    retireUploadBatches(false);
    m_jobs.Poll();
    if (!m_meshes.HasPrepared() && m_loadedTextures.empty()) return;
    const auto start = std::chrono::steady_clock::now();
    const auto more = [&] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() < m_uploadBudgetMs;
    };
    const bool batched = beginUploadBatch();
    m_meshes.UploadPrepared(more);
    for (bool first = true; !m_loadedTextures.empty() && (first || more()); first = false) {
        const LoadedTexture loaded = std::move(m_loadedTextures.front());
        m_loadedTextures.pop_front();
        if (loaded.replacement) {
            replaceWithPrepared(loaded);
            continue;
        }
        m_textureLoads.erase(loaded.key);
        if (!m_materialTextureLookup.count(loaded.key)) commitTexture(loaded);
        m_texturesArrived = true;
    }
    // Submitted now, not with the frame: ray tracing builds its structures from these meshes with its own submissions.
    if (batched) submitUploadBatch();
}

bool EngineFrameRenderer::beginUploadBatch()
{
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = m_device->commandPool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(m_device->device, &alloc, &m_uploadBatch.cmd) != VK_SUCCESS) {
        m_uploadBatch.cmd = VK_NULL_HANDLE;
        return false; // each upload is submitted and waited for on its own
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(m_uploadBatch.cmd, &begin);
    SetTextureUploadBatch(&m_uploadBatch);
    return true;
}

void EngineFrameRenderer::submitUploadBatch()
{
    SetTextureUploadBatch(nullptr);
    // Everything later on this queue sees the copies.
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(m_uploadBatch.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0,
                         nullptr, 0, nullptr);
    vkEndCommandBuffer(m_uploadBatch.cmd);
    SubmittedUploads submitted;
    submitted.cmd = m_uploadBatch.cmd;
    submitted.staging = std::move(m_uploadBatch.staging);
    m_uploadBatch = {};
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCreateFence(m_device->device, &fenceInfo, nullptr, &submitted.fence);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &submitted.cmd;
    if (vkQueueSubmit(m_device->graphicsQueue, 1, &submit, submitted.fence) != VK_SUCCESS) {
        std::cerr << "[EngineFrameRenderer] Could not submit resource uploads\n";
        for (VulkanBuffer& staging : submitted.staging) staging.Destroy(m_device->allocator);
        vkFreeCommandBuffers(m_device->device, m_device->commandPool, 1, &submitted.cmd);
        vkDestroyFence(m_device->device, submitted.fence, nullptr);
        return;
    }
    m_submittedUploads.push_back(std::move(submitted));
}

void EngineFrameRenderer::retireUploadBatches(bool wait)
{
    for (auto it = m_submittedUploads.begin(); it != m_submittedUploads.end();) {
        if (wait) vkWaitForFences(m_device->device, 1, &it->fence, VK_TRUE, UINT64_MAX);
        if (!wait && vkGetFenceStatus(m_device->device, it->fence) != VK_SUCCESS) {
            ++it;
            continue;
        }
        for (VulkanBuffer& staging : it->staging) staging.Destroy(m_device->allocator);
        vkFreeCommandBuffers(m_device->device, m_device->commandPool, 1, &it->cmd);
        vkDestroyFence(m_device->device, it->fence, nullptr);
        it = m_submittedUploads.erase(it);
    }
}

size_t EngineFrameRenderer::RequestSceneResources(const RenderScene& scene, size_t from, double budgetMs)
{
    if (!m_initialized || !m_asyncResources) return SIZE_MAX;
    const auto start = std::chrono::steady_clock::now();
    const auto& objects = scene.Objects();
    for (size_t i = from; i < objects.size(); ++i) {
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() > budgetMs) return i;
        forEachTexture(scene, *objects[i], [this](const std::string& path, Hephaestus::TextureUsage usage) {
            ensureMaterialTextureSlot(path, usage);
        });
    }
    if (const EnvironmentComponent* sky = scene.Environment();
        sky && sky->type == EnvironmentComponent::BackgroundType::HDRI && !sky->hdriPath.empty()) {
        const std::string wanted = skyIdentity(sky->hdriPath);
        if (wanted != m_lastSkyboxPath && wanted != m_skyRequested) requestSky(sky->hdriPath);
    }
    return SIZE_MAX;
}

size_t EngineFrameRenderer::PendingResources() const
{
    return m_meshes.PendingPreparations() + m_textureLoads.size() + (m_skyJob || m_preparedSky ? 1 : 0);
}

void EngineFrameRenderer::PumpResources(const RenderScene* scene, const FrameRenderConfig& config)
{
    if (!m_initialized || m_deviceLost) return;
    applyFinishedWork();
    prepareEnvironment(scene, config, UINT32_MAX); // no image's descriptors
}

std::vector<MaterialTextureInfo> EngineFrameRenderer::MaterialTextures() const
{
    std::vector<MaterialTextureInfo> out;
    for (const MaterialTextureSlot& slot : m_materialTextureSlots) {
        if (!slot.valid || slot.resolvedPath.empty() || !slot.texture.allocation) continue;
        VmaAllocationInfo allocation{};
        vmaGetAllocationInfo(m_device->allocator, slot.texture.allocation, &allocation); // what the GPU holds
        out.push_back({slot.resolvedPath, slot.usage, slot.prepared, slot.texture.format, slot.texture.sourceWidth,
                       slot.texture.sourceHeight, slot.texture.width, slot.texture.height, slot.texture.mipLevels,
                       static_cast<size_t>(allocation.size)});
    }
    return out;
}

void EngineFrameRenderer::SetDerivedDataRoot(const std::filesystem::path& root, bool writable)
{
    m_derivedData.SetRoot(root);
    m_derivedDataWritable = writable;
    m_meshes.SetDerivedDataRoot(root, writable);
}

void EngineFrameRenderer::SetEnvironmentCacheRoot(const std::filesystem::path& root) { m_environmentCache.SetRoot(root); }

void EngineFrameRenderer::SetMaxMaterialTextureSize(uint32_t pixels)
{
    if (pixels == m_maxMaterialTextureSize) {
        return;
    }
    m_maxMaterialTextureSize = pixels;
    if (!m_device) {
        return;
    }
    cancelTextureLoads(); // they are being read at the old size
    bool waited = false;
    uint32_t reloaded = 0;
    for (uint32_t index = 0; index < m_materialTextureSlots.size(); ++index) {
        auto& slot = m_materialTextureSlots[index];
        if (!slot.valid || slot.resolvedPath.empty()) {
            continue;
        }
        uint32_t wantedWidth = 0;
        uint32_t wantedHeight = 0;
        CappedTextureExtent(slot.texture.sourceWidth, slot.texture.sourceHeight, pixels, wantedWidth, wantedHeight);
        if (wantedWidth == slot.texture.width && wantedHeight == slot.texture.height) {
            continue;
        }
        if (!waited) {
            vkDeviceWaitIdle(m_device->device);
            waited = true;
        }
        VulkanTexture resized;
        LoadedTexture data{slot.key, slot.resolvedPath, slot.usage};
        if (!loadTexture(data, pixels, preparedTextureCache()) || !uploadTexture(resized, data)) {
            std::cerr << "[EngineFrameRenderer] Failed to reload texture at a new size: " << slot.resolvedPath << "\n";
            continue;
        }
        slot.texture.Destroy(m_device->allocator, m_device->device);
        slot.texture = resized;
        slot.prepared = data.prepared.levels > 0;
        ++reloaded;
        slot.descriptor.sampler = slot.texture.sampler;
        slot.descriptor.imageView = slot.texture.imageView;
        for (auto& pending : m_pendingTextureSlotUpdates) {
            pending.push_back(index);
        }
    }
    std::cout << "[EngineFrameRenderer] Material texture size limit " << pixels << " (0 = full size); reloaded "
              << reloaded << " texture(s)\n";
}

void EngineFrameRenderer::updateEnvironmentReflectionDescriptor(uint32_t imageIndex)
{
    if (imageIndex >= m_descriptorSets.size() || !m_device) {
        return;
    }

    VkDescriptorImageInfo imageInfo{};
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    if (m_skybox.hasHDRI && m_skybox.reflectionTexture.imageView != VK_NULL_HANDLE) {
        imageInfo.imageView = m_skybox.reflectionTexture.imageView;
        imageInfo.sampler = m_skybox.reflectionTexture.sampler;
    } else {
        imageInfo.imageView = m_dummyTexture.imageView;
        imageInfo.sampler = m_dummyTexture.sampler;
    }

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = m_descriptorSets[imageIndex];
    write.dstBinding = 5;
    write.dstArrayElement = 0;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.descriptorCount = 1;
    write.pImageInfo = &imageInfo;

    vkUpdateDescriptorSets(m_device->device, 1, &write, 0, nullptr);
}

void EngineFrameRenderer::updateTextureSlotInDescriptors(uint32_t slotIndex, uint32_t imageIndex)
{
    if (slotIndex >= kMaxMaterialTextureSlots) return;
    if (slotIndex >= m_materialTextureSlots.size()) return;
    if (!m_materialTextureSlots[slotIndex].valid) return;
    if (imageIndex >= m_descriptorSets.size()) return;

    const auto& slot = m_materialTextureSlots[slotIndex];
    VkDescriptorImageInfo imageInfo = slot.descriptor;

    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = m_descriptorSets[imageIndex];
    write.dstBinding = 3; // Texture array binding
    write.dstArrayElement = slotIndex;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.descriptorCount = 1;
    write.pImageInfo = &imageInfo;

    vkUpdateDescriptorSets(m_device->device, 1, &write, 0, nullptr);
}

void EngineFrameRenderer::flushPendingTextureDescriptorUpdates(uint32_t imageIndex)
{
    if (imageIndex >= m_pendingTextureSlotUpdates.size()) return;

    auto& pending = m_pendingTextureSlotUpdates[imageIndex];
    if (pending.empty()) return;

    std::sort(pending.begin(), pending.end());
    pending.erase(std::unique(pending.begin(), pending.end()), pending.end());

    for (uint32_t slotIndex : pending) {
        updateTextureSlotInDescriptors(slotIndex, imageIndex);
    }
    pending.clear();
}

void EngineFrameRenderer::prepareEnvironment(const RenderScene* scene, const FrameRenderConfig& config,
                                             uint32_t imageIndex)
{
    const EnvironmentComponent* envComp =
        (config.renderSkybox && m_skybox.initialized && scene) ? scene->Environment() : nullptr;
    if (envComp && envComp->type == EnvironmentComponent::BackgroundType::HDRI &&
        !envComp->hdriPath.empty()) {
        const std::string wanted = skyIdentity(envComp->hdriPath); // a quality change derives the sky again
        if (wanted != m_lastSkyboxPath) {
            if (m_skyRequested != wanted || (!m_skyJob && !m_preparedSky)) requestSky(envComp->hdriPath);
            if (m_preparedSky) {
                showSky(*std::exchange(m_preparedSky, nullptr));
                m_lastSkyboxPath = wanted; // one that failed too: it is not tried again every frame
            }
        }
    }
    updateEnvironmentReflectionDescriptor(imageIndex);
}

std::string EngineFrameRenderer::resolveHdriPath(const std::string& hdriPath) const
{
    namespace fs = std::filesystem;
    std::vector<std::string> candidates;
    if (fs::path(hdriPath).is_absolute()) candidates.push_back(hdriPath);
    // Relative to the project root (set by the editor and the game), then to the working directory.
    if (!m_projectRoot.empty()) {
        fs::path pr(m_projectRoot);
        candidates.push_back((pr / hdriPath).string());
        candidates.push_back((pr / "assets" / hdriPath).string());
    }
    candidates.push_back(hdriPath);
    candidates.push_back("assets/" + hdriPath);
    candidates.push_back("../assets/" + hdriPath);
    // Fallback: walk up from the working directory looking for a .heproject.
    fs::path search = fs::current_path();
    for (int i = 0; i < 10 && !search.empty(); ++i) {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(search, fs::directory_options::skip_permission_denied, ec)) {
            if (entry.path().extension() == ".heproject") {
                candidates.push_back((search / hdriPath).string());
                candidates.push_back((search / "assets" / hdriPath).string());
                break;
            }
        }
        auto parent = search.parent_path();
        if (parent == search) break;
        search = parent;
    }
    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (fs::exists(candidate, ec)) return candidate;
    }
    return {};
}

std::string EngineFrameRenderer::skyIdentity(const std::string& hdriPath) const
{
    return hdriPath + "#" + std::to_string(m_quality.skySize) + "_" + std::to_string(m_quality.reflectionSize);
}

const DerivedDataCache& EngineFrameRenderer::skyCache(bool& writable) const
{
    writable = m_environmentCache.HasRoot() || m_derivedDataWritable;
    return m_environmentCache.HasRoot() ? m_environmentCache : m_derivedData;
}

EnvironmentResourceSettings EngineFrameRenderer::environmentSettings(const std::string& resolvedHdri)
{
    const EnvironmentResourceSettings plain{m_quality.skySize, m_quality.reflectionSize, false};
    if (!VulkanTexture::CanSample(m_device->physicalDevice, Hephaestus::TextureFormat::Bc6hUfloat)) return plain;
    const EnvironmentResourceSettings compressed = CompressedEnvironmentSettings(m_quality.skySize, m_quality.reflectionSize);
    std::error_code ec;
    if (std::filesystem::exists(PackagedEnvironmentPath(resolvedHdri, compressed), ec)) return compressed;
    if (!m_environmentCompressor) return plain;
    bool writable = false;
    const DerivedDataCache& cache = skyCache(writable);
    const std::string key = cache.HasRoot() ? EnvironmentCacheKey(resolvedHdri, compressed) : std::string();
    if (key.empty()) return plain;
    if (cache.Has(key)) return compressed;
    // Compressing an 8k sky takes seconds: the uncompressed one shows until it is ready.
    if (!m_environmentCompressions.count(key)) {
        auto ok = std::make_shared<bool>(false);
        m_environmentCompressions[key] = m_jobs.Submit(
            0,
            [resolvedHdri, compressed, cache = cache, writable, compress = m_environmentCompressor,
             ok](const std::atomic<bool>&) mutable {
                EnvironmentResources resources;
                std::string error;
                *ok = PrepareEnvironmentResources(resolvedHdri, compressed, &cache, writable, resources, error, nullptr, compress);
                if (!*ok) std::cerr << "[Skybox] Could not compress " << resolvedHdri << ": " << error << "\n";
            },
            [this, ok] {
                if (*ok) m_lastSkyboxPath.clear(); // loaded again, from derived data
            });
    }
    return plain;
}

void EngineFrameRenderer::requestSky(const std::string& hdriPath)
{
    if (m_skyJob) std::exchange(m_skyJob, nullptr)->store(true); // another sky was asked for meanwhile
    m_preparedSky.reset();
    m_skyRequested = skyIdentity(hdriPath);
    auto sky = std::make_shared<PreparedSky>();
    sky->path = resolveHdriPath(hdriPath);
    if (sky->path.empty()) {
        std::cerr << "[Skybox] Could not resolve HDRI path: " << hdriPath << "\n";
        m_preparedSky = sky; // not ok: the scene goes on without it
        return;
    }
    bool writable = false;
    const DerivedDataCache& source = skyCache(writable);
    auto prepare = [sky, settings = environmentSettings(sky->path), cache = source, writable](const std::atomic<bool>&) mutable {
        const auto start = std::chrono::steady_clock::now();
        std::string error;
        sky->ok = PrepareEnvironmentResources(sky->path, settings, &cache, writable, sky->resources, error, &sky->fromCache);
        if (!sky->ok) std::cerr << "[Skybox] " << error << "\n";
        sky->milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    if (!m_asyncResources) {
        prepare(std::atomic<bool>{false});
        m_preparedSky = sky;
        return;
    }
    m_skyJob = m_jobs.Submit(3, prepare, [this, sky] {
        m_skyJob.reset();
        m_preparedSky = sky;
    });
}

void EngineFrameRenderer::showSky(const PreparedSky& sky)
{
    if (!sky.ok) return;
    vkDeviceWaitIdle(m_device->device);
    m_skybox.LoadEnvironment(sky.path, sky.resources, m_device->allocator, m_device->physicalDevice, m_device->commandPool,
                             m_device->graphicsQueue, m_device->device);
    std::cout << "[Skybox] Environment " << (sky.fromCache ? "from derived data" : "derived") << " in " << sky.milliseconds
              << " ms\n";
}

bool EngineFrameRenderer::buildMaterialData(const Hephaestus::MaterialRef& ref, MaterialUBO& out)
{
    // Assets and built-ins keep their universal form; a record's own copy (or transient values) is lowered here,
    // which happens only when its cache slot is rebuilt.
    const MaterialShaderProgram* program = ref.values ? materialShaderProgram(ref.id) : nullptr;
    std::optional<UniversalMaterial> lowered;
    const UniversalMaterial* universal = ref.universal;
    if (!universal && ref.values) universal = &lowered.emplace(LowerMaterial(*ref.values));
    const bool complete = CompileStandardMaterial(universal, program ? &program->compiled : nullptr, m_textureSlots, out,
                                                  program ? program->parameterBase : 0u, &m_parameterBlocks);
    takeMaterialBlocks(out);
    m_materialsGlow |= out.emissiveLight > 0.0f;
    return complete;
}

void EngineFrameRenderer::takeMaterialBlocks(const MaterialUBO& material)
{
    m_parameterBlocks.Release(std::exchange(m_pendingMaterialBlocks[0], material.layerBase));
    m_parameterBlocks.Release(std::exchange(m_pendingMaterialBlocks[1], material.deformBase));
}

uint32_t EngineFrameRenderer::entryBlendMode(uint32_t entry) const
{
    return reinterpret_cast<const MaterialUBO*>(m_materialRegistry.Data(entry))->blendMode;
}

size_t EngineFrameRenderer::MaterialSourceAdapter::SlotCount(const RenderObject& object)
{
    size_t slots = std::max({size_t(1), static_cast<size_t>(std::max(object.submeshCount, 0)), object.materialPaths.size()});
    for (size_t handle : object.meshParts) {
        if (handle >= renderer.m_meshes.Entries().size()) continue;
        for (const auto& submesh : renderer.m_meshes.Entries()[handle].submeshes) {
            slots = std::max(slots, static_cast<size_t>(std::max(submesh.materialSlot, 0)) + 1);
        }
    }
    return slots;
}

bool EngineFrameRenderer::MaterialSourceAdapter::BuildData(const Hephaestus::MaterialRef& material, void* data)
{
    return renderer.buildMaterialData(material, *static_cast<MaterialUBO*>(data));
}

EngineFrameRenderer::ResolvedMaterial EngineFrameRenderer::resolvedMaterial(const RenderScene& scene,
                                                                            const RenderObject& object, int slot)
{
    slot = std::max(slot, 0);
    return m_materialCache.Record(scene, object, m_materialSource, static_cast<size_t>(slot) + 1)[slot];
}

void EngineFrameRenderer::beginMaterialFrame(const RenderScene* scene)
{
    m_materialFrame = {};
    const auto start = std::chrono::steady_clock::now();
    if (!m_materialCacheEnabled) m_materialCache.Invalidate(); // diagnostic: resolve everything every frame
    if (std::exchange(m_texturesArrived, false)) m_materialCache.Retry();
    if (start >= m_materialRetryAt) {
        if (m_assetChangeChecks) m_failedTextures.clear(); // the files may be there, or right, by now
        m_materialCache.Retry();
        m_materialRetryAt = start + kMaterialRecheckInterval;
    }
    // Material files and model defaults are rechecked on the interval draws used to recheck them, so edits on disk
    // still reach every record; a changed result invalidates the cache. Checks stop for the frame once they take
    // kMaterialRecheckBudget (the rest wait a frame), so thousands of files spread out instead of one spike per
    // interval; at least one file is checked per frame. Material files and model defaults take turns going first.
    if (m_assetChangeChecks) {
        bool spent = false;
        auto recheck = [&](const auto& checks, auto&& check) {
            std::vector<std::string> stale;
            for (const auto& [path, entry] : checks) {
                if (start - entry.checkedAt >= kMaterialRecheckInterval) stale.push_back(path);
            }
            for (const std::string& path : stale) {
                if (spent) return;
                check(path);
                spent = std::chrono::steady_clock::now() - start >= kMaterialRecheckBudget;
            }
        };
        auto materials = [&] {
            recheck(m_materialPathChecks, [this](const std::string& path) { resolveMaterialFromPath(path); });
        };
        auto defaults = [&] {
            recheck(m_meshDefaultMaterials, [this](const std::string& path) { meshDefaultMaterials(path); });
        };
        m_recheckDefaultsFirst = !m_recheckDefaultsFirst;
        if (m_recheckDefaultsFirst) {
            defaults();
            materials();
        } else {
            materials();
            defaults();
        }
    }
    m_materialFrame.sourcesMs =
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
    m_materialCache.BeginFrame(scene);
    // A full texture array: what this frame's new records need may take the slots of materials nothing uses.
    if (m_materialTextureSlots.size() >= kMaxMaterialTextureSlots &&
        (m_textureSlotsShort || (scene && (scene->Stats().created || scene->Stats().contentChanged)))) {
        m_textureSlotsShort = false; // set again by the next retry if that was not enough
        m_materialCache.ReleaseUnused();
    }
}

void EngineFrameRenderer::resetMaterialRegistry()
{
    m_materialRegistry.SetBlocks(&m_parameterBlocks, {offsetof(MaterialUBO, layerBase), offsetof(MaterialUBO, deformBase)});
    MaterialUBO defaults;
    buildMaterialData({}, defaults);
    m_materialCache.Clear();
    m_transientMaterialEntries.clear();
    m_previousTransientEntries.clear();
    m_materialRegistry.Reset(sizeof(MaterialUBO), &defaults);
    // Parameter blocks restart too; bindings that outlive the reset take their blocks again.
    m_parameterBlocks.Clear();
    m_pendingMaterialBlocks = {};
    auto rebind = [this](MaterialShaderProgram& binding) { binding.parameterBase = acquireParameterBlock(binding); };
    for (auto& [id, binding] : m_materialShaderPrograms) rebind(*binding);
    for (auto& [entity, binding] : m_materialShaderOverrides) rebind(*binding);
    for (InstanceBuffers& buffers : m_instanceBuffers) {
        buffers.materialsWritten = false;
        buffers.parametersWritten = false;
    }
}

Hephaestus::MaterialRef EngineFrameRenderer::builtinMaterial(BuiltinMaterial& builtin, const MaterialComponent& values)
{
    if (!m_materialStore->IsValid(builtin.id)) {
        builtin.id = m_materialStore->Create(Hephaestus::MaterialKind::Runtime, &values);
        builtin.universal = LowerMaterial(values);
    }
    return {builtin.id, &values, &*builtin.universal};
}

Hephaestus::MaterialRef EngineFrameRenderer::resolveMaterialForSlot(const RenderScene& scene,
                                                                   const RenderObject& object,
                                                                   int slot)
{
    if (object.Has(kRenderPreviewGhost)) {
        static const MaterialComponent ghost = [] {
            MaterialComponent material(Vec3(0.45f, 0.7f, 1.0f));
            material.blendMode = MaterialBlendMode::AlphaBlend;
            material.opacity = 0.35f;
            return material;
        }();
        return builtinMaterial(m_ghostMaterial, ghost);
    }
    if (slot < 0) slot = 0;
    // 1) Check per-slot material path assignment (from ImGUI editor)
    if (static_cast<size_t>(slot) < object.materialPaths.size()) {
        const std::string& slotPath = scene.Path(object.materialPaths[slot]);
        if (!slotPath.empty()) {
            if (const Hephaestus::MaterialRef mat = resolveMaterialFromPath(slotPath); mat.values) {
                return mat;
            }
        }
    }
    // 2) The model's default material for this slot
    if (object.meshAsset != 0) {
        const std::vector<std::string>& defaults = meshDefaultMaterials(scene.Path(object.meshAsset));
        if (static_cast<size_t>(slot) < defaults.size() && !defaults[slot].empty()) {
            if (const Hephaestus::MaterialRef mat = resolveMaterialFromPath(defaults[slot]); mat.values) {
                return mat;
            }
        }
    }
    // 3) Fallback: entity's own MaterialComponent (single material for all submeshes)
    if (object.material) {
        return {object.materialId, object.material.get()};
    }
    // 4) No material assigned
    return {};
}

const std::vector<std::string>& EngineFrameRenderer::meshDefaultMaterials(const std::string& meshAssetPath)
{
    const auto now = std::chrono::steady_clock::now();
    MeshDefaultsCheck& entry = m_meshDefaultMaterials[meshAssetPath];
    if (entry.checkedAt != std::chrono::steady_clock::time_point{} &&
        (!m_assetChangeChecks || now - entry.checkedAt < kMaterialRecheckInterval)) {
        return entry.materials;
    }
    const bool checkedBefore = entry.checkedAt != std::chrono::steady_clock::time_point{};
    entry.checkedAt = now;
    std::filesystem::path model(meshAssetPath);
    if (meshAssetPath.rfind("builtin://", 0) == 0) {
        entry.materials.clear();
        return entry.materials;
    }
    if (!model.is_absolute() && !m_projectRoot.empty()) {
        std::error_code ec;
        const std::filesystem::path rooted = std::filesystem::path(m_projectRoot) / model;
        model = std::filesystem::exists(rooted, ec) ? rooted : std::filesystem::path(m_projectRoot) / "assets" / model;
    }
    std::vector<std::string> materials = Hephaestus::MeshSettings::LoadDefaultMaterials(model);
    if (checkedBefore && materials != entry.materials) m_materialCache.Invalidate();
    entry.materials = std::move(materials);
    return entry.materials;
}

static bool FindShadowCastingSun(const RenderScene* scene, Vec3& outDirection)
{
    for (const RenderLight& renderLight : scene->Lights()) {
        const LightComponent& light = renderLight.light;
        if (!renderLight.hasTransform || light.type != LightType::Directional || !light.castShadows ||
            !light.enabled) {
            continue;
        }
        outDirection = renderLight.direction;
        return true;
    }
    return false;
}

void EngineFrameRenderer::recordProbeGISunPass(VkCommandBuffer cmd, uint32_t imageIndex)
{
    // The previous frame's probe update sampled this map.
    VkMemoryBarrier reads{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    reads.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0,
                         1, &reads, 0, nullptr, 0, nullptr);

    VkClearValue clear{};
    clear.depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = m_directionalShadow.renderPass;
    begin.framebuffer = m_probeGI.SunFramebuffer();
    begin.renderArea.extent = {ProbeGI::kSunMapResolution, ProbeGI::kSunMapResolution};
    begin.clearValueCount = 1;
    begin.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport viewport{0.0f, 0.0f, static_cast<float>(ProbeGI::kSunMapResolution),
                        static_cast<float>(ProbeGI::kSunMapResolution), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, {ProbeGI::kSunMapResolution, ProbeGI::kSunMapResolution}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    drawShadowBatches(cmd, imageIndex, m_probeGI.SunViewProj(), m_drawLists.probeSun);
    vkCmdEndRenderPass(cmd);

    VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    written.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    written.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                         &written, 0, nullptr, 0, nullptr);
}

ProbeBakeGeometry EngineFrameRenderer::CollectProbeBakeGeometry(Scene& scene)
{
    ProbeBakeGeometry geometry;
    std::unordered_map<const MaterialComponent*, uint32_t> materialIndex;
    // Baking reads each material's universal semantics: base colour and emitted radiance.
    auto addMaterial = [&](const Hephaestus::MaterialRef& material) {
        const auto found = materialIndex.find(material.values);
        if (found != materialIndex.end()) {
            return found->second;
        }
        ProbeBakeMaterial baked;
        if (material.values) {
            const UniversalMaterial lowered = material.universal ? UniversalMaterial{} : LowerMaterial(*material.values);
            const UniversalSurface& surface = (material.universal ? *material.universal : lowered).surface;
            baked.albedo = Vec3(surface.baseColor.x, surface.baseColor.y, surface.baseColor.z);
            baked.emissive = vscale(Vec3(surface.emissionColor.x, surface.emissionColor.y, surface.emissionColor.z),
                                    surface.emissionIntensity);
        }
        const uint32_t index = static_cast<uint32_t>(geometry.materials.size());
        geometry.materials.push_back(baked);
        materialIndex.emplace(material.values, index);
        return index;
    };

    RenderScene extracted;
    extracted.Synchronize(scene);
    for (const RenderObject* object : extracted.Objects()) {
        if (!object->ProbeStatic()) {
            continue;
        }
        const Mat4& world = object->world;
        auto toWorld = [&](const Vec3& p) {
            const float* m = world.m;
            return Vec3(m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
                        m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
                        m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]);
        };
        for (size_t meshHandle : object->meshParts) {
            if (meshHandle >= m_meshes.Entries().size()) {
                continue;
            }
            const MeshGPU& mesh = m_meshes.Entries()[meshHandle];
            if (mesh.skinned || mesh.cpuIndices.empty()) {
                continue;
            }
            auto addRange = [&](uint32_t first, uint32_t count, uint32_t material) {
                for (uint32_t i = first; i + 2 < first + count && i + 2 < mesh.cpuIndices.size(); i += 3) {
                    geometry.triangles.push_back({toWorld(mesh.cpuPositions[mesh.cpuIndices[i]]),
                                                  toWorld(mesh.cpuPositions[mesh.cpuIndices[i + 1]]),
                                                  toWorld(mesh.cpuPositions[mesh.cpuIndices[i + 2]]),
                                                  material});
                }
            };
            if (mesh.submeshes.empty()) {
                addRange(0, static_cast<uint32_t>(mesh.cpuIndices.size()),
                         addMaterial(resolveMaterialForSlot(extracted, *object, 0)));
            } else {
                for (const auto& submesh : mesh.submeshes) {
                    addRange(submesh.indexOffset, submesh.indexCount,
                             addMaterial(resolveMaterialForSlot(extracted, *object, submesh.materialSlot)));
                }
            }
        }
    }
    return geometry;
}

namespace {
// Main pass depth slices (recordMainPass): in play, view models own the nearest slice and draw-over-world meshes the
// next one.
enum MainDepthLayer : int { kWorldLayer = 0, kOverWorldLayer = 1, kViewModelLayer = 2 };

bool SameMatrix(const Mat4& a, const Mat4& b) { return std::memcmp(a.m, b.m, sizeof(a.m)) == 0; }
} // namespace

void EngineFrameRenderer::batchMotion()
{
    FrameDrawLists& lists = m_drawLists;
    // The draws point nothing at each other's rows, so only what a draw binds decides which copies share one.
    const auto key = [&](uint32_t i) {
        const MotionDraw& d = lists.motionItems[i].draw;
        return std::make_tuple(d.reactive, d.viewport, HandleKey(d.vertexBuffer), d.firstIndex, d.indexCount,
                               HandleKey(d.bones), HandleKey(d.previousBones));
    };
    lists.motionOrder.resize(lists.motionItems.size());
    std::iota(lists.motionOrder.begin(), lists.motionOrder.end(), 0u);
    std::sort(lists.motionOrder.begin(), lists.motionOrder.end(), [&](uint32_t a, uint32_t b) { return key(a) < key(b); });
    lists.motionDraws.clear();
    lists.motionRows.clear();
    for (size_t i = 0; i < lists.motionOrder.size(); ++i) {
        const uint32_t item = lists.motionOrder[i];
        if (i > 0 && key(lists.motionOrder[i - 1]) == key(item)) {
            ++lists.motionDraws.back().rowCount;
        } else {
            lists.motionDraws.push_back(lists.motionItems[item].draw);
            lists.motionDraws.back().firstRow = static_cast<uint32_t>(lists.motionRows.size());
            lists.motionDraws.back().rowCount = 1;
        }
        lists.motionRows.push_back(lists.motionItems[item].row);
    }
}

void EngineFrameRenderer::prepareDrawLists(const RenderScene* scene, const FrameRenderConfig& config,
                                           uint32_t imageIndex)
{
    using Clock = std::chrono::steady_clock;
    const auto buildStart = Clock::now();
    FrameDrawLists& lists = m_drawLists;
    lists.items.clear();
    lists.stream.clear();
    lists.transientRows.clear();
    lists.batches.clear();
    lists.translucent.clear();
    lists.localShadows.clear();
    lists.cascades.fill(BatchRange{});
    lists.main = lists.probeSun = lists.id = lists.outline = BatchRange{};
    lists.hasDirectionalShadow = lists.hasLocalShadows = lists.hasProbeSun = lists.hasId = false;
    lists.mainStats = {};
    lists.shadowInstances = lists.shadowBatches = 0;
    lists.shadowCasterRecords = lists.shadowCollectedRecords = lists.shadowEligible = lists.shadowKept = 0;
    lists.shadowFallback = lists.shadowViews = 0;
    lists.shadowQueries.clear();
    lists.shadowTriangles = 0;
    lists.shadowQueryMs = lists.shadowBatchMs = lists.shadowCollectMs = 0.0f;
    lists.shadowMode = Hephaestus::VisibilityMode::Off;
    m_shadowViewStats.clear();
    lists.materialOverflow = lists.streamOverflow = 0;
    lists.mainPrepareMs = lists.mainBatchMs = 0.0f;
    lists.materialOrder.Reset();
    lists.materialOrder.Rank(Hephaestus::RenderMaterialRegistry::kDefault); // first, as in S3's table
    lists.rowsWritten = lists.uploadBytes = 0;
    lists.skipped = 0;
    lists.meshesReduced = 0;
    lists.trianglesSaved = 0;
    lists.motionItems.clear();
    lists.motionDraws.clear();
    lists.motionRows.clear();
    const std::optional<Mat4> lastViewModelRebase = lists.viewModelRebase;
    lists.viewModelRebase.reset();
    m_renderTargetDraws.clear();
    lists.transientBase = scene ? static_cast<uint32_t>(scene->SlotCount()) : 0;
    const bool instancing = m_instancingEnabled;

    // Rows for instances that are not render scene records (editor camera meshes, particles), after the slots.
    auto transientRow = [&](const Mat4& model, uint32_t entityId) {
        lists.transientRows.push_back(Hephaestus::MakeInstanceRow(model, entityId));
        return lists.transientBase + static_cast<uint32_t>(lists.transientRows.size() - 1);
    };
    // This frame's per-draw materials (particles) keep their entries until the next frame has acquired its own.
    std::swap(m_previousTransientEntries, m_transientMaterialEntries);
    m_transientMaterialEntries.clear();
    // Entry of a material the renderer owns (built-ins): the shared map keeps it referenced.
    auto sharedEntry = [&](const Hephaestus::MaterialRef& material) {
        bool incomplete = false;
        const uint32_t entry = m_materialCache.AcquireShared(material, m_materialSource, incomplete);
        m_materialRegistry.Release(entry);
        return entry;
    };
    auto batchItems = [&](BatchRange& range) {
        range.first = static_cast<uint32_t>(lists.batches.size());
        const Hephaestus::DrawBatchStats stats = lists.batcher.Build(lists.items, instancing, lists.stream, lists.batches,
                                                                           &lists.materialOrder);
        range.count = static_cast<uint32_t>(lists.batches.size()) - range.first;
        lists.items.clear();
        return stats;
    };

    if (scene && !m_meshes.Entries().empty()) {
        if (config.isPlaying) {
            if (const auto& activeCamera = scene->ActiveCamera()) {
                Mat4 rebase = Mat4::Multiply(m_view.frame, Mat4::Invert(activeCamera->world));
                lists.viewModelRebase = Mat4::Multiply(
                    Hephaestus::MakeViewModelFovAdjust(m_view.view, activeCamera->view.fovDegrees,
                                                       activeCamera->view.viewModelFovDegrees),
                    rebase);
            } else {
                // No camera component (a game module driving the view camera): view models are in the view's own frame.
                lists.viewModelRebase = m_view.frame;
            }
        }
        const std::optional<Mat4>& viewModelRebase = lists.viewModelRebase;
        const bool wantWireframe = (config.shadingMode == ViewShadingMode::Wireframe);
        const bool translucentPipelines = m_pipeline->GetTranslucentPipeline(1) != VK_NULL_HANDLE;

        // Resolve the materials of a mesh that is not drawn (hidden, or outside the camera) too: building their data
        // loads their textures with the scene rather than on the frame the mesh first shows, and keeps them current.
        auto warmTextures = [&](const RenderObject& object) {
            if (object.Has(kRenderHasMesh)) m_materialCache.Record(*scene, object, m_materialSource);
        };

        // What the motion vector pass draws of the main view: whatever does not simply stay put in the world.
        const bool collectMotion = m_motion.View() != VK_NULL_HANDLE;
        const bool moves = collectMotion && !m_view.cut;
        const bool synced = scene->SyncSerial() != m_motionSync; // else previousWorld is older than the last frame
        m_motionSync = scene->SyncSerial();
        // shortcut: a surface that bends in its vertex shader is marked with its undeformed shape, so the parts that
        // bend away from the viewer keep their history; give the motion pass the deformation when foliage trails.
        const auto animates = [&](const ResolvedMaterial& resolved) {
            const auto& data = *reinterpret_cast<const MaterialUBO*>(m_materialRegistry.Data(resolved.entry));
            if (StandardMaterialAnimates(data, m_parameterBlocks)) return true;
            // Only a plugin node's own GLSL can read the time in a graph.
            const MaterialShaderProgram* own = resolved.program ? materialShaderProgram(resolved.id) : nullptr;
            return own && own->universal && !own->universal->requirements.rendererSpecific.empty();
        };

        // A mesh with surface detail (DetailBake.h) draws its simpler versions with its original's normals, and the Levels
        // view colours what is drawn: a copy of the material's entry that says so.
        const bool levelsView = config.shadingMode == ViewShadingMode::Levels;
        std::unordered_map<uint64_t, uint32_t> detailEntries;
        const auto detailEntry = [&](const ResolvedMaterial& resolved, const MeshGPU& mesh, const MeshLodLevel* level) {
            const bool detail = !mesh.detailNormals.empty();
            if (!detail && !levelsView) return resolved.entry;
            const MaterialShaderProgram* own = resolved.program ? materialShaderProgram(resolved.id) : nullptr;
            if (own && own->compiled.interfaceVersion < kSurfaceDetailInterfaceVersion) return resolved.entry;
            uint32_t bits = levelsView && level
                                ? static_cast<uint32_t>(level - mesh.lods.data() + 1) << kSurfaceDetailLevelShift : 0u;
            if (detail) {
                const uint32_t normals = ensureMaterialTextureSlot(mesh.detailNormals, Hephaestus::TextureUsage::ObjectNormal);
                if (normals != m_defaultMaterialTextureSlot) {
                    bits |= normals | kSurfaceDetailBaked | (level ? kSurfaceDetailNormals : 0u);
                }
            }
            if (bits == 0) return resolved.entry;
            const auto [known, added] = detailEntries.try_emplace(uint64_t(resolved.entry) << 32 | bits, 0u);
            if (added) {
                MaterialUBO data;
                std::memcpy(&data, m_materialRegistry.Data(resolved.entry), sizeof(data));
                data.surfaceDetail = bits;
                known->second = m_materialRegistry.Acquire(&data);
                m_transientMaterialEntries.push_back(known->second);
            }
            return known->second;
        };

        // The current view's draws of one record: opaque and masked surfaces into lists.items, translucent ones into
        // lists.translucent. False when it has nothing to draw.
        auto addRecord = [&](const RenderObject& object, int depthLayer, bool wireframe, bool mainView) {
            const bool backfaceCulling = object.Has(kRenderBackfaceCulling);
            const std::vector<ResolvedMaterial>* materials = &m_materialCache.Record(*scene, object, m_materialSource);
            auto slotMaterial = [&](int slot) {
                slot = std::max(slot, 0);
                if (static_cast<size_t>(slot) >= materials->size()) {
                    materials = &m_materialCache.Record(*scene, object, m_materialSource, static_cast<size_t>(slot) + 1);
                }
                return (*materials)[slot];
            };
            const bool viewModel = depthLayer == kViewModelLayer;
            const bool moved = moves && synced && object.changedSync == scene->SyncSerial() && object.historyValid &&
                               !SameMatrix(object.previousWorld, object.world);
            std::optional<MotionRow> motionRow; // made for the first part that needs it
            const auto motionItem = [&](const MeshGPU& mesh, uint32_t offset, uint32_t count, bool reactive) {
                if (!motionRow) {
                    motionRow = {object.model, object.model};
                    if (moved) {
                        motionRow->previousModel =
                            SameMatrix(object.model, object.world)
                                ? object.previousWorld
                                : Mat4::Multiply(object.previousWorld, Mat4::Multiply(Mat4::Invert(object.world), object.model));
                    }
                    if (viewModel) {
                        const Mat4& before = moves && lastViewModelRebase ? *lastViewModelRebase : *viewModelRebase;
                        motionRow->model = Mat4::Multiply(*viewModelRebase, motionRow->model);
                        motionRow->previousModel = Mat4::Multiply(before, motionRow->previousModel);
                    }
                }
                FrameDrawLists::MotionItem item;
                item.draw.vertexBuffer = mesh.vertexBuffer.buffer;
                item.draw.indexBuffer = mesh.indexBuffer.buffer;
                item.draw.firstIndex = offset;
                item.draw.indexCount = count;
                item.draw.reactive = reactive;
                item.draw.viewport = depthLayer;
                item.row = *motionRow;
                if (reactive) item.row.previousModel = item.row.model;
                return item;
            };
            bool drewAny = false;
            for (size_t part = 0; part < object.meshParts.size(); ++part) {
                const size_t handle = object.meshParts[part];
                if (handle >= m_meshes.Entries().size()) {
                    continue;
                }
                const MeshGPU& mesh = m_meshes.Entries()[handle];
                if (mesh.indexCount == 0 || mesh.vertexBuffer.buffer == VK_NULL_HANDLE ||
                    mesh.indexBuffer.buffer == VK_NULL_HANDLE) {
                    continue;
                }
                const VkDescriptorSet boneSet = resolveSkinnedBoneSet(object, mesh);
                const bool skinned = mesh.skinned && boneSet != VK_NULL_HANDLE && m_skinned.pipeline != VK_NULL_HANDLE;
                const VkPipeline desiredPipeline = skinned ? getSkinnedPipeline(backfaceCulling, wireframe)
                                                           : m_pipeline->GetPipeline(backfaceCulling, wireframe);
                if (desiredPipeline == VK_NULL_HANDLE) {
                    continue;
                }

                const MeshLodLevel* level = drawnLevel(object, part, mesh, mainView);
                if (mainView && !mesh.lods.empty()) noteLevel(object.id.index, part, mesh, level);
                if (level && mainView) {
                    ++lists.meshesReduced;
                    lists.trianglesSaved += (mesh.indexCount - level->indexCount) / 3;
                }
                // Moved by itself, or a skinned mesh in another pose: drawn into the motion vectors as one range where
                // its opaque surfaces follow each other.
                bool posed = false;
                const VkDescriptorSet lastBones = skinned && moves ? previousBoneSet(object, boneSet, posed) : boneSet;
                const bool drawsMotion = mainView && moves && (moved || viewModel || posed);
                size_t openMotion = SIZE_MAX;
                const auto addMotion = [&](uint32_t offset, uint32_t count) {
                    if (openMotion != SIZE_MAX) {
                        MotionDraw& open = lists.motionItems[openMotion].draw;
                        if (open.firstIndex + open.indexCount == offset) {
                            open.indexCount += count;
                            return;
                        }
                    }
                    auto item = motionItem(mesh, offset, count, false);
                    if (skinned) {
                        item.draw.bones = boneSet;
                        item.draw.previousBones = lastBones;
                    }
                    openMotion = lists.motionItems.size();
                    lists.motionItems.push_back(item);
                };

                // Translucent submeshes of unskinned meshes are drawn after every opaque surface.
                auto addSurface = [&](ResolvedMaterial resolved, uint32_t offset, uint32_t count) {
                    if (count == 0) return;
                    if (level || levelsView) resolved.entry = detailEntry(resolved, mesh, level);
                    const uint32_t blendMode = entryBlendMode(resolved.entry);
                    if (IsStandardTranslucent(blendMode) && !skinned && translucentPipelines) {
                        const Mat4 drawn = depthLayer == kViewModelLayer ? Mat4::Multiply(*viewModelRebase, object.model)
                                                                         : object.model;
                        TranslucentDraw draw;
                        draw.mesh = &mesh;
                        draw.blendMode = blendMode;
                        draw.materialId = resolved.id;
                        draw.materialIndex = resolved.entry;
                        draw.row = object.id.index;
                        draw.indexOffset = offset;
                        draw.indexCount = count;
                        draw.depthLayer = depthLayer;
                        draw.distance = vlen(vsub(Vec3(drawn.m[12], drawn.m[13], drawn.m[14]), m_view.position));
                        lists.translucent.push_back(draw);
                        if (mainView && collectMotion) lists.motionItems.push_back(motionItem(mesh, offset, count, true));
                        return;
                    }
                    if (drawsMotion) addMotion(offset, count);
                    if (mainView && collectMotion && !skinned && animates(resolved)) {
                        lists.motionItems.push_back(motionItem(mesh, offset, count, true));
                    }
                    VkPipeline surfacePipeline = desiredPipeline;
                    if (!skinned && !wireframe && resolved.program) {
                        if (const SurfacePipelines* own = materialShaderPipelines(resolved.id, "main")) {
                            surfacePipeline = backfaceCulling ? own->opaqueBackface : own->opaque;
                        }
                    } else if (skinned && resolved.program && m_skinnedGraphWarnings.insert(resolved.id).second) {
                        // No skinned permutation of graph programs exists: said once per material, not silently.
                        const auto* asset = m_materialAssets.Find(resolved.id);
                        std::cerr << "[EngineFrameRenderer] Material "
                                  << (asset ? asset->path.generic_string() : std::to_string(resolved.id.index))
                                  << " has a compiled graph program, but skinned meshes have no graph permutation; "
                                     "drawn with the standard surface shader\n";
                    }
                    if (!skinned && !resolved.program && config.shadingMode == ViewShadingMode::Lit &&
                        IsStandardCommonSurface(
                            *reinterpret_cast<const MaterialUBO*>(m_materialRegistry.Data(resolved.entry)))) {
                        surfacePipeline = m_pipeline->GetCommonPipeline(backfaceCulling);
                    }
                    Hephaestus::DrawItem item;
                    item.key.layer = static_cast<uint32_t>(depthLayer);
                    item.key.material = resolved.entry;
                    item.key.pipeline = HandleKey(surfacePipeline);
                    item.key.vertexBuffer = HandleKey(mesh.vertexBuffer.buffer);
                    item.key.indexBuffer = HandleKey(mesh.indexBuffer.buffer);
                    item.key.indexOffset = offset;
                    item.key.indexCount = count;
                    item.key.resourceSet = skinned ? HandleKey(boneSet) : 0;
                    item.row = object.id.index;
                    lists.items.push_back(item);
                };
                if (mesh.submeshes.empty()) {
                    addSurface(slotMaterial(0), level ? level->indexOffset : 0, level ? level->indexCount : mesh.indexCount);
                } else {
                    for (const auto& submesh : level ? level->submeshes : mesh.submeshes) {
                        if (submesh.indexCount == 0) continue;
                        addSurface(slotMaterial(submesh.materialSlot), submesh.indexOffset, submesh.indexCount);
                    }
                }
                drewAny = true;
            }
            return drewAny;
        };

        // ── Main pass: opaque and masked surfaces batched, translucent ones sorted back to front ──
        const auto mainStart = Clock::now();
        const bool cinematic = config.isPlaying && scene->ActiveCamera() && scene->ActiveCamera()->cinematic;
        for (const RenderObject* objectPtr : scene->Objects()) {
            const RenderObject& object = *objectPtr;
            if (object.Has(kRenderToTarget)) {
                collectRenderTargetDraws(*scene, object);
                continue;
            }
            if (!IsEditorEntityVisible(object.entityId, config)) {
                lists.skipped++;
                continue;
            }
            if (!object.Has(kRenderVisible)) {
                warmTextures(object);
                lists.skipped++;
                continue;
            }
            if (config.isPlaying && object.Has(kRenderHideInGame)) {
                lists.skipped++;
                continue;
            }
            if (!object.Has(kRenderHasMesh)) {
                lists.skipped++;
                continue;
            }
            if (cinematic && object.Has(kRenderViewModel)) { // the player's arms are not in a sequence's shots
                warmTextures(object);
                lists.skipped++;
                continue;
            }
            ++m_frameVisibility.eligible;
            if (mainViewCulls(object)) {
                // Draws this record would have issued, for "before culling" diagnostics.
                ++m_frameVisibility.culled;
                for (size_t handle : object.meshParts) {
                    if (handle >= m_meshes.Entries().size()) continue;
                    const MeshGPU& mesh = m_meshes.Entries()[handle];
                    if (mesh.indexCount == 0 || mesh.vertexBuffer.buffer == VK_NULL_HANDLE) continue;
                    if (mesh.submeshes.empty()) {
                        ++m_frameVisibility.culledDraws;
                        m_frameVisibility.culledTriangles += mesh.indexCount / 3;
                    }
                    for (const auto& submesh : mesh.submeshes) {
                        if (submesh.indexCount == 0) continue;
                        ++m_frameVisibility.culledDraws;
                        m_frameVisibility.culledTriangles += submesh.indexCount / 3;
                    }
                }
                warmTextures(object);
                lists.skipped++;
                continue;
            }

            const int depthLayer = !viewModelRebase                      ? kWorldLayer
                                   : object.Has(kRenderViewModel)     ? kViewModelLayer
                                   : object.Has(kRenderDrawOverWorld) ? kOverWorldLayer
                                                                      : kWorldLayer;
            if (!addRecord(object, depthLayer, wantWireframe, true)) {
                lists.skipped++;
            }
        }

        const size_t cameraMeshHandle = m_meshes.GetMeshHandle(kEditorCameraMeshKey);
        if (cameraMeshHandle < m_meshes.Entries().size() && m_meshes.Entries()[cameraMeshHandle].indexCount > 0) {
            const MeshGPU& mesh = m_meshes.Entries()[cameraMeshHandle];
            static const MaterialComponent cameraMaterial(Vec3(0.6f, 0.6f, 0.7f));
            const VkPipeline pipeline = m_pipeline->GetPipeline(false, wantWireframe);
            if (pipeline != VK_NULL_HANDLE) {
                for (const auto& [handle, model] : EditorCameraMeshes(*scene, config)) {
                    Hephaestus::DrawItem item;
                    item.key.material = sharedEntry(builtinMaterial(m_cameraMaterial, cameraMaterial));
                    item.key.pipeline = HandleKey(pipeline);
                    item.key.vertexBuffer = HandleKey(mesh.vertexBuffer.buffer);
                    item.key.indexBuffer = HandleKey(mesh.indexBuffer.buffer);
                    item.key.indexCount = mesh.indexCount;
                    item.row = transientRow(model, handle);
                    lists.items.push_back(item);
                }
            }
        }
        const auto mainBatchStart = Clock::now();
        lists.mainPrepareMs = std::chrono::duration<float, std::milli>(mainBatchStart - mainStart).count();
        lists.mainStats = batchItems(lists.main);
        lists.mainBatchMs = std::chrono::duration<float, std::milli>(Clock::now() - mainBatchStart).count();

        // The current view's particles, then all its translucent draws in order.
        auto addTranslucent = [&](const FrameRenderConfig& viewConfig, bool mainView) {
            // Particles: camera-facing quads of the built-in plane, coloured and faded over each particle's life.
            const size_t planeHandle = m_meshes.GetMeshHandle("builtin://plane");
            if (planeHandle < m_meshes.Entries().size() && m_meshes.Entries()[planeHandle].indexCount > 0) {
                const MeshGPU& plane = m_meshes.Entries()[planeHandle];
                const float* v = m_view.view.m;
                const Vec3 viewRight(v[0], v[4], v[8]);
                const Vec3 viewUp(v[1], v[5], v[9]);
                const Vec3 towardViewer(v[2], v[6], v[10]);
                constexpr float kPlaneSize = 1.5f; // BuildPlane is 1.5 m across
                // shortcut: the per-frame particle cap dates from the fixed 1,024-entry material table; the table now grows,
                // so raise or remove it when particle emitters need more.
                constexpr size_t kMaxParticleDraws = 768;
                size_t particleDraws = 0;
                for (const RenderParticleEmitter& emitter : scene->ParticleEmitters()) {
                    if (!IsEditorEntityVisible(emitter.entityId, viewConfig)) continue;
                    if (emitter.particles.empty() || emitter.materialPath == 0) continue;
                    const Hephaestus::MaterialRef base = resolveMaterialFromPath(scene->Path(emitter.materialPath));
                    if (!base.values) continue;
                    // Particles draw the emitter's material without its graph, tinted per particle (per-draw values).
                    MaterialUBO baseData;
                    CompileStandardMaterial(base.universal, nullptr, m_textureSlots, baseData, 0, &m_parameterBlocks);
                    takeMaterialBlocks(baseData); // kept while this emitter's entries are made
                    for (const Particle& particle : emitter.particles) {
                        if (particleDraws >= kMaxParticleDraws) break;
                        const float t = std::clamp(particle.age / particle.lifetime, 0.0f, 1.0f);
                        auto mix = [t](float a, float b) { return a + (b - a) * t; };
                        MaterialUBO data = baseData;
                        ApplyStandardParticleColor(data,
                                                   Vec3(mix(emitter.colorStart.x, emitter.colorEnd.x),
                                                        mix(emitter.colorStart.y, emitter.colorEnd.y),
                                                        mix(emitter.colorStart.z, emitter.colorEnd.z)),
                                                   std::clamp(mix(emitter.colorStart.w, emitter.colorEnd.w), 0.0f, 1.0f));
                        const float half = mix(emitter.sizeStart, emitter.sizeEnd) * particle.sizeScale / kPlaneSize;
                        const float c = std::cos(particle.rotation), sn = std::sin(particle.rotation);
                        const Vec3 right = vadd(vscale(viewRight, c), vscale(viewUp, sn));
                        const Vec3 up = vsub(vscale(viewUp, c), vscale(viewRight, sn));
                        Mat4 model = Mat4::Identity();
                        model.m[0] = right.x * half; model.m[1] = right.y * half; model.m[2] = right.z * half;
                        model.m[4] = towardViewer.x; model.m[5] = towardViewer.y; model.m[6] = towardViewer.z;
                        model.m[8] = up.x * half; model.m[9] = up.y * half; model.m[10] = up.z * half;
                        model.m[12] = particle.position.x;
                        model.m[13] = particle.position.y;
                        model.m[14] = particle.position.z;
                        TranslucentDraw draw;
                        draw.mesh = &plane;
                        draw.blendMode = data.blendMode;
                        draw.materialIndex = m_materialRegistry.Acquire(&data);
                        m_transientMaterialEntries.push_back(draw.materialIndex);
                        draw.row = transientRow(model, emitter.entityId);
                        draw.indexOffset = 0;
                        draw.indexCount = plane.indexCount;
                        draw.distance = vlen(vsub(particle.position, m_view.position));
                        lists.translucent.push_back(draw);
                        if (mainView && collectMotion) {
                            FrameDrawLists::MotionItem item;
                            item.draw.vertexBuffer = plane.vertexBuffer.buffer;
                            item.draw.indexBuffer = plane.indexBuffer.buffer;
                            item.draw.indexCount = plane.indexCount;
                            item.draw.reactive = true;
                            item.row = {model, model};
                            lists.motionItems.push_back(item);
                        }
                        ++particleDraws;
                    }
                }
            }

            // World surfaces first, then draw-over-world meshes, then view models (always nearer), each far to near.
            // Each translucent surface is its own draw, so this order is kept exactly.
            std::stable_sort(lists.translucent.begin(), lists.translucent.end(),
                             [](const TranslucentDraw& a, const TranslucentDraw& b) {
                                 if (a.depthLayer != b.depthLayer) return a.depthLayer < b.depthLayer;
                                 return a.distance > b.distance;
                             });
            for (TranslucentDraw& draw : lists.translucent) {
                draw.instance = static_cast<uint32_t>(lists.stream.size());
                lists.stream.push_back(draw.row);
                lists.materialOrder.Rank(draw.materialIndex); // later lists order these as S3's table did
            }
        };
        addTranslucent(config, true);
        batchMotion();

        // ── Camera views: their own culling, order and batches over the same rows and materials ──
        const FrameRenderConfig viewConfig = cameraViewConfig(config);
        bool cameraViews = false;
        forEachCameraView([&](const CameraViewRequest&, CameraViewTarget&) {
            cameraViews = true;
            lists.translucent.clear();
            for (const RenderObject* object : scene->Objects()) {
                if (!object->Has(kRenderVisible) || !object->Has(kRenderHasMesh) || object->Has(kRenderHideInGame) ||
                    object->Has(kRenderToTarget) || mainViewCulls(*object)) continue;
                addRecord(*object, kWorldLayer, false, false);
            }
            batchItems(lists.main);
            addTranslucent(viewConfig, false);
        });

        // ── Shadow casters: collected once, then culled and batched per shadow view (cascade, spot, point face).
        // Each view queries its own light volume; the main camera's visibility is never used here. ──
        const bool directionalShadow = config.renderShadows && m_directionalShadow.IsValid() && !m_sunRayTraced &&
                                       m_hasShadowCascades;
        m_localShadowDraws.clear();
        if (config.renderShadows && m_localShadow.IsValid() && !m_localShadowJobs.empty()) {
            m_shadowTiles.Update(*scene,
                                 {scene->SceneIdentity(), scene->Generation(), m_meshes.MeshBoundsRevision(),
                                  m_materialCache.Stamp(), config.isPlaying, config.editorHiddenEntities,
                                  config.editorIsolatedEntities},
                                 m_levelChanges);
            m_levelChanges.clear();
            for (uint32_t j = 0; j < m_localShadowJobs.size(); ++j) {
                const LocalShadowJob& job = m_localShadowJobs[j];
                if (m_shadowTiles.Keeps(job.tile, job.viewProj)) continue;
                m_shadowTiles.Drop(job.tile);
                m_localShadowDraws.push_back(j);
            }
            m_shadowTilesKept = m_shadowTiles.Any();
        } else if (!m_levelChanges.empty()) {
            m_shadowTiles.Clear(); // nobody tells the tiles about these
            m_levelChanges.clear();
        }
        const bool localShadows = !m_localShadowDraws.empty();
        if (directionalShadow || localShadows) {
            // Bounds from a sync that predates the current mesh library may be stale: cull nothing this frame.
            lists.shadowMode = scene->SyncedMeshBoundsRevision() == m_meshes.MeshBoundsRevision() ? m_shadowCullingMode
                                                                                         : Hephaestus::VisibilityMode::Off;
            const auto queryStart = Clock::now();
            if (directionalShadow) {
                // Receivers: only main-view fragments sample the cascades (triangle.frag), and cascade c only for view
                // depths from the last tenth of cascade c - 1 (the cross-fade band) to its own split. Valid when the
                // shaders sample with the matrices drawn here (one shadowed sun; several would disagree already).
                // Camera views sample the same cascades from elsewhere, so their casters must all be there.
                bool receiverCulling = !cameraViews && m_sampledCascadesValid && m_view.projection.m[15] == 0.0f &&
                                       lists.shadowMode != Hephaestus::VisibilityMode::Off;
                const uint32_t cascades = static_cast<uint32_t>(cascadeCount());
                for (uint32_t c = 0; c < cascades && receiverCulling; ++c) {
                    receiverCulling = SameMatrix(m_sampledCascadeVP[c], m_shadowCascadeVP[c]) &&
                                      m_sampledCascadeSplits[c] == m_shadowCascadeSplits[c + 1];
                }
                const float tileTexels = static_cast<float>(m_directionalShadow.resolution / 2);
                for (uint32_t c = 0; c < cascades; ++c) {
                    auto& query = lists.shadowQueries.emplace_back();
                    query.frustum = Frustum::FromViewProjection(Mat4::Identity(), m_shadowCascadeVP[c]);
                    query.out = &lists.cascades[c];
                    if (receiverCulling) {
                        const float* splits = m_shadowCascadeSplits;
                        const float previousStart = c <= 1 ? 0.0f : splits[c - 1];
                        // Fast shadows have no cross-fade band.
                        const float band = m_features.fastShadows ? 0.0f : 0.1f * (splits[c] - previousStart);
                        const float nearDepth = c == 0 ? 0.0f : splits[c] - band;
                        // Filter taps reach 24 Poisson-scaled texels (under 30); the receiver's normal offset is at
                        // most two texels plus the light's normal bias. 32 texels covers both with room for rounding;
                        // the fast filter's gathers stay within 2.
                        const float texelWorld = 2.0f * m_shadowCascadeRadius[c] / tileTexels;
                        const float margin = (m_features.fastShadows ? 6.0f : 34.0f) * texelWorld + m_shadowNormalBias;
                        Hephaestus::AddCascadeReceiverPlanes(query.frustum, m_view.view, m_view.projection,
                                                             nearDepth, splits[c + 1], m_shadowLightDirection, margin);
                    }
                    ShadowViewStats& view = m_shadowViewStats.emplace_back();
                    view.kind = ShadowViewStats::Kind::Cascade;
                    view.index = c;
                }
                lists.hasDirectionalShadow = true;
            }
            if (localShadows) {
                lists.localShadows.resize(m_localShadowDraws.size()); // sized once: queries point into it
                for (size_t j = 0; j < m_localShadowDraws.size(); ++j) {
                    const LocalShadowJob& job = m_localShadowJobs[m_localShadowDraws[j]];
                    auto& query = lists.shadowQueries.emplace_back();
                    query.frustum = Frustum::FromViewProjection(Mat4::Identity(), job.viewProj);
                    query.range = {job.lightPos, job.range};
                    query.hasRange = true;
                    query.out = &lists.localShadows[j];
                    ShadowViewStats& view = m_shadowViewStats.emplace_back();
                    view.kind = job.face < 0 ? ShadowViewStats::Kind::Spot : ShadowViewStats::Kind::PointFace;
                    view.index = job.face < 0 ? 0u : static_cast<uint32_t>(job.face);
                    view.tile = job.tile;
                }
                lists.hasLocalShadows = true;
            }

            // Each view queries its own light volume; the main camera's visibility is never used here.
            const size_t viewCount = lists.shadowQueries.size();
            if (lists.shadowViewSets.size() < viewCount) lists.shadowViewSets.resize(viewCount);
            auto viewStart = queryStart;
            for (size_t v = 0; v < viewCount; ++v) {
                const auto& query = lists.shadowQueries[v];
                const Hephaestus::VisibilityQueryStats stats = Hephaestus::QueryShadowCasters(
                    *scene, query.frustum, query.hasRange ? &query.range : nullptr, lists.shadowMode,
                    lists.shadowViewSets[v]);
                const auto now = Clock::now();
                ShadowViewStats& view = m_shadowViewStats[v];
                view.fallbackRecords = stats.fallback;
                view.boxesTested = stats.boxesTested;
                view.queryMs = std::chrono::duration<float, std::milli>(now - viewStart).count();
                viewStart = now;
                lists.shadowFallback = std::max(lists.shadowFallback, stats.fallback);
                lists.shadowQueryMs += view.queryMs;
            }

            // Draw items only for casters some view kept, grouped once for every view's batches.
            const auto collectStart = Clock::now();
            collectShadowCasters(*scene, config);
            lists.shadowBatcher.Group(lists.shadowCasters, &lists.materialOrder);
            lists.shadowCollectMs = std::chrono::duration<float, std::milli>(Clock::now() - collectStart).count();

            for (size_t v = 0; v < viewCount; ++v) {
                const auto batchStart = Clock::now();
                BatchRange& out = *lists.shadowQueries[v].out;
                out.first = static_cast<uint32_t>(lists.batches.size());
                const Hephaestus::DrawBatchStats stats = lists.shadowBatcher.BuildVisible(
                    lists.shadowCasters, lists.shadowViewSets[v], instancing, lists.stream, lists.batches);
                out.count = static_cast<uint32_t>(lists.batches.size()) - out.first;
                ShadowViewStats& view = m_shadowViewStats[v];
                view.eligibleRecords = lists.shadowCasterRecords;
                view.keptRecords = stats.rows; // a record's items are adjacent in shadowCasters
                view.submittedInstances = stats.items;
                view.batches = stats.batches;
                for (uint32_t i = out.first; i < out.first + out.count; ++i) {
                    const Hephaestus::DrawBatch& batch = lists.batches[i];
                    view.triangles += static_cast<uint64_t>(batch.key.indexCount / 3) * batch.instanceCount;
                }
                view.batchMs = std::chrono::duration<float, std::milli>(Clock::now() - batchStart).count();
                lists.shadowInstances += view.submittedInstances;
                lists.shadowBatches += view.batches;
                lists.shadowEligible += view.eligibleRecords;
                lists.shadowKept += view.keptRecords;
                lists.shadowTriangles += view.triangles;
                lists.shadowBatchMs += view.batchMs;
            }
            lists.shadowViews = static_cast<uint32_t>(viewCount);
            // Each drawn tile remembers its casters; the sets are the last ones, after the cascades'.
            for (size_t j = 0; j < m_localShadowDraws.size(); ++j) {
                const LocalShadowJob& job = m_localShadowJobs[m_localShadowDraws[j]];
                m_shadowTiles.Drawn(job.tile, job.viewProj, {job.lightPos, job.range},
                                    lists.shadowViewSets[viewCount - m_localShadowDraws.size() + j]);
            }
        }

        // ── Probe GI sun map: static geometry under the world transform ──
        if (m_probeGI.Active() && m_probeGI.HasSunMap()) {
            for (const RenderObject* object : scene->Objects()) {
                if (!object->ProbeStatic()) continue;
                // Rows hold the draw matrix; the sun map uses the entity transform (they differ only for lifted meshes).
                const uint32_t row =
                    SameMatrix(object->world, object->model) ? object->id.index : transientRow(object->world, object->entityId);
                for (size_t meshHandle : object->meshParts) {
                    if (meshHandle >= m_meshes.Entries().size()) continue;
                    const MeshGPU& mesh = m_meshes.Entries()[meshHandle];
                    if (mesh.skinned || mesh.indexCount == 0 || mesh.vertexBuffer.buffer == VK_NULL_HANDLE) continue;
                    Hephaestus::DrawItem item;
                    item.key.pipeline = HandleKey(m_directionalShadow.pipeline);
                    item.key.vertexBuffer = HandleKey(mesh.vertexBuffer.buffer);
                    item.key.indexBuffer = HandleKey(mesh.indexBuffer.buffer);
                    item.key.indexCount = mesh.indexCount;
                    item.row = row;
                    lists.items.push_back(item);
                }
            }
            batchItems(lists.probeSun);
            lists.hasProbeSun = true;
        }

        // ── ID pass (editor picking), only for a pending pick ──
        if (config.isEditorMode && m_idPicker.initialized && m_idPicker.pickCopyRequested) {
            for (const RenderObject* object : scene->Objects()) {
                if (!MeshIncludedInIdPick(*object, config)) continue;
                if (!object->Has(kRenderHasMesh)) continue;
                if (mainViewCulls(*object)) continue; // the ID image uses the main camera's matrices
                const bool backfaceCulling = object->Has(kRenderBackfaceCulling);
                for (size_t handle : object->meshParts) {
                    if (handle >= m_meshes.Entries().size()) continue;
                    const MeshGPU& mesh = m_meshes.Entries()[handle];
                    if (mesh.indexCount == 0 || mesh.vertexBuffer.buffer == VK_NULL_HANDLE ||
                        mesh.indexBuffer.buffer == VK_NULL_HANDLE) continue;
                    const VkDescriptorSet boneSet = resolveSkinnedBoneSet(*object, mesh);
                    const bool skinned = mesh.skinned && boneSet != VK_NULL_HANDLE &&
                                         m_skinned.idPipeline != VK_NULL_HANDLE;
                    const VkPipeline pipeline = skinned
                        ? (backfaceCulling ? m_skinned.idPipelineBackface : m_skinned.idPipeline)
                        : (backfaceCulling ? m_idPicker.pipelineBackface : m_idPicker.pipeline);
                    if (pipeline == VK_NULL_HANDLE) continue;
                    Hephaestus::DrawItem item;
                    item.key.pipeline = HandleKey(pipeline);
                    item.key.vertexBuffer = HandleKey(mesh.vertexBuffer.buffer);
                    item.key.indexBuffer = HandleKey(mesh.indexBuffer.buffer);
                    item.key.indexCount = mesh.indexCount;
                    item.key.resourceSet = skinned ? HandleKey(boneSet) : 0;
                    item.row = object->id.index;
                    lists.items.push_back(item);
                }
            }
            const size_t cameraMeshHandle = m_meshes.GetMeshHandle(kEditorCameraMeshKey);
            if (cameraMeshHandle < m_meshes.Entries().size() && m_meshes.Entries()[cameraMeshHandle].indexCount > 0 &&
                m_idPicker.pipeline != VK_NULL_HANDLE) {
                const MeshGPU& mesh = m_meshes.Entries()[cameraMeshHandle];
                for (const auto& [handle, model] : EditorCameraMeshes(*scene, config)) {
                    if (ContainsEntityId(config.editorLockedEntities, handle)) continue;
                    Hephaestus::DrawItem item;
                    item.key.pipeline = HandleKey(m_idPicker.pipeline);
                    item.key.vertexBuffer = HandleKey(mesh.vertexBuffer.buffer);
                    item.key.indexBuffer = HandleKey(mesh.indexBuffer.buffer);
                    item.key.indexCount = mesh.indexCount;
                    item.row = transientRow(model, handle);
                    lists.items.push_back(item);
                }
            }
            batchItems(lists.id);
            lists.hasId = true;
        }

        // ── Outline mask: selected meshes, and hidden ones the editor still outlines ──
        if (config.isEditorMode && config.renderOutlines && m_outlineRenderer.initialized) {
            // Selecting a parent (a prefab instance root) outlines the meshes under it too.
            auto isSelected = [&](entt::entity entity) {
                for (int depth = 0; entity != entt::null && depth < 256; ++depth) {
                    const uint32_t id = static_cast<uint32_t>(entity);
                    if (id == config.selectedEntity || ContainsEntityId(config.selectedEntities, id)) return true;
                    entity = scene->ParentOf(entity);
                }
                return false;
            };
            const bool selection = config.selectedEntity != UINT32_MAX || !config.selectedEntities.empty();
            auto addOutline = [&](const MeshGPU& mesh, uint32_t row, uint32_t offset, uint32_t count, uint32_t material,
                                  VkDescriptorSet bones) {
                if (count == 0 || mesh.vertexBuffer.buffer == VK_NULL_HANDLE ||
                    mesh.indexBuffer.buffer == VK_NULL_HANDLE) return;
                Hephaestus::DrawItem item;
                item.key.pipeline = HandleKey(bones ? m_skinned.outlineMaskPipeline : m_outlineRenderer.maskPipeline);
                item.key.material = material;
                item.key.vertexBuffer = HandleKey(mesh.vertexBuffer.buffer);
                item.key.indexBuffer = HandleKey(mesh.indexBuffer.buffer);
                item.key.indexOffset = offset;
                item.key.indexCount = count;
                item.key.resourceSet = bones ? HandleKey(bones) : 0;
                item.row = row;
                lists.items.push_back(item);
            };
            for (const RenderObject* object : scene->Objects()) {
                if (!object->Has(kRenderHasMesh)) continue;
                const bool selected = selection && object->Has(kRenderVisible) &&
                                      isSelected(static_cast<entt::entity>(object->entityId));
                if (!selected && !MeshAllowsHiddenEditorOutline(*object, config)) continue;
                if (!IsEditorEntityVisible(object->entityId, config) || mainViewCulls(*object)) continue;
                for (size_t handle : object->meshParts) {
                    if (handle >= m_meshes.Entries().size()) continue;
                    const MeshGPU& mesh = m_meshes.Entries()[handle];
                    if (mesh.skinned) {
                        const VkDescriptorSet bones = resolveSkinnedBoneSet(*object, mesh);
                        if (bones && m_skinned.outlineMaskPipeline) {
                            addOutline(mesh, object->id.index, 0, mesh.indexCount, 0, bones);
                        }
                        continue;
                    }
                    // Cutouts stay cut out: a masked material's albedo alpha is tested.
                    auto cutout = [&](int slot) {
                        const uint32_t entry = resolvedMaterial(*scene, *object, slot).entry;
                        return entryBlendMode(entry) == StandardBlendMode(MaterialCoverage::Masked) ? entry : 0u;
                    };
                    if (mesh.submeshes.empty()) {
                        addOutline(mesh, object->id.index, 0, mesh.indexCount, cutout(0), VK_NULL_HANDLE);
                    }
                    for (const auto& submesh : mesh.submeshes) {
                        addOutline(mesh, object->id.index, submesh.indexOffset, submesh.indexCount,
                                   cutout(submesh.materialSlot), VK_NULL_HANDLE);
                    }
                }
            }
            const size_t cameraMeshHandle = m_meshes.GetMeshHandle(kEditorCameraMeshKey);
            if (selection && cameraMeshHandle < m_meshes.Entries().size()) {
                const MeshGPU& mesh = m_meshes.Entries()[cameraMeshHandle];
                for (const auto& [handle, model] : EditorCameraMeshes(*scene, config)) {
                    if (!isSelected(static_cast<entt::entity>(handle))) continue;
                    addOutline(mesh, transientRow(model, handle), 0, mesh.indexCount, 0, VK_NULL_HANDLE);
                }
            }
            batchItems(lists.outline);
        }
    }
    for (uint32_t entry : m_previousTransientEntries) m_materialRegistry.Release(entry);
    m_previousTransientEntries.clear();
    lists.buildMs = std::chrono::duration<float, std::milli>(Clock::now() - buildStart).count();
    uploadDrawLists(scene, imageIndex);
}

void EngineFrameRenderer::uploadDrawLists(const RenderScene* scene, uint32_t imageIndex)
{
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    FrameDrawLists& lists = m_drawLists;
    InstanceBuffers& buffers = m_instanceBuffers[imageIndex];
    const uint32_t rowCount = lists.transientBase + static_cast<uint32_t>(lists.transientRows.size());
    const uint32_t streamCount = static_cast<uint32_t>(lists.stream.size());
    const uint32_t materialCount = m_materialRegistry.Capacity();
    const uint32_t parameterCount = m_parameterBlocks.Capacity();
    if (rowCount > buffers.rowCapacity || streamCount > buffers.streamCapacity ||
        materialCount > buffers.materialCapacity || parameterCount > buffers.parameterCapacity) {
        // This image's previous frame has finished and its set is not bound yet, so growing is safe here.
        const bool grown = growInstanceBuffers(imageIndex, rowCount, streamCount, materialCount, parameterCount);
        writeInstanceDescriptors(imageIndex);
        if (!grown) {
            std::cerr << "[EngineFrameRenderer] Instance buffers could not grow (rows " << rowCount << "/"
                      << buffers.rowCapacity << ", stream " << streamCount << "/" << buffers.streamCapacity
                      << ", materials " << materialCount << "/" << buffers.materialCapacity << ")\n";
        }
    }
    if (rowCount > buffers.rowCapacity || streamCount > buffers.streamCapacity) {
        // Rows or stream entries would be read out of bounds: draw no scene geometry this frame, and say so.
        lists.streamOverflow = streamCount;
        m_shadowTiles.Clear(); // drawn without them
        lists.main = lists.probeSun = lists.id = lists.outline = BatchRange{};
        forEachCameraView([&](const CameraViewRequest&, CameraViewTarget&) {
            lists.main = BatchRange{};
            lists.translucent.clear();
        });
        lists.cascades.fill(BatchRange{});
        for (BatchRange& range : lists.localShadows) range = BatchRange{};
        lists.translucent.clear();
        lists.batches.clear();
        lists.uploadMs = std::chrono::duration<float, std::milli>(Clock::now() - start).count();
        return;
    }

    // Rows: a record's row is rewritten only when it changed since this image's copy last wrote it.
    auto* rows = static_cast<Hephaestus::RenderInstanceRow*>(buffers.rowsMapped);
    uint64_t written = 0;
    if (scene) {
        for (const RenderObject* object : scene->Objects()) {
            if (!buffers.tracker.NeedsWrite(*object)) continue;
            rows[object->id.index] = Hephaestus::MakeInstanceRow(object->model, object->entityId);
            buffers.tracker.MarkWritten(*object);
            ++written;
        }
    }
    if (!lists.transientRows.empty()) {
        std::memcpy(rows + lists.transientBase, lists.transientRows.data(),
                    lists.transientRows.size() * sizeof(Hephaestus::RenderInstanceRow));
        buffers.tracker.Invalidate(lists.transientBase, rowCount);
        written += lists.transientRows.size();
    }
    if (written > 0) {
        vmaFlushAllocation(m_device->allocator, buffers.rows.allocation, 0,
                           VkDeviceSize(rowCount) * sizeof(Hephaestus::RenderInstanceRow));
    }
    if (streamCount > 0) {
        std::memcpy(buffers.streamMapped, lists.stream.data(), streamCount * sizeof(uint32_t));
        vmaFlushAllocation(m_device->allocator, buffers.stream.allocation, 0, VkDeviceSize(streamCount) * sizeof(uint32_t));
    }

    // Material table: registry entries changed since this image's table last synchronized; everything live when the
    // table is new. Other images' tables catch up when their turn comes.
    const auto materialStart = Clock::now();
    const uint32_t materialLimit = std::min(materialCount, buffers.materialCapacity);
    auto* materialBase = static_cast<uint8_t*>(buffers.materialsMapped);
    uint32_t materialWrites = 0, firstWritten = UINT32_MAX, lastWritten = 0;
    auto writeMaterial = [&](uint32_t id) {
        if (id >= materialLimit || !m_materialRegistry.IsLive(id)) return;
        std::memcpy(materialBase + VkDeviceSize(id) * m_materialStride, m_materialRegistry.Data(id), sizeof(MaterialUBO));
        ++materialWrites;
        firstWritten = std::min(firstWritten, id);
        lastWritten = std::max(lastWritten, id);
        if (!m_materialDebugLogged && m_materialDebugDrawCount < 10 && id > 0) {
            const auto* ubo = reinterpret_cast<const MaterialUBO*>(m_materialRegistry.Data(id));
            std::cout << "[MaterialDebug] entry=" << id << " albedo=(" << ubo->albedo.x << "," << ubo->albedo.y << ","
                      << ubo->albedo.z << ") albedoTex=" << ubo->albedoTextureIndex
                      << " useAlbedoTex=" << ubo->useAlbedoTexture << "\n";
            m_materialDebugDrawCount++;
        }
    };
    const uint32_t* changed = nullptr;
    size_t changedCount = 0;
    const bool incremental =
        buffers.materialsWritten && m_materialRegistry.ChangedSince(buffers.materialCursor, changed, changedCount);
    if (incremental) {
        for (size_t i = 0; i < changedCount; ++i) writeMaterial(changed[i]);
    } else {
        for (uint32_t id = 0; id < materialLimit; ++id) writeMaterial(id);
    }
    buffers.materialCursor = m_materialRegistry.ChangeCursor();
    buffers.materialsWritten = true;
    uint64_t keepFrom = buffers.materialCursor;
    for (const InstanceBuffers& other : m_instanceBuffers) {
        if (other.materialsWritten) keepFrom = std::min(keepFrom, other.materialCursor);
    }
    m_materialRegistry.TrimChanges(keepFrom);
    m_materialDebugLogged = m_materialDebugLogged || materialWrites > 1;
    if (materialWrites > 0) {
        vmaFlushAllocation(m_device->allocator, m_materialBuffers[imageIndex].allocation,
                           VkDeviceSize(firstWritten) * m_materialStride,
                           VkDeviceSize(lastWritten - firstWritten + 1) * m_materialStride);
    }
    m_materialFrame.entriesUploaded = materialWrites;
    m_materialFrame.uploadBytes = uint64_t(materialWrites) * m_materialStride;
    m_materialFrame.fullUpload = !incremental;

    // Graph parameter blocks, the same way: blocks given values since this copy last synchronized, or every live one.
    using ParameterValue = Hephaestus::RenderParameterBlocks::Value;
    auto* parameterBase = static_cast<ParameterValue*>(buffers.parametersMapped);
    const uint32_t parameterLimit = std::min(parameterCount, buffers.parameterCapacity);
    uint32_t blockWrites = 0, valueWrites = 0, firstValue = UINT32_MAX, endValue = 0;
    auto writeBlock = [&](uint32_t base, uint32_t count) {
        if (count == 0 || base + count > parameterLimit) return;
        std::memcpy(parameterBase + base, m_parameterBlocks.Data() + base, count * sizeof(ParameterValue));
        ++blockWrites;
        valueWrites += count;
        firstValue = std::min(firstValue, base);
        endValue = std::max(endValue, base + count);
    };
    const uint32_t* changedBlocks = nullptr;
    size_t changedBlockCount = 0;
    if (parameterBase && buffers.parametersWritten &&
        m_parameterBlocks.ChangedSince(buffers.parameterCursor, changedBlocks, changedBlockCount)) {
        for (size_t i = 0; i < changedBlockCount; ++i) {
            writeBlock(changedBlocks[i], m_parameterBlocks.BlockSize(changedBlocks[i]));
        }
    } else if (parameterBase) {
        writeBlock(0, parameterLimit); // the zero block and every live or freed block: one copy
        blockWrites = m_parameterBlocks.LiveBlocks();
    }
    buffers.parameterCursor = m_parameterBlocks.ChangeCursor();
    buffers.parametersWritten = parameterBase != nullptr;
    uint64_t keepParametersFrom = buffers.parameterCursor;
    for (const InstanceBuffers& other : m_instanceBuffers) {
        if (other.parametersWritten) keepParametersFrom = std::min(keepParametersFrom, other.parameterCursor);
    }
    m_parameterBlocks.TrimChanges(keepParametersFrom);
    if (valueWrites > 0) {
        vmaFlushAllocation(m_device->allocator, buffers.parameters.allocation,
                           VkDeviceSize(firstValue) * sizeof(ParameterValue),
                           VkDeviceSize(endValue - firstValue) * sizeof(ParameterValue));
    }
    m_materialFrame.parameterBlocksUploaded = blockWrites;
    m_materialFrame.parameterUploadBytes = uint64_t(valueWrites) * sizeof(ParameterValue);
    m_materialFrame.syncMs = std::chrono::duration<float, std::milli>(Clock::now() - materialStart).count();

    lists.rowsWritten = written;
    lists.uploadBytes = written * sizeof(Hephaestus::RenderInstanceRow) + uint64_t(streamCount) * sizeof(uint32_t) +
                        uint64_t(materialWrites) * m_materialStride + m_materialFrame.parameterUploadBytes;
    Hephaestus::CountUpload(lists.uploadBytes);
    lists.uploadMs = std::chrono::duration<float, std::milli>(Clock::now() - start).count();
}

std::array<VkViewport, 3> EngineFrameRenderer::layerViewports(VkExtent2D scene) const
{
    // In play, view models own the nearest slice of the depth range and draw-over-world meshes the next one, so
    // world geometry never covers either and the player's own body never covers the arms and weapon.
    constexpr float kViewModelDepthEnd = 0.025f;
    constexpr float kOverWorldDepthEnd = 0.05f;
    std::array<VkViewport, 3> layers;
    layers.fill({0.0f, 0.0f, static_cast<float>(scene.width), static_cast<float>(scene.height), 0.0f, 1.0f});
    if (m_drawLists.viewModelRebase) {
        layers[kWorldLayer].minDepth = kOverWorldDepthEnd;
        layers[kOverWorldLayer].minDepth = kViewModelDepthEnd;
        layers[kOverWorldLayer].maxDepth = kOverWorldDepthEnd;
        layers[kViewModelLayer].maxDepth = kViewModelDepthEnd;
    }
    return layers;
}

void EngineFrameRenderer::recordMainPass(VkCommandBuffer cmd, uint32_t imageIndex, 
                                          const RenderScene* scene, const FrameRenderConfig& config)
{
    const bool cameraView = m_outerSwapchain != nullptr;
    if (!cameraView) {
        syncRenderTargets();
        serviceScreenshots();
    }
    VkClearValue clearValues[3];
    clearValues[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    clearValues[1].depthStencil = {1.0f, 0};
    clearValues[2].color = {{DisplayToSceneLinear(config.clearColorR),
                             DisplayToSceneLinear(config.clearColorG),
                             DisplayToSceneLinear(config.clearColorB), 1.0f}};
    
    VkRenderPassBeginInfo renderPassInfo{};
    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    m_toneMap.bloomThisFrame = bloomEnabled(scene);
    // The tone map samples the bloom image when there is one, so it must leave UNDEFINED even in scenes without bloom.
    if (m_bloom.image && !m_bloom.layoutReady) {
        VkImageMemoryBarrier toGeneral{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toGeneral.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        toGeneral.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        toGeneral.srcQueueFamilyIndex = toGeneral.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toGeneral.image = m_bloom.image;
        toGeneral.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, static_cast<uint32_t>(m_bloom.mipSizes.size()), 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
                             0, nullptr, 1, &toGeneral);
        m_bloom.layoutReady = true;
    }
    renderPassInfo.renderPass = splitsScenePass() ? m_swapchain->sceneOnlyRenderPass : m_swapchain->renderPass;
    renderPassInfo.framebuffer = m_swapchain->framebuffers[imageIndex];
    renderPassInfo.renderArea.offset = {0, 0};
    renderPassInfo.renderArea.extent = m_swapchain->extent;
    renderPassInfo.clearValueCount = 3;
    renderPassInfo.pClearValues = clearValues;
    
    vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    
    // Set dynamic viewport/scissor
    const VkExtent2D sceneExtent = SceneExtent(); // the top left of the targets when the render scale is below 1
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(sceneExtent.width), static_cast<float>(sceneExtent.height),
                              0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, sceneExtent};
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    const std::optional<Mat4>& viewModelRebase = m_drawLists.viewModelRebase;  // computed by prepareDrawLists
    const std::array<VkViewport, 3> layerViewports = this->layerViewports(sceneExtent);
    int boundDepthLayer = kWorldLayer;
    vkCmdSetViewport(cmd, 0, 1, &layerViewports[kWorldLayer]);

    // ── Skybox / Environment background ──────────────────────────────
    if (config.renderSkybox && m_skybox.initialized && scene) {
        const EnvironmentComponent* envComp = scene->Environment();
        
        if (envComp) {
            Skybox::SkyboxPushConstants pc;
            
            if (envComp->type == EnvironmentComponent::BackgroundType::HDRI &&
                !envComp->hdriPath.empty()) {
                
                
                if (m_skybox.hasHDRI) {
                    pc.intensity = envComp->hdriIntensity;
                    pc.useSolidColor = 0;
                } else {
                    // Fallback to solid color if HDRI failed to load
                    pc.solidColorR = envComp->solidColor.x;
                    pc.solidColorG = envComp->solidColor.y;
                    pc.solidColorB = envComp->solidColor.z;
                    pc.useSolidColor = 1;
                    pc.intensity = 1.0f;
                }
            } else {
                // SolidColor mode
                pc.solidColorR = envComp->solidColor.x;
                pc.solidColorG = envComp->solidColor.y;
                pc.solidColorB = envComp->solidColor.z;
                pc.useSolidColor = 1;
                pc.intensity = 1.0f;
            }
            
            m_skybox.UpdateDescriptorSet(imageIndex, m_uniformBuffers[imageIndex].buffer, m_device->device);
            m_skybox.Draw(cmd, imageIndex, pc);
        }
    }
    // ── End Skybox ───────────────────────────────────────────────────
    
    // Bind pipeline dynamically per-object (backface culling toggle)
    VkPipeline currentPipeline = VK_NULL_HANDLE;
    
    // Render scene meshes if we have a scene
    static std::string lastSceneName;
    bool debugPrint = false;
    if (scene) {
        const std::string& sceneName = scene->SceneName();
        if (sceneName != lastSceneName) {
            debugPrint = true;
            lastSceneName = sceneName;
            m_materialDebugLogged = false;
            m_materialDebugDrawCount = 0;
        }
    }
    
    if (scene && !m_meshes.Entries().empty()) {
        const FrameDrawLists& lists = m_drawLists;
        int drawnCount = 0;
        VkBuffer currentVertexBuffer = VK_NULL_HANDLE;
        VkBuffer currentIndexBuffer = VK_NULL_HANDLE;
        VkPipelineLayout probeSetLayout = VK_NULL_HANDLE;  // layout the probe set was last bound with
        VkPipelineLayout boundLayout = VK_NULL_HANDLE;     // layout set 0 was last bound with
        uint32_t boundMaterial = UINT32_MAX;
        VkDescriptorSet boundBones = VK_NULL_HANDLE;
        VkPipelineLayout pushedLayout = VK_NULL_HANDLE;
        int pushedLayer = -1;
        const uint32_t materialCapacity = m_instanceBuffers[imageIndex].materialCapacity;
        const Mat4 identity = Mat4::Identity();

        // State for one draw, set only where it changes: pipeline, probe set, depth slice, layer transform and the
        // material's dynamic offset (with the bone palette for skinned draws).
        auto bindDraw = [&](VkPipeline pipeline, VkPipelineLayout layout, int layer, uint32_t material,
                            VkDescriptorSet bones) {
            if (pipeline != currentPipeline) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
                Hephaestus::CountPipelineBind();
                currentPipeline = pipeline;
            }
            if (layout != probeSetLayout) {
                // Set 2 layouts differ in set 1 between the two pipelines, so switching disturbs it.
                const VkDescriptorSet probeSet = m_probeGI.DrawSet(imageIndex);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 2, 1, &probeSet, 0, nullptr);
                Hephaestus::CountDescriptorBind();
                probeSetLayout = layout;
            }
            if (layer != boundDepthLayer) {
                vkCmdSetViewport(cmd, 0, 1, &layerViewports[layer]);
                boundDepthLayer = layer;
            }
            if (layout != pushedLayout || layer != pushedLayer) {
                const Mat4& transform = layer == kViewModelLayer && viewModelRebase ? *viewModelRebase : identity;
                vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(Mat4), transform.m);
                pushedLayout = layout;
                pushedLayer = layer;
            }
            if (layout != boundLayout || material != boundMaterial || bones != boundBones) {
                uint32_t entry = material;
                if (entry >= materialCapacity) {
                    // The table could not grow (reported by uploadDrawLists): draw with the default, and count it.
                    ++m_drawLists.materialOverflow;
                    entry = 0;
                }
                const uint32_t dynOffset = static_cast<uint32_t>(VkDeviceSize(entry) * m_materialStride);
                const VkDescriptorSet sets[] = {m_descriptorSets[imageIndex], bones};
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, bones ? 2 : 1, sets, 1,
                                        &dynOffset);
                Hephaestus::CountDescriptorBind();
                boundLayout = layout;
                boundMaterial = material;
                boundBones = bones;
            }
        };
        auto bindMesh = [&](VkBuffer vertexBuffer, VkBuffer indexBuffer) {
            if (vertexBuffer != currentVertexBuffer) {
                VkDeviceSize vbOffset = 0;
                vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &vbOffset);
                currentVertexBuffer = vertexBuffer;
            }
            if (indexBuffer != currentIndexBuffer) {
                vkCmdBindIndexBuffer(cmd, indexBuffer, 0, VK_INDEX_TYPE_UINT32);
                currentIndexBuffer = indexBuffer;
            }
        };

        // Opaque and masked surfaces: one instanced draw per batch (prepareDrawLists).
        for (uint32_t i = lists.main.first; i < lists.main.first + lists.main.count; ++i) {
            const Hephaestus::DrawBatch& batch = lists.batches[i];
            const VkDescriptorSet bones = KeyHandle<VkDescriptorSet>(batch.key.resourceSet);
            bindDraw(KeyHandle<VkPipeline>(batch.key.pipeline), bones ? m_skinned.pipelineLayout : m_pipeline->layout,
                     static_cast<int>(batch.key.layer), batch.key.material, bones);
            bindMesh(KeyHandle<VkBuffer>(batch.key.vertexBuffer), KeyHandle<VkBuffer>(batch.key.indexBuffer));
            Hephaestus::CountIndexedDraw(batch.key.indexCount, batch.instanceCount);
            vkCmdDrawIndexed(cmd, batch.key.indexCount, batch.instanceCount, batch.key.indexOffset, 0,
                             batch.firstInstance);
            ++drawnCount;
        }

        // Translucent surfaces, far to near, each its own draw.
        for (const TranslucentDraw& draw : lists.translucent) {
            VkPipeline translucentPipeline =
                m_pipeline->GetTranslucentPipeline(draw.blendMode);
            if (const SurfacePipelines* own = materialShaderPipelines(draw.materialId, "translucent")) {
                translucentPipeline = own->Translucent(draw.blendMode);
            }
            bindDraw(translucentPipeline, m_pipeline->layout, draw.depthLayer, draw.materialIndex, VK_NULL_HANDLE);
            bindMesh(draw.mesh->vertexBuffer.buffer, draw.mesh->indexBuffer.buffer);
            Hephaestus::CountIndexedDraw(draw.indexCount, 1);
            vkCmdDrawIndexed(cmd, draw.indexCount, 1, draw.indexOffset, 0, draw.instance);
            ++drawnCount;
        }

        if (!m_materialDebugLogged && drawnCount > 0) {
            m_materialDebugLogged = true;
        }
        if (debugPrint) {
            std::cout << "[EngineFrameRenderer] Drew " << drawnCount << " draws ("
                      << lists.mainStats.items + lists.translucent.size() << " instances), skipped " << lists.skipped
                      << " entities, " << m_materialRegistry.LiveCount() << " materials\n";
        }

        m_lastFrameStats.drawCalls       = drawnCount;
        m_lastFrameStats.meshesDrawn     = drawnCount;
        m_lastFrameStats.entitiesSkipped = lists.skipped;
    } else {
        m_lastFrameStats = {};
        if (debugPrint) {
            std::cout << "[EngineFrameRenderer] No scene or empty mesh library: scene=" << (void*)scene 
                      << " meshLibrary.size=" << m_meshes.Entries().size() << "\n";
        }
    }
    
    if (viewModelRebase) {
        vkCmdSetViewport(cmd, 0, 1, &viewport);
    }
    if (config.isEditorMode && !config.isPlaying && m_probeGI.Active()) {
        m_probeGI.RecordDebug(cmd, imageIndex, m_descriptorSets[imageIndex]);
    }
    if (config.isEditorMode && config.renderGIProbes) {
        m_probeGI.RecordCascadeDebug(cmd, imageIndex, m_descriptorSets[imageIndex]);
    }
    if (!cameraView) m_gpuTimer.Mark(cmd, GpuPass::MainScene);
    recordToneMap(cmd, scene, imageIndex); // sets the full viewport for itself and the overlays

    // Render editor grid (after opaque meshes, before transparent) — not in play/pause or shipped game
    if (config.isEditorMode && config.renderGrid && !config.isPlaying) {
        recordGrid(cmd, imageIndex, config);
    }
    if (config.isEditorMode && !config.isPlaying) {
        recordDebugOverlay(cmd, imageIndex, config);
    }
    
    // Render billboard icons for lights and other editor icons (before outlines/gizmo)  
    if (config.isEditorMode && config.renderBillboards && !config.isPlaying) {
        recordBillboards(cmd, imageIndex, scene);
    }

    // Render directional light direction gizmos (editor only)
    if (config.isEditorMode && !config.isPlaying) {
        recordLightGizmos(cmd, imageIndex, scene, config);
    }

    // Render selection outlines and hidden-object outlines (editor mode)
    if (config.isEditorMode && config.renderOutlines) {
        recordOutlines(cmd);
    }
    
    // Render gizmo on selected entity
    if (config.isEditorMode && config.renderGizmo && m_gizmoInitialized && 
        m_gizmoTargetEntity != UINT32_MAX) {
        m_gizmo.Render(cmd, m_descriptorSets[imageIndex]);
    }

    if (cameraView) {
        vkCmdEndRenderPass(cmd);
        return;
    }

    // Runtime HUI overlay (drawn after the 3D scene and editor overlays, so the
    // UI appears on top; depth test/write are disabled by the UI pipeline).
    recordHUIOverlay(cmd, imageIndex);

    // Frames for the camera views copied over this frame once the pass ends (recordCameraViewOverlays).
    if (m_swapchain->supportsCopyInto) {
        for (const CameraViewRequest& view : m_cameraViewRequests) {
            if (!view.overlay) continue;
            constexpr int32_t kFrame = 1;
            VkClearAttachment clear{};
            clear.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            clear.colorAttachment = 0;
            clear.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
            const int32_t x0 = std::max(view.overlayX - kFrame, 0);
            const int32_t y0 = std::max(view.overlayY - kFrame, 0);
            const int32_t x1 = std::min(view.overlayX + static_cast<int32_t>(view.width) + kFrame,
                                        static_cast<int32_t>(m_swapchain->extent.width));
            const int32_t y1 = std::min(view.overlayY + static_cast<int32_t>(view.height) + kFrame,
                                        static_cast<int32_t>(m_swapchain->extent.height));
            if (x1 <= x0 || y1 <= y0) continue;
            VkClearRect rect{};
            rect.rect = {{x0, y0}, {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}};
            rect.layerCount = 1;
            vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
        }
    }
    m_gpuTimer.Mark(cmd, GpuPass::Overlays);

    vkCmdEndRenderPass(cmd);
    recordRenderTargets(cmd, imageIndex);
}

void EngineFrameRenderer::recordBillboards(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene)
{
    if (!m_billboardPipeline.initialized || !scene) return;

    bool anyDrawn = false;

    for (const RenderEditorIcon& icon : scene->EditorIcons()) {
        auto& iconSets = m_editorIconSets[static_cast<size_t>(icon.icon)];
        if (iconSets.size() <= imageIndex) continue;
        VkDescriptorSet* dsPtr = &iconSets[imageIndex];

        if (!anyDrawn) {
            // Bind the billboard pipeline once
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_billboardPipeline.pipeline);

            VkViewport vp{};
            vp.width  = static_cast<float>(m_swapchain->extent.width);
            vp.height = static_cast<float>(m_swapchain->extent.height);
            vp.minDepth = 0.0f;
            vp.maxDepth = 1.0f;
            VkRect2D sc{{0, 0}, m_swapchain->extent};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &sc);
            anyDrawn = true;
        }

        // Bind descriptor set for this icon type
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                m_billboardPipeline.layout, 0, 1, dsPtr, 0, nullptr);

        // The entity's world translation
        struct {
            float x, y, z, size;
            float r, g, b, a;
        } pc;
        pc.x    = icon.position.x;
        pc.y    = icon.position.y;
        pc.z    = icon.position.z;
        pc.size = kLightIconHalfExtent;

        // A light's icon takes its hue at full brightness, lifted towards white so dim colours stay legible.
        const Vec3& color = icon.lightColor;
        const float peak = icon.hasLight ? std::max({color.x, color.y, color.z}) : 0.0f;
        const Vec3 hue = peak > 1e-4f ? vscale(color, 1.0f / peak) : Vec3(1.0f, 1.0f, 1.0f);
        pc.r = 0.3f + 0.7f * hue.x;
        pc.g = 0.3f + 0.7f * hue.y;
        pc.b = 0.3f + 0.7f * hue.z;
        pc.a = 1.0f;

        vkCmdPushConstants(cmd, m_billboardPipeline.layout,
                           VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(pc), &pc);

        // Draw a quad (4 verts, triangle strip, generated in vertex shader)
        Hephaestus::CountDraw();
        vkCmdDraw(cmd, 4, 1, 0, 0);
    }
}

bool EngineFrameRenderer::recordOutlineMask(VkCommandBuffer cmd, uint32_t imageIndex)
{
    OutlineRenderer& outline = m_outlineRenderer;
    if (m_drawLists.outline.count == 0 || !createOutlineMask()) return false;
    const VkExtent2D extent = m_swapchain->extent;
    VkClearValue clear{};
    clear.depthStencil = {1.0f, 0};
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = outline.maskPass;
    begin.framebuffer = outline.maskFramebuffer;
    begin.renderArea.extent = extent;
    begin.clearValueCount = 1;
    begin.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height),
                              0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    drawShadowBatches(cmd, imageIndex, Mat4::Multiply(m_view.projection, m_view.view), m_drawLists.outline);
    vkCmdEndRenderPass(cmd);
    m_gpuTimer.Mark(cmd, GpuPass::OutlineMask);
    return true;
}

void EngineFrameRenderer::recordOutlines(VkCommandBuffer cmd)
{
    const OutlineRenderer& outline = m_outlineRenderer;
    if (!outline.maskReady) return;
    const float* proj = m_view.projection.m;
    OutlineEdgePushConstants pc{{1.0f, 0.6f, 0.0f, 1.0f}, {proj[10], proj[14], proj[11], proj[15]}};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, outline.edgeLayout, 0, 1, &outline.edgeSet, 0,
                            nullptr);
    for (VkPipeline pipeline : {outline.edgeVisiblePipeline, outline.edgeHiddenPipeline}) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdPushConstants(cmd, outline.edgeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        Hephaestus::CountDraw();
        vkCmdDraw(cmd, 3, 1, 0, 0);
        pc.color[3] = 0.35f; // the hidden pipeline draws the part behind other geometry
    }
}

// ============================================================================
// Gizmo Integration (Editor-only)
// ============================================================================


bool EngineFrameRenderer::createGizmoResources()
{
    if (!m_device || !m_swapchain || !m_pipeline) return false;
    
    try {
        m_gizmo.Init(m_device->device, m_swapchain->renderPass, m_swapchain->extent,
                     m_pipeline->descriptorSetLayout, m_device->allocator);
        m_gizmoInitialized = true;
        std::cout << "[EngineFrameRenderer] Gizmo initialized\n";
        return true;
    } catch (const std::exception& e) {
        std::cerr << "[EngineFrameRenderer] Failed to initialize gizmo: " << e.what() << "\n";
        return false;
    }
}

void EngineFrameRenderer::cleanupGizmoResources()
{
    if (m_gizmoInitialized && m_device) {
        m_gizmo.Cleanup(m_device->device, m_device->allocator);
        m_gizmoInitialized = false;
    }
}

bool EngineFrameRenderer::createLightGizmoResources()
{
    if (!m_device || !m_swapchain || !m_pipeline) return false;

    try {
        m_lightGizmo.Init(m_device->device, m_swapchain->renderPass, m_swapchain->extent,
                          m_pipeline->descriptorSetLayout, m_device->allocator);
        m_lightGizmoInitialized = true;
        std::cout << "[EngineFrameRenderer] Light gizmo initialized\n";
        return true;
    } catch (const std::exception& e) {
        std::cerr << "[EngineFrameRenderer] Failed to initialize light gizmo: " << e.what() << "\n";
        return false;
    }
}

void EngineFrameRenderer::cleanupLightGizmoResources()
{
    if (m_lightGizmoInitialized && m_device) {
        m_lightGizmo.Cleanup(m_device->device, m_device->allocator);
        m_lightGizmoInitialized = false;
    }
}

void EngineFrameRenderer::recordLightGizmos(VkCommandBuffer cmd, uint32_t imageIndex,
                                             const RenderScene* scene, const FrameRenderConfig& config)
{
    if (!m_lightGizmoInitialized || !scene) return;

    for (const RenderLight& renderLight : scene->Lights()) {
        if (!renderLight.hasTransform || renderLight.light.type != LightType::Directional) continue;

        bool isSelected = (renderLight.entityId == config.selectedEntity);
        bool isHovered  = false; // Could wire up hover detection later

        m_lightGizmo.Draw(cmd, m_descriptorSets[imageIndex],
                          renderLight.world, m_view.view, m_view.projection,
                          m_view.position, isSelected, isHovered);
    }
}

void EngineFrameRenderer::UpdateGizmoState(uint32_t selectedEntity, const Mat4& transform,
                                            const Mat4& viewMatrix, const Mat4& projMatrix,
                                            const Vec3& cameraPos, int mode, int space)
{
    if (!m_gizmoInitialized) return;
    
    m_gizmoTargetEntity = selectedEntity;
    m_gizmoTargetTransform = transform;
    m_gizmoViewMatrix = viewMatrix;
    m_gizmoProjectionMatrix = projMatrix;
    m_gizmoCameraPos = cameraPos;
    
    if (selectedEntity != UINT32_MAX) {
        VulkanGizmo::Mode gizmoMode = VulkanGizmo::Mode::Translate;
        switch (mode) {
            case 1: gizmoMode = VulkanGizmo::Mode::Translate; break;
            case 2: gizmoMode = VulkanGizmo::Mode::Rotate; break;
            case 3: gizmoMode = VulkanGizmo::Mode::Scale; break;
        }
        
        VulkanGizmo::Space gizmoSpace = (space == 0) ? VulkanGizmo::Space::World : VulkanGizmo::Space::Local;
        
        m_gizmo.UpdateState(transform, viewMatrix, projMatrix, cameraPos, gizmoMode, gizmoSpace);
    }
}

bool EngineFrameRenderer::CheckGizmoHover(float screenX, float screenY, const Mat4& viewMatrix, 
                                          const Mat4& projMatrix, int& outAxis)
{
    if (!m_gizmoInitialized || m_gizmoTargetEntity == UINT32_MAX) {
        outAxis = -1;
        return false;
    }
    
    // Create ray from screen position
    float x = (2.0f * screenX) / m_swapchain->extent.width - 1.0f;
    float y = (2.0f * screenY) / m_swapchain->extent.height - 1.0f;
    
    Mat4 invProj = Mat4::Invert(projMatrix);
    Mat4 invView = Mat4::Invert(viewMatrix);
    
    Vec3 rayNearNDC(x, y, 0.0f);
    Vec3 rayFarNDC(x, y, 1.0f);
    
    Vec3 rayNearView = Mat4::TransformPoint(invProj, rayNearNDC);
    Vec3 rayFarView = Mat4::TransformPoint(invProj, rayFarNDC);
    
    Vec3 rayNearWorld = Mat4::TransformPoint(invView, rayNearView);
    Vec3 rayFarWorld = Mat4::TransformPoint(invView, rayFarView);
    
    Vec3 rayDir = vnorm(vsub(rayFarWorld, rayNearWorld));
    
    Ray ray(rayNearWorld, rayDir);
    outAxis = m_gizmo.CheckHover(ray);
    m_gizmo.SetHoveredAxis(outAxis);
    
    return outAxis >= 0;
}


// ============================================================================
// Private: Cleanup
// ============================================================================

void EngineFrameRenderer::cleanupDebugOverlayResources()
{
    if (m_debugOverlay.pipeline) {
        vkDestroyPipeline(m_device->device, m_debugOverlay.pipeline, nullptr);
        m_debugOverlay.pipeline = VK_NULL_HANDLE;
    }
    if (m_debugOverlay.pipelineLayout) {
        vkDestroyPipelineLayout(m_device->device, m_debugOverlay.pipelineLayout, nullptr);
        m_debugOverlay.pipelineLayout = VK_NULL_HANDLE;
    }
    for (int frame = 0; frame < MAX_FRAMES_IN_FLIGHT; ++frame) {
        m_debugOverlay.vertexBuffers[frame].Destroy(m_device->allocator);
        m_debugOverlay.vertexCapacity[frame] = 0;
    }
    m_debugOverlay.initialized = false;
    m_debugOverlay.vertexCount = 0;
}

void EngineFrameRenderer::cleanupSwapchainResources()
{
    if (!m_device || !m_device->device) return;

    cleanupSkinnedGraphicsPipelines();
    destroyMaskedShadowPipeline();
    destroyRenderTargetPipeline();
    destroyMaterialShaderPipelines();
    destroyCameraViews();
    cleanupToneMapResources();
    m_probeGI.DestroySwapchainResources();

    cleanupBillboardResources();
    cleanupGizmoResources();
    cleanupLightGizmoResources();
    cleanupIdPickerResources();
    cleanupOutlineResources();
    m_editorGrid.Cleanup(m_device->device);
    cleanupDebugOverlayResources();

    // Destroy swapchain-dependent HUI overlay resources (pipeline + per-image
    // buffers); textures and font atlases survive.
    if (m_uiOverlay) {
        m_uiOverlay->OnSwapchainDestroyed();
    }

    if (m_descriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(m_device->device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
    }
    m_descriptorSets.clear();
    m_pendingTextureSlotUpdates.clear();

    for (auto& buffer : m_uniformBuffers) {
        buffer.Destroy(m_device->allocator);
    }
    for (auto& buffer : m_lightingBuffers) {
        buffer.Destroy(m_device->allocator);
    }
    destroyInstanceBuffers();
    for (auto& buffer : m_materialBuffers) {
        buffer.Destroy(m_device->allocator);
    }
    m_uniformBuffers.clear();
    m_lightingBuffers.clear();
    m_materialBuffers.clear();

    if (!m_commandBuffers.empty()) {
        vkFreeCommandBuffers(m_device->device, m_device->commandPool,
            static_cast<uint32_t>(m_commandBuffers.size()), m_commandBuffers.data());
        m_commandBuffers.clear();
    }

    for (auto semaphore : m_imageAvailableSemaphores) {
        vkDestroySemaphore(m_device->device, semaphore, nullptr);
    }
    for (auto semaphore : m_renderFinishedSemaphores) {
        vkDestroySemaphore(m_device->device, semaphore, nullptr);
    }
    for (auto fence : m_inFlightFences) {
        vkDestroyFence(m_device->device, fence, nullptr);
    }
    m_imageAvailableSemaphores.clear();
    m_renderFinishedSemaphores.clear();
    m_inFlightFences.clear();
    m_imagesInFlight.clear();

    if (m_pipeline) {
        m_pipeline->Cleanup();
        m_pipeline.reset();
    }
}

void EngineFrameRenderer::cleanupBillboardResources()
{
    if (!m_device || !m_device->device) return;

    if (m_billboardIdPipeline.pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(m_device->device, m_billboardIdPipeline.pipeline, nullptr);
        m_billboardIdPipeline.pipeline = VK_NULL_HANDLE;
    }
    if (m_billboardIdPipeline.layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(m_device->device, m_billboardIdPipeline.layout, nullptr);
        m_billboardIdPipeline.layout = VK_NULL_HANDLE;
    }
    m_billboardIdPipeline.initialized = false;

    if (m_billboardPipeline.pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(m_device->device, m_billboardPipeline.pipeline, nullptr);
        m_billboardPipeline.pipeline = VK_NULL_HANDLE;
    }
    if (m_billboardPipeline.layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(m_device->device, m_billboardPipeline.layout, nullptr);
        m_billboardPipeline.layout = VK_NULL_HANDLE;
    }
    if (m_billboardPipeline.descriptorLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(m_device->device, m_billboardPipeline.descriptorLayout, nullptr);
        m_billboardPipeline.descriptorLayout = VK_NULL_HANDLE;
    }
    if (m_billboardDescriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(m_device->device, m_billboardDescriptorPool, nullptr);
        m_billboardDescriptorPool = VK_NULL_HANDLE;
    }
    for (auto& sets : m_editorIconSets) {
        sets.clear();
    }
    // Icon textures do not depend on the swapchain; destroyAllResources releases them.
    m_billboardPipeline.initialized = false;
}

void EngineFrameRenderer::destroyAllResources()
{
    if (!m_device || !m_device->device) return;
    destroyCameraViews();
    destroyRenderTargetPipeline();

    // Cleanup command buffers
    if (!m_commandBuffers.empty()) {
        vkFreeCommandBuffers(m_device->device, m_device->commandPool,
            static_cast<uint32_t>(m_commandBuffers.size()), m_commandBuffers.data());
        m_commandBuffers.clear();
    }
    
    // Cleanup sync objects
    for (auto semaphore : m_imageAvailableSemaphores) {
        vkDestroySemaphore(m_device->device, semaphore, nullptr);
    }
    for (auto semaphore : m_renderFinishedSemaphores) {
        vkDestroySemaphore(m_device->device, semaphore, nullptr);
    }
    for (auto fence : m_inFlightFences) {
        vkDestroyFence(m_device->device, fence, nullptr);
    }
    m_imageAvailableSemaphores.clear();
    m_renderFinishedSemaphores.clear();
    m_inFlightFences.clear();
    m_imagesInFlight.clear();
    
    // Cleanup uniform buffers
    for (auto& buffer : m_uniformBuffers) {
        buffer.Destroy(m_device->allocator);
    }
    for (auto& buffer : m_lightingBuffers) {
        buffer.Destroy(m_device->allocator);
    }
    destroyInstanceBuffers();
    for (auto& buffer : m_materialBuffers) {
        buffer.Destroy(m_device->allocator);
    }
    m_uniformBuffers.clear();
    m_lightingBuffers.clear();
    m_materialBuffers.clear();
    
    // Cleanup dummy texture
    m_dummyTexture.Destroy(m_device->allocator, m_device->device);
    
    // Cleanup material texture slots
    for (auto& slot : m_materialTextureSlots) {
        if (slot.valid) {
            slot.texture.Destroy(m_device->allocator, m_device->device);
        }
    }
    m_materialTextureSlots.clear();
    m_materialTextureLookup.clear();
    for (auto& [id, retired] : m_retiredTextures) {
        retired.texture.Destroy(m_device->allocator, m_device->device);
    }
    m_retiredTextures.clear();
    m_pendingTextureSlotUpdates.clear();
    destroyMaterialShaderPipelines();
    m_materialShaderPrograms.clear();
    m_materialShaderOverrides.clear();
    m_frameMaterialOverrides.clear();
    m_appliedOverrideVersions.clear();
    m_graphPrograms.clear();
    m_materialAssets.Clear();
    m_materialPathChecks.clear();
    m_meshDefaultMaterials.clear();
    resetMaterialRegistry();
    
    // Cleanup descriptor pool
    if (m_descriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(m_device->device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
    }
    m_descriptorSets.clear();
    
    cleanupSkinnedResources();

    m_meshes.Shutdown();
    
    cleanupBillboardResources();
    for (auto& texture : m_editorIconTextures) {
        texture.Destroy(m_device->allocator, m_device->device);
    }

    // Cleanup editor grid
    m_editorGrid.Cleanup(m_device->device);
    cleanupDebugOverlayResources();

    // Cleanup skybox
    m_skybox.Cleanup(m_device->allocator, m_device->device);

    // Shutdown the runtime HUI overlay backend
    if (m_uiOverlay) {
        m_uiOverlay->Shutdown();
        m_uiOverlay.reset();
    }
    m_uiCommands = nullptr;
    m_uiCommandsSubmitted = false;
    
    // Cleanup outline renderer
    cleanupOutlineResources();
    
    // Cleanup ID picker
    cleanupIdPickerResources();
    
    // Cleanup gizmo
    cleanupGizmoResources();
    // Cleanup light direction gizmo
    cleanupLightGizmoResources();

    cleanupToneMapResources();

    destroyMaskedShadowPipeline();
    destroyShadowResources();
    m_targets = {};

    // Cleanup pipeline
    destroyMaterialShaderPipelines();
    if (m_pipeline) {
        m_pipeline->Cleanup();
        m_pipeline.reset();
    }
    m_temporal.Shutdown();
    m_motion.Shutdown();
    m_fsr.Shutdown();
    m_post.Shutdown();
    m_probeGI.Shutdown();  // after every pipeline layout that uses its set layouts
    m_gpuTimer.Shutdown();
    
    m_device = nullptr;
    m_swapchain = nullptr;
}

// ============================================================================
// Nested struct cleanup
// ============================================================================

void EngineFrameRenderer::BillboardPipeline::Cleanup()
{
    // Note: actual Vulkan destruction happens in destroyAllResources()
    // because we need the VkDevice handle, which this struct doesn't own.
    initialized = false;
}

bool EngineFrameRenderer::Skybox::LoadEnvironment(const std::string& path, const EnvironmentResources& resources,
                                                   VmaAllocator allocator, VkPhysicalDevice physDevice, VkCommandPool cmdPool,
                                                   VkQueue queue, VkDevice device)
{
    environmentTexture.Destroy(allocator, device);
    reflectionTexture.Destroy(allocator, device);
    const bool compressed = resources.Compressed();
    const bool sky = compressed
        ? environmentTexture.LoadPrepared(allocator, device, physDevice, cmdPool, queue, resources.compressedSky)
        : environmentTexture.LoadHalfLevels(allocator, device, physDevice, cmdPool, queue, resources.sky.data(),
                                            resources.sky.size(), resources.skyWidth, resources.skyHeight, 1);
    const bool reflection = sky && (compressed
        ? reflectionTexture.LoadPrepared(allocator, device, physDevice, cmdPool, queue, resources.compressedReflection)
        : reflectionTexture.LoadHalfLevels(allocator, device, physDevice, cmdPool, queue, resources.reflection.data(),
                                           resources.reflection.size(), resources.reflectionWidth,
                                           resources.reflectionHeight, resources.reflectionLevels));
    if (!sky || !reflection) {
        environmentTexture.Destroy(allocator, device);
        reflectionTexture.Destroy(allocator, device);
        environmentTexture.CreateSolidColor(allocator, device, physDevice, cmdPool, queue, 0xFFFFFFFF);
        reflectionTexture.CreateSolidColor(allocator, device, physDevice, cmdPool, queue, 0xFFFFFFFF);
        irradianceSH = {};
        hasHDRI = false;
        gpuBytes = 0;
        loadedHDRIPath.clear();
        std::cerr << "[Skybox] Failed to load the environment of " << path << "; falling back to a solid colour\n";
        return false;
    }
    irradianceSH = resources.irradiance;
    hasHDRI = true;
    gpuBytes = resources.GpuBytes();
    loadedHDRIPath = path;
    std::cout << "[Skybox] Loaded HDRI: " << path << " (sky " << resources.skyWidth << "x" << resources.skyHeight
              << ", reflections " << resources.reflectionWidth << "x" << resources.reflectionHeight << " with "
              << resources.reflectionLevels << " levels, " << (compressed ? "BC6H, " : "") << gpuBytes / (1024.0 * 1024.0)
              << " MB)\n";
    return true;
}

void EngineFrameRenderer::Skybox::UpdateDescriptorSet(uint32_t imageIndex, VkBuffer cameraUBO, VkDevice device)
{
    if (descriptorSets.empty()) return;
    imageIndex %= static_cast<uint32_t>(descriptorSets.size());

    VkDescriptorBufferInfo bufferInfo{};
    bufferInfo.buffer = cameraUBO;
    bufferInfo.offset = 0;
    bufferInfo.range = VK_WHOLE_SIZE;

    VkDescriptorImageInfo imageInfo{};
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    imageInfo.imageView = environmentTexture.imageView;
    imageInfo.sampler = environmentTexture.sampler;

    std::array<VkWriteDescriptorSet, 2> descriptorWrites{};

    descriptorWrites[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    descriptorWrites[0].dstSet = descriptorSets[imageIndex];
    descriptorWrites[0].dstBinding = 0;
    descriptorWrites[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    descriptorWrites[0].descriptorCount = 1;
    descriptorWrites[0].pBufferInfo = &bufferInfo;

    descriptorWrites[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    descriptorWrites[1].dstSet = descriptorSets[imageIndex];
    descriptorWrites[1].dstBinding = 1;
    descriptorWrites[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    descriptorWrites[1].descriptorCount = 1;
    descriptorWrites[1].pImageInfo = &imageInfo;

    vkUpdateDescriptorSets(device, static_cast<uint32_t>(descriptorWrites.size()),
                           descriptorWrites.data(), 0, nullptr);
}

void EngineFrameRenderer::Skybox::Draw(VkCommandBuffer cmd, uint32_t imageIndex,
                                        const SkyboxPushConstants& pc)
{
    if (!initialized || pipeline == VK_NULL_HANDLE) return;
    if (descriptorSets.empty()) return;

    imageIndex %= static_cast<uint32_t>(descriptorSets.size());

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

    // Push constants
    vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(SkyboxPushConstants), &pc);

    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &offset);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout,
                            0, 1, &descriptorSets[imageIndex], 0, nullptr);

    Hephaestus::CountDraw();
    vkCmdDraw(cmd, 36, 1, 0, 0); // 36 vertices for cube
}

void EngineFrameRenderer::Skybox::Cleanup(VmaAllocator allocator, VkDevice device)
{
    if (descriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        descriptorPool = VK_NULL_HANDLE;
    }
    descriptorSets.clear();

    if (pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, pipeline, nullptr);
        pipeline = VK_NULL_HANDLE;
    }
    if (pipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    if (descriptorLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, descriptorLayout, nullptr);
        descriptorLayout = VK_NULL_HANDLE;
    }
    if (vertexBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator, vertexBuffer, vertexAllocation);
        vertexBuffer = VK_NULL_HANDLE;
        vertexAllocation = VK_NULL_HANDLE;
    }

    environmentTexture.Destroy(allocator, device);
    reflectionTexture.Destroy(allocator, device);

    hasHDRI = false;
    initialized = false;
    loadedHDRIPath.clear();
    m_device = VK_NULL_HANDLE;
}

// --- Skybox internal helpers ---

static const float s_cubeVertices[] = {
    // Back face
    -1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f,
    -1.0f, -1.0f, -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f,
    // Front face
    -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f,  1.0f,  1.0f,
    -1.0f, -1.0f,  1.0f,  1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f,
    // Left face
    -1.0f,  1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f, -1.0f, -1.0f,
    -1.0f,  1.0f,  1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  1.0f,
    // Right face
     1.0f,  1.0f,  1.0f,  1.0f, -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,
     1.0f,  1.0f,  1.0f,  1.0f, -1.0f,  1.0f,  1.0f, -1.0f, -1.0f,
    // Bottom face
    -1.0f, -1.0f, -1.0f,  1.0f, -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,
    -1.0f, -1.0f, -1.0f,  1.0f, -1.0f,  1.0f, -1.0f, -1.0f,  1.0f,
    // Top face
    -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f, -1.0f,
    -1.0f,  1.0f, -1.0f, -1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f
};

void EngineFrameRenderer::Skybox::CreateCubeVertexBuffer(VmaAllocator allocator)
{
    VkDeviceSize bufferSize = sizeof(s_cubeVertices);

    VkBufferCreateInfo bufferInfo{};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = bufferSize;
    bufferInfo.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;

    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo, &vertexBuffer, &vertexAllocation, nullptr) != VK_SUCCESS) {
        std::cerr << "[Skybox] Failed to create cube vertex buffer\n";
        return;
    }

    void* data;
    vmaMapMemory(allocator, vertexAllocation, &data);
    memcpy(data, s_cubeVertices, bufferSize);
    vmaUnmapMemory(allocator, vertexAllocation);
}

void EngineFrameRenderer::Skybox::CreateDescriptorSetLayout(VkDevice device)
{
    std::array<VkDescriptorSetLayoutBinding, 2> bindings{};

    // Binding 0: UBO (view/proj matrices)
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

    // Binding 1: Environment texture
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
    layoutInfo.pBindings = bindings.data();

    if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &descriptorLayout) != VK_SUCCESS) {
        std::cerr << "[Skybox] Failed to create descriptor set layout\n";
    }
}

std::vector<char> EngineFrameRenderer::Skybox::ReadShaderFile(const std::string& name)
{
    const std::string candidates[] = {
        "shaders/" + name,
        "../shaders/" + name,
        "build/Release/shaders/" + name,
        "../build/Release/shaders/" + name
    };
    for (const auto& path : candidates) {
        std::ifstream file(path, std::ios::ate | std::ios::binary);
        if (!file.is_open()) continue;
        size_t fileSize = static_cast<size_t>(file.tellg());
        std::vector<char> buffer(fileSize);
        file.seekg(0);
        file.read(buffer.data(), fileSize);
        file.close();
        return buffer;
    }
    return {};
}

VkShaderModule EngineFrameRenderer::Skybox::CreateShaderModule(VkDevice device, const std::vector<char>& code)
{
    if (code.empty()) return VK_NULL_HANDLE;

    VkShaderModuleCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    createInfo.codeSize = code.size();
    createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());

    VkShaderModule shaderModule;
    if (Hephaestus::CreateShaderModuleCounted(device, &createInfo, nullptr, &shaderModule) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return shaderModule;
}

void EngineFrameRenderer::Skybox::CreatePipeline(VkDevice device, VkRenderPass renderPass, VkExtent2D extent)
{
    auto vertCode = ReadShaderFile("skybox.vert.spv");
    auto fragCode = ReadShaderFile("skybox.frag.spv");
    if (vertCode.empty() || fragCode.empty()) {
        std::cerr << "[Skybox] Failed to load skybox shaders\n";
        return;
    }

    VkShaderModule vertShader = CreateShaderModule(device, vertCode);
    VkShaderModule fragShader = CreateShaderModule(device, fragCode);
    if (vertShader == VK_NULL_HANDLE || fragShader == VK_NULL_HANDLE) {
        if (vertShader) vkDestroyShaderModule(device, vertShader, nullptr);
        if (fragShader) vkDestroyShaderModule(device, fragShader, nullptr);
        std::cerr << "[Skybox] Failed to create shader modules\n";
        return;
    }

    VkPipelineShaderStageCreateInfo shaderStages[2]{};
    shaderStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    shaderStages[0].module = vertShader;
    shaderStages[0].pName = "main";
    shaderStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    shaderStages[1].module = fragShader;
    shaderStages[1].pName = "main";

    // Vertex input: vec3 position
    VkVertexInputBindingDescription binding{};
    binding.binding = 0;
    binding.stride = 3 * sizeof(float);
    binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription attribute{};
    attribute.binding = 0;
    attribute.location = 0;
    attribute.format = VK_FORMAT_R32G32B32_SFLOAT;
    attribute.offset = 0;

    VkPipelineVertexInputStateCreateInfo vertexInputInfo{};
    vertexInputInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInputInfo.vertexBindingDescriptionCount = 1;
    vertexInputInfo.pVertexBindingDescriptions = &binding;
    vertexInputInfo.vertexAttributeDescriptionCount = 1;
    vertexInputInfo.pVertexAttributeDescriptions = &attribute;

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    std::array<VkDynamicState, 2> dynamicStates = {
        VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR
    };
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
    dynamicState.pDynamicStates = dynamicStates.data();

    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.lineWidth = 1.0f;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;

    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_FALSE;  // Don't write depth
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState colorBlendAttachment{};
    colorBlendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo colorBlending{};
    colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlending.attachmentCount = 1;
    colorBlending.pAttachments = &colorBlendAttachment;

    // Push constant range for fragment shader
    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(SkyboxPushConstants);

    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &descriptorLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushRange;

    if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS) {
        vkDestroyShaderModule(device, vertShader, nullptr);
        vkDestroyShaderModule(device, fragShader, nullptr);
        std::cerr << "[Skybox] Failed to create pipeline layout\n";
        return;
    }

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = shaderStages;
    pipelineInfo.pVertexInputState = &vertexInputInfo;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlending;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = pipelineLayout;
    pipelineInfo.renderPass = renderPass;
    pipelineInfo.subpass = 0;

    if (Hephaestus::CreateGraphicsPipelinesCounted(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline) != VK_SUCCESS) {
        std::cerr << "[Skybox] Failed to create pipeline\n";
    }

    vkDestroyShaderModule(device, vertShader, nullptr);
    vkDestroyShaderModule(device, fragShader, nullptr);
}

bool EngineFrameRenderer::Skybox::Init(VkDevice device, VkRenderPass renderPass, VkExtent2D extent,
                                        VmaAllocator allocator, VkPhysicalDevice physDevice,
                                        VkCommandPool cmdPool, VkQueue queue, uint32_t frameCount)
{
    if (initialized) return true;
    m_device = device;

    CreateCubeVertexBuffer(allocator);
    if (vertexBuffer == VK_NULL_HANDLE) return false;

    CreateDescriptorSetLayout(device);
    if (descriptorLayout == VK_NULL_HANDLE) return false;

    CreatePipeline(device, renderPass, extent);
    if (pipeline == VK_NULL_HANDLE) return false;

    // Create descriptor pool
    uint32_t count = std::max(frameCount, 1u);
    std::array<VkDescriptorPoolSize, 2> poolSizes{};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    poolSizes[0].descriptorCount = count;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSizes[1].descriptorCount = count;

    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
    poolInfo.pPoolSizes = poolSizes.data();
    poolInfo.maxSets = count;

    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptorPool) != VK_SUCCESS) {
        std::cerr << "[Skybox] Failed to create descriptor pool\n";
        return false;
    }

    descriptorSets.resize(count);
    std::vector<VkDescriptorSetLayout> layouts(count, descriptorLayout);
    VkDescriptorSetAllocateInfo allocInfoDS{};
    allocInfoDS.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfoDS.descriptorPool = descriptorPool;
    allocInfoDS.descriptorSetCount = count;
    allocInfoDS.pSetLayouts = layouts.data();

    if (vkAllocateDescriptorSets(device, &allocInfoDS, descriptorSets.data()) != VK_SUCCESS) {
        std::cerr << "[Skybox] Failed to allocate descriptor sets\n";
        return false;
    }

    // Create a fallback 1x1 white texture
    environmentTexture.CreateSolidColor(allocator, device, physDevice, cmdPool, queue, 0xFFFFFFFF);
    reflectionTexture.CreateSolidColor(allocator, device, physDevice, cmdPool, queue, 0xFFFFFFFF);

    initialized = true;
    std::cout << "[Skybox] Initialized in EngineFrameRenderer\n";
    return true;
}

void EngineFrameRenderer::Skybox::Recreate(VkDevice device, VkRenderPass renderPass, VkExtent2D extent)
{
    if (pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, pipeline, nullptr);
        pipeline = VK_NULL_HANDLE;
    }
    if (pipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    CreatePipeline(device, renderPass, extent);
}

bool EngineFrameRenderer::createSkyboxResources()
{
    if (!m_device || !m_swapchain) return false;

    uint32_t frameCount = static_cast<uint32_t>(m_swapchain->images.size());
    return m_skybox.Init(m_device->device, m_swapchain->renderPass, m_swapchain->extent,
                         m_device->allocator, m_device->physicalDevice,
                         m_device->commandPool, m_device->graphicsQueue, frameCount);
}

// ============================================================================
// Editor Grid Implementation
// ============================================================================

void EngineFrameRenderer::EditorGrid::Init(VkDevice device, VkRenderPass renderPass, 
                                            VkExtent2D extent, VkDescriptorSetLayout cameraDescLayout,
                                            VmaAllocator allocator)
{
    if (initialized) return;
    
    // Create pipeline layout with push constants
    VkPushConstantRange pushConstantRange{};
    pushConstantRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushConstantRange.offset = 0;
    pushConstantRange.size = sizeof(GridPushConstants);
    
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipelineLayoutInfo.setLayoutCount = 1;
    pipelineLayoutInfo.pSetLayouts = &cameraDescLayout;
    pipelineLayoutInfo.pushConstantRangeCount = 1;
    pipelineLayoutInfo.pPushConstantRanges = &pushConstantRange;
    
    if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS) {
        std::cerr << "[EditorGrid] Failed to create pipeline layout\n";
        return;
    }
    
    // Load shaders
    auto loadShader = [device](const std::string& name) -> VkShaderModule {
        const std::string candidates[] = {
            "shaders/" + name,
            "../shaders/" + name,
            "build/Release/shaders/" + name,
            "../build/Release/shaders/" + name
        };
        for (const auto& path : candidates) {
            std::ifstream file(path, std::ios::ate | std::ios::binary);
            if (!file.is_open()) continue;
            size_t fileSize = static_cast<size_t>(file.tellg());
            std::vector<char> code(fileSize);
            file.seekg(0);
            file.read(code.data(), fileSize);
            file.close();
            
            VkShaderModuleCreateInfo createInfo{};
            createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            createInfo.codeSize = code.size();
            createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
            
            VkShaderModule shaderModule;
            if (Hephaestus::CreateShaderModuleCounted(device, &createInfo, nullptr, &shaderModule) != VK_SUCCESS) {
                return VK_NULL_HANDLE;
            }
            return shaderModule;
        }
        return VK_NULL_HANDLE;
    };
    
    VkShaderModule vertShader = loadShader("grid.vert.spv");
    VkShaderModule fragShader = loadShader("grid.frag.spv");
    
    if (vertShader == VK_NULL_HANDLE || fragShader == VK_NULL_HANDLE) {
        std::cerr << "[EditorGrid] Failed to load grid shaders\n";
        if (vertShader) vkDestroyShaderModule(device, vertShader, nullptr);
        if (fragShader) vkDestroyShaderModule(device, fragShader, nullptr);
        return;
    }
    
    VkPipelineShaderStageCreateInfo shaderStages[2]{};
    shaderStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    shaderStages[0].module = vertShader;
    shaderStages[0].pName = "main";
    shaderStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    shaderStages[1].module = fragShader;
    shaderStages[1].pName = "main";
    
    // No vertex input - we generate fullscreen quad in shader
    VkPipelineVertexInputStateCreateInfo vertexInputInfo{};
    vertexInputInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInputInfo.vertexBindingDescriptionCount = 0;
    vertexInputInfo.vertexAttributeDescriptionCount = 0;
    
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    inputAssembly.primitiveRestartEnable = VK_FALSE;
    
    VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(extent.width);
    viewport.height = static_cast<float>(extent.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    
    VkRect2D scissor{};
    scissor.offset = {0, 0};
    scissor.extent = extent;
    
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.pViewports = &viewport;
    viewportState.scissorCount = 1;
    viewportState.pScissors = &scissor;
    
    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.lineWidth = 1.0f;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizer.depthBiasEnable = VK_FALSE;
    
    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.sampleShadingEnable = VK_FALSE;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    
    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;
    
    // Alpha blending
    VkPipelineColorBlendAttachmentState colorBlendAttachment{};
    colorBlendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    colorBlendAttachment.blendEnable = VK_TRUE;
    colorBlendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    colorBlendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    colorBlendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
    colorBlendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    colorBlendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    colorBlendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    
    VkPipelineColorBlendStateCreateInfo colorBlending{};
    colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlending.logicOpEnable = VK_FALSE;
    colorBlending.attachmentCount = 1;
    colorBlending.pAttachments = &colorBlendAttachment;
    
    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;
    
    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = shaderStages;
    pipelineInfo.pVertexInputState = &vertexInputInfo;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlending;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = pipelineLayout;
    pipelineInfo.renderPass = renderPass;
    pipelineInfo.subpass = VulkanSwapchain::kOverlaySubpass;
    
    if (Hephaestus::CreateGraphicsPipelinesCounted(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline) != VK_SUCCESS) {
        std::cerr << "[EditorGrid] Failed to create graphics pipeline\n";
        vkDestroyShaderModule(device, vertShader, nullptr);
        vkDestroyShaderModule(device, fragShader, nullptr);
        vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
        return;
    }
    
    vkDestroyShaderModule(device, vertShader, nullptr);
    vkDestroyShaderModule(device, fragShader, nullptr);
    
    initialized = true;
    std::cout << "[EditorGrid] Initialized successfully\n";
}

void EngineFrameRenderer::EditorGrid::Recreate(VkDevice device, VkRenderPass renderPass, 
                                                VkExtent2D extent, VkDescriptorSetLayout cameraDescLayout)
{
    Cleanup(device);
    // Re-init with new render pass/extent
    // Note: Init needs allocator which we don't have here, so this is limited
    // For now, just recreate the pipeline
}

void EngineFrameRenderer::EditorGrid::Draw(VkCommandBuffer cmd, VkDescriptorSet cameraDescSet, 
                                            const GridPushConstants& pc)
{
    if (!initialized || pipeline == VK_NULL_HANDLE) return;
    
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    uint32_t dynamicOffset = 0;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 
                            0, 1, &cameraDescSet, 1, &dynamicOffset);
    vkCmdPushConstants(cmd, pipelineLayout, 
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 
                       0, sizeof(GridPushConstants), &pc);
    
    // Draw fullscreen quad (6 vertices)
    Hephaestus::CountDraw();
    vkCmdDraw(cmd, 6, 1, 0, 0);
}

void EngineFrameRenderer::EditorGrid::Cleanup(VkDevice device)
{
    if (pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, pipeline, nullptr);
        pipeline = VK_NULL_HANDLE;
    }
    if (pipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        pipelineLayout = VK_NULL_HANDLE;
    }
    if (descriptorLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, descriptorLayout, nullptr);
        descriptorLayout = VK_NULL_HANDLE;
    }
    if (descriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        descriptorPool = VK_NULL_HANDLE;
    }
    descriptorSets.clear();
    initialized = false;
}

void EngineFrameRenderer::recordGrid(VkCommandBuffer cmd, uint32_t imageIndex, 
                                      const FrameRenderConfig& config)
{
    if (!m_editorGrid.initialized || !config.renderGrid || !config.isEditorMode || config.isPlaying) return;
    
    EditorGrid::GridPushConstants pc;
    pc.gridSize = 10.0f;     // Major grid lines every 10 units
    pc.cellSize = 1.0f;      // Minor grid lines every 1 unit
    pc.fadeDistance = 100.0f; // Fade out at 100 units
    pc.lineWidth = 1.0f;
    
    // Grid uses same camera descriptor set as main pipeline
    m_editorGrid.Draw(cmd, m_descriptorSets[imageIndex], pc);
}

bool EngineFrameRenderer::createGridResources()
{
    if (!m_device || !m_swapchain) return false;
    
    // Get camera descriptor set layout from main pipeline
    VkDescriptorSetLayout cameraDescLayout = m_pipeline ? m_pipeline->descriptorSetLayout : VK_NULL_HANDLE;
    if (cameraDescLayout == VK_NULL_HANDLE) {
        std::cerr << "[EngineFrameRenderer] Cannot create grid - no camera descriptor layout\n";
        return false;
    }
    
    m_editorGrid.Init(m_device->device, m_swapchain->renderPass, m_swapchain->extent,
                      cameraDescLayout, m_device->allocator);
    
    return m_editorGrid.initialized;
}

bool EngineFrameRenderer::createToneMapResources()
{
    VkDevice device = m_device->device;

    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device, &sampler, nullptr, &m_toneMap.sampler) != VK_SUCCESS) {
        return false;
    }
    if (m_targets.bloom && !createBloomResources()) {
        cleanupToneMapResources();
        return false;
    }

    VkDescriptorSetLayoutBinding bindings[3]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[2] = bindings[1];
    bindings[2].binding = 2;
    VkDescriptorSetLayoutCreateInfo layoutCI{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutCI.bindingCount = 3;
    layoutCI.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &layoutCI, nullptr, &m_toneMap.setLayout) != VK_SUCCESS) {
        cleanupToneMapResources();
        return false;
    }

    constexpr uint32_t kToneMapSets = 5; // the scene, two temporal results, the upscaled picture, the lens's
    VkDescriptorPoolSize poolSizes[2] = {{VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, kToneMapSets},
                                         {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * kToneMapSets}};
    VkDescriptorPoolCreateInfo poolCI{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolCI.maxSets = kToneMapSets;
    poolCI.poolSizeCount = 2;
    poolCI.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(device, &poolCI, nullptr, &m_toneMap.descriptorPool) != VK_SUCCESS) {
        cleanupToneMapResources();
        return false;
    }

    VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocInfo.descriptorPool = m_toneMap.descriptorPool;
    allocInfo.descriptorSetCount = kToneMapSets;
    VkDescriptorSetLayout setLayouts[kToneMapSets];
    std::fill(std::begin(setLayouts), std::end(setLayouts), m_toneMap.setLayout);
    allocInfo.pSetLayouts = setLayouts;
    VkDescriptorSet sets[kToneMapSets] = {};
    if (vkAllocateDescriptorSets(device, &allocInfo, sets) != VK_SUCCESS) {
        cleanupToneMapResources();
        return false;
    }
    m_toneMap.descriptorSet = sets[0];
    m_toneMap.historySets[0] = sets[1];
    m_toneMap.historySets[1] = sets[2];
    m_toneMap.upscaledSet = sets[3];
    m_toneMap.lensSet = sets[4];

    VkDescriptorImageInfo hdrInfo{};
    hdrInfo.imageView = m_swapchain->hdrImageView;
    hdrInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = m_toneMap.descriptorSet;
    write.dstBinding = 0;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    write.pImageInfo = &hdrInfo;
    VkDescriptorImageInfo sceneInfo{m_toneMap.sampler, m_swapchain->hdrImageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet sceneWrite = write;
    sceneWrite.dstBinding = 2;
    sceneWrite.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    sceneWrite.pImageInfo = &sceneInfo;
    const VkWriteDescriptorSet writes[2] = {write, sceneWrite};
    vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    writeBloomDescriptor();
    updatePictureResources();

    VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ToneMapPush)};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &m_toneMap.setLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(device, &plci, nullptr, &m_toneMap.pipelineLayout) != VK_SUCCESS) {
        cleanupToneMapResources();
        return false;
    }

    VkShaderModule vert = LoadSpvModule(device, "tonemap.vert.spv");
    VkShaderModule frag = LoadSpvModule(device, "tonemap.frag.spv");
    if (!vert || !frag) {
        std::cerr << "[EngineFrameRenderer] Missing tonemap.vert.spv or tonemap.frag.spv\n";
        if (vert) vkDestroyShaderModule(device, vert, nullptr);
        if (frag) vkDestroyShaderModule(device, frag, nullptr);
        cleanupToneMapResources();
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vpState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vpState.viewportCount = 1;
    vpState.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = VK_FALSE;
    ds.depthWriteEnable = VK_FALSE;
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &cba;
    VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynState.dynamicStateCount = 2;
    dynState.pDynamicStates = dynStates;

    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pci.stageCount = 2;
    pci.pStages = stages;
    pci.pVertexInputState = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vpState;
    pci.pRasterizationState = &raster;
    pci.pMultisampleState = &ms;
    pci.pDepthStencilState = &ds;
    pci.pColorBlendState = &blend;
    pci.pDynamicState = &dynState;
    pci.layout = m_toneMap.pipelineLayout;
    pci.renderPass = m_swapchain->renderPass;
    pci.subpass = VulkanSwapchain::kOverlaySubpass;

    const VkResult result =
        Hephaestus::CreateGraphicsPipelinesCounted(device, VK_NULL_HANDLE, 1, &pci, nullptr, &m_toneMap.pipeline);
    vkDestroyShaderModule(device, vert, nullptr);
    vkDestroyShaderModule(device, frag, nullptr);
    if (result != VK_SUCCESS) {
        cleanupToneMapResources();
        return false;
    }
    return true;
}

void EngineFrameRenderer::cleanupToneMapResources()
{
    VkDevice device = m_device->device;
    DestroyPipeline(device, m_toneMap.pipeline);
    if (m_toneMap.pipelineLayout) {
        vkDestroyPipelineLayout(device, m_toneMap.pipelineLayout, nullptr);
        m_toneMap.pipelineLayout = VK_NULL_HANDLE;
    }
    if (m_toneMap.descriptorPool) {
        vkDestroyDescriptorPool(device, m_toneMap.descriptorPool, nullptr);
        m_toneMap.descriptorPool = VK_NULL_HANDLE;
    }
    m_toneMap.descriptorSet = VK_NULL_HANDLE;
    m_toneMap.historySets[0] = m_toneMap.historySets[1] = VK_NULL_HANDLE;
    m_toneMap.upscaledSet = m_toneMap.lensSet = VK_NULL_HANDLE;
    releasePictureResources();
    if (m_toneMap.setLayout) {
        vkDestroyDescriptorSetLayout(device, m_toneMap.setLayout, nullptr);
        m_toneMap.setLayout = VK_NULL_HANDLE;
    }
    if (m_toneMap.sampler) {
        vkDestroySampler(device, m_toneMap.sampler, nullptr);
        m_toneMap.sampler = VK_NULL_HANDLE;
    }
    cleanupBloomResources();
}

void EngineFrameRenderer::writeBloomDescriptor()
{
    const bool bloom = m_bloom.image != VK_NULL_HANDLE;
    const VkDescriptorImageInfo info{m_toneMap.sampler, bloom ? m_bloom.mipViews[0] : m_dummyTexture.imageView,
                                     bloom ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    for (VkDescriptorSet set : {m_toneMap.descriptorSet, m_toneMap.historySets[0], m_toneMap.historySets[1],
                                m_toneMap.upscaledSet, m_toneMap.lensSet}) {
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.dstBinding = 1;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(m_device->device, 1, &write, 0, nullptr);
    }
}

bool EngineFrameRenderer::createBloomResources()
{
    VkDevice device = m_device->device;
    m_bloom.mipSizes.clear();
    VkExtent2D size{std::max(1u, m_swapchain->extent.width / 2), std::max(1u, m_swapchain->extent.height / 2)};
    while (m_bloom.mipSizes.size() < kBloomMaxMips && (m_bloom.mipSizes.empty() || (size.width >= 4 && size.height >= 4))) {
        m_bloom.mipSizes.push_back(size);
        size = {std::max(1u, size.width / 2), std::max(1u, size.height / 2)};
    }
    const uint32_t mips = static_cast<uint32_t>(m_bloom.mipSizes.size());

    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    image.extent = {m_bloom.mipSizes[0].width, m_bloom.mipSizes[0].height, 1};
    image.mipLevels = mips;
    image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_OPTIMAL;
    image.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    alloc.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT; // exactly its size: a shared block would be up to three times that
    if (vmaCreateImage(m_device->allocator, &image, &alloc, &m_bloom.image, &m_bloom.allocation, nullptr) != VK_SUCCESS) {
        return false;
    }
    m_bloom.layoutReady = false;
    for (uint32_t mip = 0; mip < mips; ++mip) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = m_bloom.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, 1};
        VkImageView handle = VK_NULL_HANDLE;
        if (vkCreateImageView(device, &view, nullptr, &handle) != VK_SUCCESS) {
            cleanupBloomResources();
            return false;
        }
        m_bloom.mipViews.push_back(handle);
    }

    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device, &sampler, nullptr, &m_bloom.sampler) != VK_SUCCESS) {
        cleanupBloomResources();
        return false;
    }

    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    bindings[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo layoutCI{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutCI.bindingCount = 2;
    layoutCI.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &layoutCI, nullptr, &m_bloom.setLayout) != VK_SUCCESS) {
        cleanupBloomResources();
        return false;
    }

    const uint32_t steps = 2 * mips - 1;
    VkDescriptorPoolSize poolSizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, steps},
                                         {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, steps}};
    VkDescriptorPoolCreateInfo poolCI{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolCI.maxSets = steps;
    poolCI.poolSizeCount = 2;
    poolCI.pPoolSizes = poolSizes;
    if (vkCreateDescriptorPool(device, &poolCI, nullptr, &m_bloom.descriptorPool) != VK_SUCCESS) {
        cleanupBloomResources();
        return false;
    }
    std::vector<VkDescriptorSetLayout> layouts(steps, m_bloom.setLayout);
    m_bloom.sets.resize(steps);
    VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocInfo.descriptorPool = m_bloom.descriptorPool;
    allocInfo.descriptorSetCount = steps;
    allocInfo.pSetLayouts = layouts.data();
    if (vkAllocateDescriptorSets(device, &allocInfo, m_bloom.sets.data()) != VK_SUCCESS) {
        cleanupBloomResources();
        return false;
    }
    // Step 0 reads the HDR scene into mip 0; steps 1..mips-1 halve; the rest add each mip back into the one above.
    auto writeStep = [&](uint32_t step, VkImageView source, VkImageLayout sourceLayout, uint32_t targetMip) {
        VkDescriptorImageInfo sourceInfo{m_bloom.sampler, source, sourceLayout};
        VkDescriptorImageInfo targetInfo{VK_NULL_HANDLE, m_bloom.mipViews[targetMip], VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[2]{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_bloom.sets[step], 0, 0, 1,
                     VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &sourceInfo, nullptr, nullptr};
        writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, m_bloom.sets[step], 1, 0, 1,
                     VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &targetInfo, nullptr, nullptr};
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    };
    writeStep(0, m_swapchain->hdrImageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0);
    for (uint32_t mip = 1; mip < mips; ++mip) {
        writeStep(mip, m_bloom.mipViews[mip - 1], VK_IMAGE_LAYOUT_GENERAL, mip);
    }
    for (uint32_t i = 0; i + 1 < mips; ++i) {
        const uint32_t target = mips - 2 - i;
        writeStep(mips + i, m_bloom.mipViews[target + 1], VK_IMAGE_LAYOUT_GENERAL, target);
    }

    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(BloomPush)};
    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &m_bloom.setLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(device, &plci, nullptr, &m_bloom.pipelineLayout) != VK_SUCCESS) {
        cleanupBloomResources();
        return false;
    }
    VkShaderModule module = LoadSpvModule(device, "bloom.comp.spv");
    if (!module) {
        std::cerr << "[EngineFrameRenderer] Missing bloom.comp.spv\n";
        cleanupBloomResources();
        return false;
    }
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                  module, "main", nullptr};
    info.layout = m_bloom.pipelineLayout;
    const VkResult result = Hephaestus::CreateComputePipelinesCounted(device, VK_NULL_HANDLE, 1, &info, nullptr, &m_bloom.pipeline);
    vkDestroyShaderModule(device, module, nullptr);
    if (result != VK_SUCCESS) {
        cleanupBloomResources();
        return false;
    }
    return true;
}

void EngineFrameRenderer::cleanupBloomResources()
{
    VkDevice device = m_device->device;
    if (m_bloom.pipeline) {
        vkDestroyPipeline(device, m_bloom.pipeline, nullptr);
        m_bloom.pipeline = VK_NULL_HANDLE;
    }
    if (m_bloom.pipelineLayout) {
        vkDestroyPipelineLayout(device, m_bloom.pipelineLayout, nullptr);
        m_bloom.pipelineLayout = VK_NULL_HANDLE;
    }
    if (m_bloom.descriptorPool) {
        vkDestroyDescriptorPool(device, m_bloom.descriptorPool, nullptr);
        m_bloom.descriptorPool = VK_NULL_HANDLE;
    }
    m_bloom.sets.clear();
    if (m_bloom.setLayout) {
        vkDestroyDescriptorSetLayout(device, m_bloom.setLayout, nullptr);
        m_bloom.setLayout = VK_NULL_HANDLE;
    }
    if (m_bloom.sampler) {
        vkDestroySampler(device, m_bloom.sampler, nullptr);
        m_bloom.sampler = VK_NULL_HANDLE;
    }
    for (VkImageView view : m_bloom.mipViews) {
        vkDestroyImageView(device, view, nullptr);
    }
    m_bloom.mipViews.clear();
    m_bloom.mipSizes.clear();
    if (m_bloom.image) {
        vmaDestroyImage(m_device->allocator, m_bloom.image, m_bloom.allocation);
        m_bloom.image = VK_NULL_HANDLE;
        m_bloom.allocation = VK_NULL_HANDLE;
    }
    m_bloom.layoutReady = false;
}

bool EngineFrameRenderer::bloomEnabled(const RenderScene* scene)
{
    if (!m_quality.bloom || !m_bloom.pipeline || !m_swapchain->sceneOnlyRenderPass || !scene) {
        return false;
    }
    const EnvironmentComponent* env = scene->Environment();
    return env && env->post.bloomIntensity > 0.0f;
}

void EngineFrameRenderer::recordBloom(VkCommandBuffer cmd, const EnvironmentComponent::PostProcess& post)
{
    const uint32_t mips = static_cast<uint32_t>(m_bloom.mipSizes.size());
    const VkImageSubresourceRange allMips{VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};

    // The scene's HDR writes, and the previous frame's tone-map reads of the bloom image, finish first.
    VkImageMemoryBarrier toGeneral{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    toGeneral.srcAccessMask = 0;
    toGeneral.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    toGeneral.oldLayout = m_bloom.layoutReady ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
    toGeneral.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    toGeneral.srcQueueFamilyIndex = toGeneral.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toGeneral.image = m_bloom.image;
    toGeneral.subresourceRange = allMips;
    VkMemoryBarrier sceneWritten{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    sceneWritten.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    sceneWritten.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &sceneWritten, 0, nullptr, 1, &toGeneral);
    m_bloom.layoutReady = true;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloom.pipeline);
    const float threshold = std::max(post.bloomThreshold, 0.0f);
    const VkExtent2D sceneExtent = SceneExtent();
    const float sceneScaleX = static_cast<float>(sceneExtent.width) / static_cast<float>(m_swapchain->extent.width);
    const float sceneScaleY = static_cast<float>(sceneExtent.height) / static_cast<float>(m_swapchain->extent.height);
    auto dispatch = [&](uint32_t step, VkExtent2D source, uint32_t targetMip, uint32_t mode) {
        BloomPush push{};
        push.sourceTexel[0] = 1.0f / static_cast<float>(source.width);
        push.sourceTexel[1] = 1.0f / static_cast<float>(source.height);
        push.threshold = threshold;
        push.knee = std::max(threshold * 0.5f, 1.0e-3f);
        push.radius = post.bloomRadius;
        push.mode = mode;
        push.sourceScale[0] = mode == 0 ? sceneScaleX : 1.0f;
        push.sourceScale[1] = mode == 0 ? sceneScaleY : 1.0f;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_bloom.pipelineLayout, 0, 1,
                                &m_bloom.sets[step], 0, nullptr);
        vkCmdPushConstants(cmd, m_bloom.pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        const VkExtent2D target = m_bloom.mipSizes[targetMip];
        Hephaestus::CountDispatch();
        vkCmdDispatch(cmd, (target.width + 7) / 8, (target.height + 7) / 8, 1);
        VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        written.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        written.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1,
                             &written, 0, nullptr, 0, nullptr);
    };
    dispatch(0, m_swapchain->extent, 0, 0);
    for (uint32_t mip = 1; mip < mips; ++mip) {
        dispatch(mip, m_bloom.mipSizes[mip - 1], mip, 1);
    }
    for (uint32_t i = 0; i + 1 < mips; ++i) {
        const uint32_t target = mips - 2 - i;
        dispatch(mips + i, m_bloom.mipSizes[target + 1], target, 2);
    }
}

EngineFrameRenderer::ShownPicture EngineFrameRenderer::recordPicture(VkCommandBuffer cmd, uint32_t imageIndex,
                                                                     const RenderScene* scene)
{
    const bool main = !m_outerSwapchain;
    const FramePicture picture = viewPicture();
    ShownPicture shown{m_toneMap.descriptorSet, picture.scene};
    if (!m_history.Exists() && !(main && (m_fsr.Mode() != FsrMode::Off || m_post.Exists()))) return shown;
    // Between the scene pass and the pass that resumes it: the scene's colour and depth become readable, and depth
    // returns to its attachment layout for the overlays.
    VkImageMemoryBarrier depth{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    depth.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    depth.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    depth.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    depth.srcQueueFamilyIndex = depth.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    depth.image = m_swapchain->depthImage;
    depth.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (m_swapchain->depthFormat != VK_FORMAT_D32_SFLOAT) depth.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    VkMemoryBarrier colour{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    colour.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    colour.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    // Fragment shading too: the pass's own dependency moves the colour image to its read layout before that stage.
    constexpr VkPipelineStageFlags kDepthTests =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    vkCmdPipelineBarrier(cmd, kDepthTests | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | kDepthTests, 0, 1, &colour, 0, nullptr, 1, &depth);

    const Mat4 viewProj = Mat4::Multiply(m_view.projection, m_view.view);
    const auto mark = [&](GpuPass pass) {
        if (main) m_gpuTimer.Mark(cmd, pass);
    };
    bool withMotion = false;
    if (main && m_motion.View()) {
        const std::array<VkViewport, 3> viewports = layerViewports(picture.scene);
        withMotion = m_motion.Record(cmd, imageIndex,
                                     {Mat4::Multiply(m_view.drawnProjection, m_view.view), viewProj, m_view.previousViewProj},
                                     m_drawLists.motionRows, m_drawLists.motionDraws, viewports.data(),
                                     static_cast<int>(viewports.size()), {{0, 0}, picture.scene});
        mark(GpuPass::MotionVectors);
    }
    uint32_t input = 0; // what the next step reads: 0 the scene, 1 and 2 the temporal results, 3 the upscaled picture
    if (m_history.Exists()) {
        TemporalResolve::View view;
        view.viewProj = viewProj;
        view.cameraDepth = m_view.cameraDepth;
        view.sceneExtent = picture.scene;
        view.outputExtent = picture.resolved;
        view.jitter = picture.jitter;
        view.withMotion = withMotion;
        if (scene) view.scene = {scene->SceneIdentity(), scene->Generation()};
        view.accumulate = picture.accumulate;
        m_temporal.Record(cmd, m_history, view);
        if (picture.accumulate) {
            input = 1 + m_history.LastResultIndex();
            shown = {m_toneMap.historySets[m_history.LastResultIndex()], picture.resolved};
        }
        mark(GpuPass::Temporal);
    }
    const Mat4 currentToPrevious =
        m_view.cut ? Mat4::Identity() : Mat4::Multiply(m_view.previousViewProj, InverseViewProjection(viewProj));
    if (picture.fsr != FsrMode::Off) {
        bool upscaled = true;
        if (picture.fsr == FsrMode::Fsr1) {
            m_fsr.RecordFsr1(cmd, input, shown.extent);
        } else {
            const float frameMs = m_pacedFrameSeconds > 0.0 ? static_cast<float>(m_pacedFrameSeconds * 1000.0) : 16.7f;
            const float fovY = 2.0f * std::atan(1.0f / std::max(1e-4f, std::fabs(m_view.projection.m[5])));
            upscaled = m_fsr.RecordFsr3(cmd, picture.scene, picture.jitter, currentToPrevious, withMotion, m_view.cut,
                                        frameMs, m_view.cameraDepth, fovY);
            if (!upscaled) m_targetsStale = true; // it does not come back: the next frame uses the engine's upscaler
        }
        if (upscaled) {
            input = 3;
            shown = {m_toneMap.upscaledSet, m_swapchain->extent};
        }
        mark(GpuPass::Upscaling);
    }
    if (main && m_post.Exists() && scene && scene->ActiveCamera()) {
        const auto& cameras = scene->Cameras();
        const auto active = std::find_if(cameras.begin(), cameras.end(), [&](const RenderCameraEntity& camera) {
            return camera.entity == scene->ActiveCamera()->view.entity;
        });
        if (active != cameras.end() && (active->camera.depthOfField || active->camera.motionBlur)) {
            const CameraComponent& lens = active->camera;
            const float height = static_cast<float>(shown.extent.height);
            const float focal = std::max(0.001f, lens.focalLengthMm / 1000.0f);
            PostEffects::Settings settings;
            settings.depthOfField = lens.depthOfField;
            settings.focusDistance = std::max(lens.focusDistance, focal * 1.01f);
            settings.cocScale = focal * focal / (std::max(0.5f, lens.aperture) * (settings.focusDistance - focal)) /
                                std::max(0.001f, lens.sensorHeightMm / 1000.0f) * height;
            settings.maxRadius = 12.0f * height / 1080.0f;
            settings.motionBlur = lens.motionBlur;
            settings.shutter = std::clamp(lens.shutterAngle / 360.0f, 0.0f, 1.0f);
            settings.maxBlur = 32.0f * height / 1080.0f;
            m_post.Record(cmd, input, settings,
                          {currentToPrevious, m_view.cameraDepth, shown.extent, picture.scene, withMotion});
            shown.set = m_toneMap.lensSet;
            mark(GpuPass::PostEffects);
        }
    }

    depth.srcAccessMask = 0;
    depth.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    std::swap(depth.oldLayout, depth.newLayout);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | kDepthTests, kDepthTests, 0, 0, nullptr, 0, nullptr, 1,
                         &depth);
    return shown;
}

void EngineFrameRenderer::recordToneMap(VkCommandBuffer cmd, const RenderScene* scene, uint32_t imageIndex)
{
    const EnvironmentComponent* env = scene ? scene->Environment() : nullptr;
    const EnvironmentComponent::PostProcess post = env ? env->post : EnvironmentComponent::PostProcess{};
    vkCmdNextSubpass(cmd, VK_SUBPASS_CONTENTS_INLINE);
    ShownPicture shown{m_toneMap.descriptorSet, SceneExtent()};
    if (splitsScenePass()) {
        vkCmdEndRenderPass(cmd);
        shown = recordPicture(cmd, imageIndex, scene);
        if (m_toneMap.bloomThisFrame) {
            recordBloom(cmd, post);
            if (!m_outerSwapchain) m_gpuTimer.Mark(cmd, GpuPass::Bloom);
        }
        VkClearValue clearValues[3]{};
        VkRenderPassBeginInfo resume{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        resume.renderPass = m_swapchain->resumeRenderPass;
        resume.framebuffer = m_swapchain->framebuffers[imageIndex];
        resume.renderArea.extent = m_swapchain->extent;
        resume.clearValueCount = 3;
        resume.pClearValues = clearValues;
        vkCmdBeginRenderPass(cmd, &resume, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdNextSubpass(cmd, VK_SUBPASS_CONTENTS_INLINE);
    }
    const VkViewport full{0.0f, 0.0f, static_cast<float>(m_swapchain->extent.width),
                          static_cast<float>(m_swapchain->extent.height), 0.0f, 1.0f};
    const VkRect2D fullScissor{{0, 0}, m_swapchain->extent};
    vkCmdSetViewport(cmd, 0, 1, &full);
    vkCmdSetScissor(cmd, 0, 1, &fullScissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_toneMap.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_toneMap.pipelineLayout,
                            0, 1, &shown.set, 0, nullptr);
    ToneMapPush push{};
    push.sceneIsHistory = shown.set != m_toneMap.descriptorSet ? 1u : 0u;
    push.outputIsSrgb = IsSrgbFormat(m_swapchain->format) ? 1u : 0u;
    push.exposure = post.exposure;
    push.contrast = post.contrast;
    push.saturation = post.saturation;
    push.colorFilter[0] = post.colorFilter.x;
    push.colorFilter[1] = post.colorFilter.y;
    push.colorFilter[2] = post.colorFilter.z;
    push.viewportSize[0] = static_cast<float>(m_swapchain->extent.width);
    push.viewportSize[1] = static_cast<float>(m_swapchain->extent.height);
    if (m_quality.filmEffects) {
        push.vignette = post.vignette;
        push.grain = post.grain;
        push.scanlines = post.scanlines;
    }
    push.time = static_cast<float>(m_toneMap.frame++ % 997u) / 997.0f;
    push.bloomIntensity = m_toneMap.bloomThisFrame ? post.bloomIntensity : 0.0f;
    push.lensRadius = m_outerSwapchain ? 0.0f : std::max(m_scopeLens.radius, 0.0f); // the player's scope
    push.lensDistortion = m_scopeLens.distortion;
    push.lensAberration = m_scopeLens.aberration;
    push.lensEdge = m_scopeLens.edgeDarkening;
    push.lensRing = m_scopeLens.ringWidth;
    push.lensOpacity = m_scopeLens.opacity;
    push.lensReticle = m_scopeLens.reticle ? 1.0f : 0.0f;
    push.sceneScale[0] = static_cast<float>(shown.extent.width) / full.width;
    push.sceneScale[1] = static_cast<float>(shown.extent.height) / full.height;
    vkCmdPushConstants(cmd, m_toneMap.pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(push), &push);
    Hephaestus::CountDraw();
    vkCmdDraw(cmd, 3, 1, 0, 0);
    if (!m_outerSwapchain) m_gpuTimer.Mark(cmd, GpuPass::ToneMap);
}

bool EngineFrameRenderer::createDebugOverlayResources()
{
    if (m_debugOverlay.initialized) {
        return true;
    }
    if (!m_device || !m_swapchain || !m_pipeline) {
        return false;
    }

    auto loadShader = [this](const std::string& name) -> VkShaderModule {
        const std::string candidates[] = {
            "shaders/" + name,
            "../shaders/" + name,
            "build/Release/shaders/" + name,
            "../build/Release/shaders/" + name
        };
        for (const auto& path : candidates) {
            std::ifstream file(path, std::ios::ate | std::ios::binary);
            if (!file.is_open()) {
                continue;
            }
            const size_t fileSize = static_cast<size_t>(file.tellg());
            std::vector<char> code(fileSize);
            file.seekg(0);
            file.read(code.data(), static_cast<std::streamsize>(fileSize));
            VkShaderModuleCreateInfo createInfo{};
            createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            createInfo.codeSize = code.size();
            createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
            VkShaderModule module = VK_NULL_HANDLE;
            if (Hephaestus::CreateShaderModuleCounted(m_device->device, &createInfo, nullptr, &module) == VK_SUCCESS) {
                return module;
            }
        }
        return VK_NULL_HANDLE;
    };

    VkShaderModule vert = loadShader("gizmo.vert.spv");
    VkShaderModule frag = loadShader("gizmo.frag.spv");
    if (!vert || !frag) {
        if (vert) {
            vkDestroyShaderModule(m_device->device, vert, nullptr);
        }
        if (frag) {
            vkDestroyShaderModule(m_device->device, frag, nullptr);
        }
        return false;
    }

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    auto bindDesc = GizmoVertex::getBindingDescription();
    auto attrDesc = GizmoVertex::getAttributeDescriptions();
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &bindDesc;
    vi.vertexAttributeDescriptionCount = static_cast<uint32_t>(attrDesc.size());
    vi.pVertexAttributeDescriptions = attrDesc.data();

    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;

    VkPipelineViewportStateCreateInfo vpState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vpState.viewportCount = 1;
    vpState.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = VK_FALSE;
    ds.depthWriteEnable = VK_FALSE;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;

    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &cba;

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pcr.size = sizeof(VulkanGizmo::GizmoPushConstants);

    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &m_pipeline->descriptorSetLayout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(m_device->device, &plci, nullptr, &m_debugOverlay.pipelineLayout) !=
        VK_SUCCESS) {
        vkDestroyShaderModule(m_device->device, vert, nullptr);
        vkDestroyShaderModule(m_device->device, frag, nullptr);
        return false;
    }

    VkDynamicState dynStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynState.dynamicStateCount = 2;
    dynState.pDynamicStates = dynStates;

    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pci.stageCount = 2;
    pci.pStages = stages;
    pci.pVertexInputState = &vi;
    pci.pInputAssemblyState = &ia;
    pci.pViewportState = &vpState;
    pci.pRasterizationState = &raster;
    pci.pMultisampleState = &ms;
    pci.pDepthStencilState = &ds;
    pci.pColorBlendState = &blend;
    pci.pDynamicState = &dynState;
    pci.layout = m_debugOverlay.pipelineLayout;
    pci.renderPass = m_swapchain->renderPass;
    pci.subpass = VulkanSwapchain::kOverlaySubpass;

    const VkResult pipeResult =
        Hephaestus::CreateGraphicsPipelinesCounted(m_device->device, VK_NULL_HANDLE, 1, &pci, nullptr,
                                  &m_debugOverlay.pipeline);
    vkDestroyShaderModule(m_device->device, vert, nullptr);
    vkDestroyShaderModule(m_device->device, frag, nullptr);
    if (pipeResult != VK_SUCCESS) {
        return false;
    }

    m_debugOverlay.initialized = true;
    return true;
}

void EngineFrameRenderer::recordDebugOverlay(VkCommandBuffer cmd, uint32_t imageIndex,
                                             const FrameRenderConfig& config)
{
    if (!m_debugOverlay.initialized || !m_debugOverlay.pipeline || !m_device) {
        return;
    }
    if (config.debugLines.empty() && config.debugPoints.empty()) {
        return;
    }

    std::vector<GizmoVertex> vertices;
    vertices.reserve(config.debugLines.size() * 2 + config.debugPoints.size() * 6);
    auto pushLine = [&](const Vec3& a, const Vec3& b, const Vec3& color) {
        GizmoVertex va{};
        va.position = a;
        va.normal = Vec3(0, 1, 0);
        va.color = color;
        GizmoVertex vb = va;
        vb.position = b;
        vertices.push_back(va);
        vertices.push_back(vb);
    };
    for (const EditorDebugLine& line : config.debugLines) {
        pushLine(line.a, line.b, line.color);
    }
    for (const EditorDebugPoint& point : config.debugPoints) {
        const float s = std::max(0.005f, point.size);
        pushLine(Vec3(point.p.x - s, point.p.y, point.p.z),
                 Vec3(point.p.x + s, point.p.y, point.p.z), point.color);
        pushLine(Vec3(point.p.x, point.p.y - s, point.p.z),
                 Vec3(point.p.x, point.p.y + s, point.p.z), point.color);
        pushLine(Vec3(point.p.x, point.p.y, point.p.z - s),
                 Vec3(point.p.x, point.p.y, point.p.z + s), point.color);
    }
    if (vertices.empty()) {
        return;
    }

    const uint32_t needed = static_cast<uint32_t>(vertices.size());
    // This frame's fence has been waited on, so its buffer is free to rewrite or replace.
    VulkanBuffer& vertexBuffer = m_debugOverlay.vertexBuffers[m_currentFrame];
    uint32_t& capacity = m_debugOverlay.vertexCapacity[m_currentFrame];
    if (needed > capacity) {
        vertexBuffer.Destroy(m_device->allocator);
        const uint32_t cap = std::max(needed, 256u);
        vertexBuffer.Create(m_device->allocator, sizeof(GizmoVertex) * cap, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                            VMA_MEMORY_USAGE_CPU_TO_GPU);
        capacity = cap;
    }

    void* mapped = nullptr;
    if (vmaMapMemory(m_device->allocator, vertexBuffer.allocation, &mapped) != VK_SUCCESS) {
        return;
    }
    std::memcpy(mapped, vertices.data(), sizeof(GizmoVertex) * vertices.size());
    vmaFlushAllocation(m_device->allocator, vertexBuffer.allocation, 0, VK_WHOLE_SIZE);
    vmaUnmapMemory(m_device->allocator, vertexBuffer.allocation);
    m_debugOverlay.vertexCount = needed;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_debugOverlay.pipeline);
    uint32_t dynamicOffset = 0;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_debugOverlay.pipelineLayout, 0, 1,
                            &m_descriptorSets[imageIndex], 1, &dynamicOffset);
    VulkanGizmo::GizmoPushConstants pc{};
    pc.model = Mat4::Identity();
    pc.state = Vec4(-1, -1, 1, 0);
    vkCmdPushConstants(cmd, m_debugOverlay.pipelineLayout,
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer.buffer, &offset);
    Hephaestus::CountDraw();
    vkCmdDraw(cmd, m_debugOverlay.vertexCount, 1, 0, 0);
}

// ============================================================================
// Selection Outline Renderer Implementation
// ============================================================================

constexpr VkFormat kOutlineMaskFormat = VK_FORMAT_D32_SFLOAT; // 1 where no outlined mesh is

bool EngineFrameRenderer::createOutlineResources()
{
    if (!m_device || !m_swapchain || !m_pipeline || m_pipeline->descriptorSetLayout == VK_NULL_HANDLE) return false;
    cleanupOutlineResources();
    VkDevice device = m_device->device;
    OutlineRenderer& outline = m_outlineRenderer;
    auto fail = [&](const char* what) {
        std::cerr << "[Outline] Failed to create " << what << "\n";
        cleanupOutlineResources();
        return false;
    };

    VkAttachmentDescription attachment{};
    attachment.format = kOutlineMaskFormat;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkAttachmentReference depthRef{0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.pDepthStencilAttachment = &depthRef;
    // The mask is shared by all frames in flight: the previous frame's edge pass reads it first.
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[1].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo passInfo{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    passInfo.attachmentCount = 1;
    passInfo.pAttachments = &attachment;
    passInfo.subpassCount = 1;
    passInfo.pSubpasses = &subpass;
    passInfo.dependencyCount = 2;
    passInfo.pDependencies = deps;
    if (vkCreateRenderPass(device, &passInfo, nullptr, &outline.maskPass) != VK_SUCCESS) {
        return fail("mask render pass");
    }
    // Static meshes use the masked shadow shaders with the camera's view-projection: cutouts clip, solid
    // surfaces pass a zero threshold.
    VkPushConstantRange maskPush{};
    maskPush.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    maskPush.size = sizeof(MaskedShadowPushConstants);
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &m_pipeline->descriptorSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &maskPush;
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &outline.maskLayout) != VK_SUCCESS) {
        return fail("mask pipeline layout");
    }

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rasterizer{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisampling{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depthStencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
    VkPipelineColorBlendStateCreateInfo noColor{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;

    const VkVertexInputBindingDescription binding = Vertex::getBindingDescription();
    std::vector<VkVertexInputAttributeDescription> attribs;
    for (const VkVertexInputAttributeDescription& attribute : Vertex::getAttributeDescriptions()) {
        if (attribute.location == 0 || attribute.location == 1 || attribute.location == 3) {
            attribs.push_back(attribute);
        }
    }
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(attribs.size());
    vertexInput.pVertexAttributeDescriptions = attribs.data();

    auto createPipeline = [&](const char* vertName, const char* fragName, VkPipelineLayout layout,
                              VkRenderPass renderPass, uint32_t subpassIndex,
                              const VkPipelineVertexInputStateCreateInfo& input,
                              const VkPipelineDepthStencilStateCreateInfo& depth,
                              const VkPipelineColorBlendStateCreateInfo& blend, VkPipeline& out) {
        VkShaderModule vert = LoadSpvModule(device, vertName);
        VkShaderModule frag = LoadSpvModule(device, fragName);
        VkResult result = VK_ERROR_INITIALIZATION_FAILED;
        if (vert && frag) {
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vert;
            stages[0].pName = "main";
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = frag;
            stages[1].pName = "main";
            VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            info.stageCount = 2;
            info.pStages = stages;
            info.pVertexInputState = &input;
            info.pInputAssemblyState = &inputAssembly;
            info.pViewportState = &viewportState;
            info.pRasterizationState = &rasterizer;
            info.pMultisampleState = &multisampling;
            info.pDepthStencilState = &depth;
            info.pColorBlendState = &blend;
            info.pDynamicState = &dynamicState;
            info.layout = layout;
            info.renderPass = renderPass;
            info.subpass = subpassIndex;
            result = Hephaestus::CreateGraphicsPipelinesCounted(device, VK_NULL_HANDLE, 1, &info, nullptr, &out);
        }
        if (vert) vkDestroyShaderModule(device, vert, nullptr);
        if (frag) vkDestroyShaderModule(device, frag, nullptr);
        return result == VK_SUCCESS;
    };
    if (!createPipeline("shadowmap_masked.vert.spv", "shadowmap_masked.frag.spv", outline.maskLayout,
                        outline.maskPass, 0, vertexInput, depthStencil, noColor, outline.maskPipeline)) {
        return fail("mask pipeline");
    }

    // Edge pass, sampling the mask in the overlay subpass.
    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.magFilter = samplerInfo.minFilter = VK_FILTER_NEAREST;
    samplerInfo.addressModeU = samplerInfo.addressModeV = samplerInfo.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device, &samplerInfo, nullptr, &outline.sampler) != VK_SUCCESS) {
        return fail("sampler");
    }
    VkDescriptorSetLayoutBinding maskBinding{};
    maskBinding.binding = 0;
    maskBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    maskBinding.descriptorCount = 1;
    maskBinding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo setLayoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setLayoutInfo.bindingCount = 1;
    setLayoutInfo.pBindings = &maskBinding;
    if (vkCreateDescriptorSetLayout(device, &setLayoutInfo, nullptr, &outline.edgeSetLayout) != VK_SUCCESS) {
        return fail("edge set layout");
    }
    const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &outline.edgePool) != VK_SUCCESS) {
        return fail("edge descriptor pool");
    }
    VkDescriptorSetAllocateInfo setAlloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    setAlloc.descriptorPool = outline.edgePool;
    setAlloc.descriptorSetCount = 1;
    setAlloc.pSetLayouts = &outline.edgeSetLayout;
    if (vkAllocateDescriptorSets(device, &setAlloc, &outline.edgeSet) != VK_SUCCESS) {
        return fail("edge descriptor set");
    }
    VkPushConstantRange edgePush{};
    edgePush.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    edgePush.size = sizeof(OutlineEdgePushConstants);
    layoutInfo.pSetLayouts = &outline.edgeSetLayout;
    layoutInfo.pPushConstantRanges = &edgePush;
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &outline.edgeLayout) != VK_SUCCESS) {
        return fail("edge pipeline layout");
    }

    // The ring takes the outlined mesh's depth: full colour where it is in front of the scene, dimmed behind it.
    const VkPipelineVertexInputStateCreateInfo noVertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineDepthStencilStateCreateInfo edgeDepth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    edgeDepth.depthTestEnable = VK_TRUE;
    edgeDepth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendAttachmentState alphaBlend{};
    alphaBlend.blendEnable = VK_TRUE;
    alphaBlend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    alphaBlend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    alphaBlend.colorBlendOp = VK_BLEND_OP_ADD;
    alphaBlend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    alphaBlend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    alphaBlend.alphaBlendOp = VK_BLEND_OP_ADD;
    alphaBlend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                                VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo edgeBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    edgeBlend.attachmentCount = 1;
    edgeBlend.pAttachments = &alphaBlend;
    if (!createPipeline("tonemap.vert.spv", "outline.frag.spv", outline.edgeLayout, m_swapchain->renderPass,
                        VulkanSwapchain::kOverlaySubpass, noVertices, edgeDepth, edgeBlend,
                        outline.edgeVisiblePipeline)) {
        return fail("edge pipeline");
    }
    edgeDepth.depthCompareOp = VK_COMPARE_OP_GREATER;
    if (!createPipeline("tonemap.vert.spv", "outline.frag.spv", outline.edgeLayout, m_swapchain->renderPass,
                        VulkanSwapchain::kOverlaySubpass, noVertices, edgeDepth, edgeBlend,
                        outline.edgeHiddenPipeline)) {
        return fail("hidden edge pipeline");
    }

    outline.initialized = true;
    return true;
}

void EngineFrameRenderer::cleanupOutlineResources()
{
    if (!m_device || !m_device->device) return;
    VkDevice device = m_device->device;
    OutlineRenderer& outline = m_outlineRenderer;
    DestroyPipeline(device, outline.edgeVisiblePipeline);
    DestroyPipeline(device, outline.edgeHiddenPipeline);
    DestroyPipelineLayout(device, outline.edgeLayout);
    if (outline.edgePool) vkDestroyDescriptorPool(device, outline.edgePool, nullptr);
    if (outline.edgeSetLayout) vkDestroyDescriptorSetLayout(device, outline.edgeSetLayout, nullptr);
    if (outline.sampler) vkDestroySampler(device, outline.sampler, nullptr);
    DestroyPipeline(device, outline.maskPipeline);
    DestroyPipelineLayout(device, outline.maskLayout);
    if (outline.maskFramebuffer) vkDestroyFramebuffer(device, outline.maskFramebuffer, nullptr);
    if (outline.maskPass) vkDestroyRenderPass(device, outline.maskPass, nullptr);
    if (outline.maskView) vkDestroyImageView(device, outline.maskView, nullptr);
    if (outline.maskImage) vmaDestroyImage(m_device->allocator, outline.maskImage, outline.maskAllocation);
    outline = OutlineRenderer{};
}

/// The mask image, made for the first outlined mesh: most frames outline nothing.
bool EngineFrameRenderer::createOutlineMask()
{
    OutlineRenderer& outline = m_outlineRenderer;
    if (outline.maskFramebuffer) return true;
    if (!outline.initialized) return false;
    VkDevice device = m_device->device;
    const VkExtent2D extent = m_swapchain->extent;
    auto fail = [&](const char* what) {
        std::cerr << "[Outline] Failed to create " << what << "\n";
        cleanupOutlineResources();
        return false;
    };

    // Mask: depth of the outlined meshes, 1 where there are none.
    VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = kOutlineMaskFormat;
    imageInfo.extent = {extent.width, extent.height, 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    if (vmaCreateImage(m_device->allocator, &imageInfo, &allocInfo, &outline.maskImage, &outline.maskAllocation,
                       nullptr) != VK_SUCCESS) {
        return fail("mask image");
    }
    VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image = outline.maskImage;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = kOutlineMaskFormat;
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(device, &viewInfo, nullptr, &outline.maskView) != VK_SUCCESS) {
        return fail("mask view");
    }

    VkFramebufferCreateInfo fbInfo{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fbInfo.renderPass = outline.maskPass;
    fbInfo.attachmentCount = 1;
    fbInfo.pAttachments = &outline.maskView;
    fbInfo.width = extent.width;
    fbInfo.height = extent.height;
    fbInfo.layers = 1;
    if (vkCreateFramebuffer(device, &fbInfo, nullptr, &outline.maskFramebuffer) != VK_SUCCESS) {
        return fail("mask framebuffer");
    }

    const VkDescriptorImageInfo maskInfo{outline.sampler, outline.maskView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = outline.edgeSet;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &maskInfo;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    return true;
}

// ============================================================================
// Entity ID Picker Implementation
// ============================================================================

bool EngineFrameRenderer::createIdPickerResources()
{
    if (!m_device || !m_swapchain) return false;
    
    VkDevice device = m_device->device;
    VmaAllocator allocator = m_device->allocator;
    uint32_t width = m_swapchain->extent.width;
    uint32_t height = m_swapchain->extent.height;
    
    if (width == 0 || height == 0) return false;
    
    m_idPicker.width = width;
    m_idPicker.height = height;
    
    // Create color image (RGBA8 for entity ID encoding)
    VkImageCreateInfo colorImageInfo{};
    colorImageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    colorImageInfo.imageType = VK_IMAGE_TYPE_2D;
    colorImageInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    colorImageInfo.extent = {width, height, 1};
    colorImageInfo.mipLevels = 1;
    colorImageInfo.arrayLayers = 1;
    colorImageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    colorImageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    colorImageInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    colorImageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    colorImageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    
    VmaAllocationCreateInfo allocInfo{};
    allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    
    if (vmaCreateImage(allocator, &colorImageInfo, &allocInfo, 
                       &m_idPicker.colorImage, &m_idPicker.colorAllocation, nullptr) != VK_SUCCESS) {
        std::cerr << "[IdPicker] Failed to create color image\n";
        return false;
    }
    
    // Create color image view
    VkImageViewCreateInfo colorViewInfo{};
    colorViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    colorViewInfo.image = m_idPicker.colorImage;
    colorViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    colorViewInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    colorViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    colorViewInfo.subresourceRange.baseMipLevel = 0;
    colorViewInfo.subresourceRange.levelCount = 1;
    colorViewInfo.subresourceRange.baseArrayLayer = 0;
    colorViewInfo.subresourceRange.layerCount = 1;
    
    if (vkCreateImageView(device, &colorViewInfo, nullptr, &m_idPicker.colorImageView) != VK_SUCCESS) {
        std::cerr << "[IdPicker] Failed to create color image view\n";
        return false;
    }
    
    // Create depth image
    VkImageCreateInfo depthImageInfo{};
    depthImageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    depthImageInfo.imageType = VK_IMAGE_TYPE_2D;
    depthImageInfo.format = VK_FORMAT_D32_SFLOAT;
    depthImageInfo.extent = {width, height, 1};
    depthImageInfo.mipLevels = 1;
    depthImageInfo.arrayLayers = 1;
    depthImageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    depthImageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    depthImageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    depthImageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    depthImageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    
    if (vmaCreateImage(allocator, &depthImageInfo, &allocInfo, 
                       &m_idPicker.depthImage, &m_idPicker.depthAllocation, nullptr) != VK_SUCCESS) {
        std::cerr << "[IdPicker] Failed to create depth image\n";
        return false;
    }
    
    // Create depth image view
    VkImageViewCreateInfo depthViewInfo{};
    depthViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    depthViewInfo.image = m_idPicker.depthImage;
    depthViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    depthViewInfo.format = VK_FORMAT_D32_SFLOAT;
    depthViewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    depthViewInfo.subresourceRange.baseMipLevel = 0;
    depthViewInfo.subresourceRange.levelCount = 1;
    depthViewInfo.subresourceRange.baseArrayLayer = 0;
    depthViewInfo.subresourceRange.layerCount = 1;
    
    if (vkCreateImageView(device, &depthViewInfo, nullptr, &m_idPicker.depthImageView) != VK_SUCCESS) {
        std::cerr << "[IdPicker] Failed to create depth image view\n";
        return false;
    }
    
    // Create render pass
    VkAttachmentDescription colorAttachment{};
    colorAttachment.format = VK_FORMAT_R8G8B8A8_UNORM;
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    
    VkAttachmentDescription depthAttachment{};
    depthAttachment.format = VK_FORMAT_D32_SFLOAT;
    depthAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depthAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depthAttachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    
    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colorRef;
    subpass.pDepthStencilAttachment = &depthRef;
    
    VkSubpassDependency dependency{};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask = 0;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    
    VkAttachmentDescription attachments[] = {colorAttachment, depthAttachment};
    
    VkRenderPassCreateInfo renderPassInfo{};
    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    renderPassInfo.attachmentCount = 2;
    renderPassInfo.pAttachments = attachments;
    renderPassInfo.subpassCount = 1;
    renderPassInfo.pSubpasses = &subpass;
    renderPassInfo.dependencyCount = 1;
    renderPassInfo.pDependencies = &dependency;
    
    if (vkCreateRenderPass(device, &renderPassInfo, nullptr, &m_idPicker.renderPass) != VK_SUCCESS) {
        std::cerr << "[IdPicker] Failed to create render pass\n";
        return false;
    }
    
    // Create framebuffer
    VkImageView fbAttachments[] = {m_idPicker.colorImageView, m_idPicker.depthImageView};
    
    VkFramebufferCreateInfo fbInfo{};
    fbInfo.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbInfo.renderPass = m_idPicker.renderPass;
    fbInfo.attachmentCount = 2;
    fbInfo.pAttachments = fbAttachments;
    fbInfo.width = width;
    fbInfo.height = height;
    fbInfo.layers = 1;
    
    if (vkCreateFramebuffer(device, &fbInfo, nullptr, &m_idPicker.framebuffer) != VK_SUCCESS) {
        std::cerr << "[IdPicker] Failed to create framebuffer\n";
        return false;
    }
    
    // Create pipeline layout
    VkPushConstantRange pushConstantRange{};
    pushConstantRange.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pushConstantRange.offset = 0;
    pushConstantRange.size = sizeof(IdPicker::IdPushConstants);
    
    VkDescriptorSetLayout cameraDescLayout = m_pipeline ? m_pipeline->descriptorSetLayout : VK_NULL_HANDLE;
    if (cameraDescLayout == VK_NULL_HANDLE) {
        std::cerr << "[IdPicker] No camera descriptor layout available\n";
        return false;
    }
    
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &cameraDescLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushConstantRange;
    
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &m_idPicker.pipelineLayout) != VK_SUCCESS) {
        std::cerr << "[IdPicker] Failed to create pipeline layout\n";
        return false;
    }
    
    // Load shaders
    auto loadShader = [device](const std::string& name) -> VkShaderModule {
        const std::string candidates[] = {
            "shaders/" + name,
            "../shaders/" + name,
            "build/Release/shaders/" + name,
            "../build/Release/shaders/" + name
        };
        for (const auto& path : candidates) {
            std::ifstream file(path, std::ios::ate | std::ios::binary);
            if (!file.is_open()) continue;
            size_t fileSize = static_cast<size_t>(file.tellg());
            std::vector<char> code(fileSize);
            file.seekg(0);
            file.read(code.data(), fileSize);
            file.close();
            
            VkShaderModuleCreateInfo createInfo{};
            createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            createInfo.codeSize = code.size();
            createInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
            
            VkShaderModule shaderModule;
            if (Hephaestus::CreateShaderModuleCounted(device, &createInfo, nullptr, &shaderModule) != VK_SUCCESS) {
                return VK_NULL_HANDLE;
            }
            return shaderModule;
        }
        return VK_NULL_HANDLE;
    };
    
    VkShaderModule vertShader = loadShader("entityid.vert.spv");
    VkShaderModule fragShader = loadShader("entityid.frag.spv");
    
    if (vertShader == VK_NULL_HANDLE || fragShader == VK_NULL_HANDLE) {
        std::cerr << "[IdPicker] Failed to load entity ID shaders\n";
        if (vertShader) vkDestroyShaderModule(device, vertShader, nullptr);
        if (fragShader) vkDestroyShaderModule(device, fragShader, nullptr);
        return false;
    }
    
    VkPipelineShaderStageCreateInfo shaderStages[2]{};
    shaderStages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    shaderStages[0].module = vertShader;
    shaderStages[0].pName = "main";
    shaderStages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    shaderStages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    shaderStages[1].module = fragShader;
    shaderStages[1].pName = "main";
    
    // Vertex input - must match the actual Vertex struct layout in the vertex buffer
    VkVertexInputBindingDescription bindingDesc{};
    bindingDesc.binding = 0;
    bindingDesc.stride = sizeof(Vertex);
    bindingDesc.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
    
    VkVertexInputAttributeDescription attribDescs[3]{};
    attribDescs[0].binding = 0;
    attribDescs[0].location = 0;
    attribDescs[0].format = VK_FORMAT_R32G32B32_SFLOAT;
    attribDescs[0].offset = offsetof(Vertex, pos);
    attribDescs[1].binding = 0;
    attribDescs[1].location = 1;
    attribDescs[1].format = VK_FORMAT_R32G32B32_SFLOAT;
    attribDescs[1].offset = offsetof(Vertex, normal);
    attribDescs[2].binding = 0;
    attribDescs[2].location = 2;
    attribDescs[2].format = VK_FORMAT_R32G32_SFLOAT;
    attribDescs[2].offset = offsetof(Vertex, texCoord);
    
    VkPipelineVertexInputStateCreateInfo vertexInputInfo{};
    vertexInputInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInputInfo.vertexBindingDescriptionCount = 1;
    vertexInputInfo.pVertexBindingDescriptions = &bindingDesc;
    vertexInputInfo.vertexAttributeDescriptionCount = 3;
    vertexInputInfo.pVertexAttributeDescriptions = attribDescs;
    
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    inputAssembly.primitiveRestartEnable = VK_FALSE;
    
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;
    
    VkPipelineRasterizationStateCreateInfo rasterizerBase{};
    rasterizerBase.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizerBase.depthClampEnable = VK_FALSE;
    rasterizerBase.rasterizerDiscardEnable = VK_FALSE;
    rasterizerBase.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizerBase.lineWidth = 1.0f;
    rasterizerBase.cullMode = VK_CULL_MODE_NONE;
    rasterizerBase.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizerBase.depthBiasEnable = VK_FALSE;
    
    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.sampleShadingEnable = VK_FALSE;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    
    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = VK_TRUE;
    depthStencil.depthWriteEnable = VK_TRUE;
    depthStencil.depthCompareOp = VK_COMPARE_OP_LESS;
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;
    
    VkPipelineColorBlendAttachmentState colorBlendAttachment{};
    colorBlendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    colorBlendAttachment.blendEnable = VK_FALSE;
    
    VkPipelineColorBlendStateCreateInfo colorBlending{};
    colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlending.logicOpEnable = VK_FALSE;
    colorBlending.attachmentCount = 1;
    colorBlending.pAttachments = &colorBlendAttachment;
    
    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates = dynamicStates;
    
    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = 2;
    pipelineInfo.pStages = shaderStages;
    pipelineInfo.pVertexInputState = &vertexInputInfo;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlending;
    pipelineInfo.pDynamicState = &dynamicState;
    pipelineInfo.layout = m_idPicker.pipelineLayout;
    pipelineInfo.renderPass = m_idPicker.renderPass;
    pipelineInfo.subpass = 0;

    auto createIdPipeline = [&](VkCullModeFlags cullMode, VkPipeline& outPipeline) -> bool {
        VkPipelineRasterizationStateCreateInfo rasterizer = rasterizerBase;
        rasterizer.cullMode = cullMode;
        pipelineInfo.pRasterizationState = &rasterizer;
        if (Hephaestus::CreateGraphicsPipelinesCounted(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &outPipeline) != VK_SUCCESS) {
            return false;
        }
        return true;
    };

    if (!createIdPipeline(VK_CULL_MODE_NONE, m_idPicker.pipeline) ||
        !createIdPipeline(VK_CULL_MODE_FRONT_BIT, m_idPicker.pipelineBackface)) {
        std::cerr << "[IdPicker] Failed to create graphics pipeline\n";
        if (m_idPicker.pipeline) {
            vkDestroyPipeline(device, m_idPicker.pipeline, nullptr);
            m_idPicker.pipeline = VK_NULL_HANDLE;
        }
        if (m_idPicker.pipelineBackface) {
            vkDestroyPipeline(device, m_idPicker.pipelineBackface, nullptr);
            m_idPicker.pipelineBackface = VK_NULL_HANDLE;
        }
        vkDestroyShaderModule(device, vertShader, nullptr);
        vkDestroyShaderModule(device, fragShader, nullptr);
        return false;
    }
    
    vkDestroyShaderModule(device, vertShader, nullptr);
    vkDestroyShaderModule(device, fragShader, nullptr);
    
    // Create staging buffer for readback (sized for SAMPLE_SIDE x SAMPLE_SIDE region)
    VkBufferCreateInfo stagingBufInfo{};
    stagingBufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    stagingBufInfo.size = IdPicker::STAGING_BYTES;
    stagingBufInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    stagingBufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    
    VmaAllocationCreateInfo stagingAllocInfo{};
    stagingAllocInfo.usage = VMA_MEMORY_USAGE_CPU_ONLY;
    stagingAllocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
    
    VmaAllocationInfo allocInfoResult;
    if (vmaCreateBuffer(allocator, &stagingBufInfo, &stagingAllocInfo,
                        &m_idPicker.stagingBuffer, &m_idPicker.stagingAllocation, 
                        &allocInfoResult) != VK_SUCCESS) {
        std::cerr << "[IdPicker] Failed to create staging buffer\n";
        return false;
    }
    m_idPicker.mappedStagingBuffer = allocInfoResult.pMappedData;
    
    m_idPicker.initialized = true;
    std::cout << "[IdPicker] Initialized successfully (" << width << "x" << height << ")\n";
    return true;
}

void EngineFrameRenderer::recordIdPass(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene,
                                       const FrameRenderConfig& config)
{
    if (!m_idPicker.initialized || !scene) return;
    
    VkClearValue clearValues[2];
    clearValues[0].color = {{1.0f, 1.0f, 1.0f, 1.0f}}; // Clear to max entity ID (no entity)
    clearValues[1].depthStencil = {1.0f, 0};
    
    VkRenderPassBeginInfo renderPassInfo{};
    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    renderPassInfo.renderPass = m_idPicker.renderPass;
    renderPassInfo.framebuffer = m_idPicker.framebuffer;
    renderPassInfo.renderArea.offset = {0, 0};
    renderPassInfo.renderArea.extent = {m_idPicker.width, m_idPicker.height};
    renderPassInfo.clearValueCount = 2;
    renderPassInfo.pClearValues = clearValues;
    
    vkCmdBeginRenderPass(cmd, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);
    
    VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(m_idPicker.width);
    viewport.height = static_cast<float>(m_idPicker.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    VkRect2D scissor{{0, 0}, {m_idPicker.width, m_idPicker.height}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    
    // Mesh and editor camera instances, batched in prepareDrawLists; each instance row carries its entity ID.
    VkBuffer currentVertexBuffer = VK_NULL_HANDLE;
    VkBuffer currentIndexBuffer = VK_NULL_HANDLE;
    VkPipeline currentPipeline = VK_NULL_HANDLE;
    VkPipelineLayout boundLayout = VK_NULL_HANDLE;
    uint64_t boundBones = 0;
    const BatchRange range = m_drawLists.id;
    for (uint32_t i = range.first; i < range.first + range.count; ++i) {
        const Hephaestus::DrawBatch& batch = m_drawLists.batches[i];
        const VkPipeline pipeline = KeyHandle<VkPipeline>(batch.key.pipeline);
        const bool skinned = batch.key.resourceSet != 0;
        const VkPipelineLayout idLayout = skinned ? m_skinned.idLayout : m_idPicker.pipelineLayout;
        if (pipeline != currentPipeline) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            Hephaestus::CountPipelineBind();
            currentPipeline = pipeline;
        }
        if (idLayout != boundLayout || (skinned && batch.key.resourceSet != boundBones)) {
            const uint32_t dynOff = 0;
            const VkDescriptorSet sets[] = {m_descriptorSets[imageIndex], KeyHandle<VkDescriptorSet>(batch.key.resourceSet)};
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, idLayout, 0, skinned ? 2 : 1, sets, 1, &dynOff);
            Hephaestus::CountDescriptorBind();
            boundLayout = idLayout;
            boundBones = batch.key.resourceSet;
        }
        const VkBuffer vertexBuffer = KeyHandle<VkBuffer>(batch.key.vertexBuffer);
        const VkBuffer indexBuffer = KeyHandle<VkBuffer>(batch.key.indexBuffer);
        if (vertexBuffer != currentVertexBuffer) {
            VkDeviceSize vbOffset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &vbOffset);
            currentVertexBuffer = vertexBuffer;
        }
        if (indexBuffer != currentIndexBuffer) {
            vkCmdBindIndexBuffer(cmd, indexBuffer, 0, VK_INDEX_TYPE_UINT32);
            currentIndexBuffer = indexBuffer;
        }
        Hephaestus::CountIndexedDraw(batch.key.indexCount, batch.instanceCount);
        vkCmdDrawIndexed(cmd, batch.key.indexCount, batch.instanceCount, batch.key.indexOffset, 0,
                         batch.firstInstance);
    }

    // ── Billboard ID pass: render editor icon billboards into the ID buffer ──
    if (m_billboardIdPipeline.initialized && config.isEditorMode &&
        config.renderBillboards && !config.isPlaying) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_billboardIdPipeline.pipeline);

        uint32_t dynOff = 0;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                m_billboardIdPipeline.layout, 0, 1,
                                &m_descriptorSets[imageIndex], 1, &dynOff);

        for (const RenderEditorIcon& icon : scene->EditorIcons()) {
            if (m_editorIconSets[static_cast<size_t>(icon.icon)].empty()) continue;
            const uint32_t entityId = icon.entityId;
            if (!IsEditorEntityVisible(entityId, config) ||
                ContainsEntityId(config.editorLockedEntities, entityId)) continue;

            BillboardIdPipeline::PushConstants bpc{};
            bpc.posX     = icon.position.x;
            bpc.posY     = icon.position.y;
            bpc.posZ     = icon.position.z;
            bpc.size     = kLightIconHalfExtent;
            bpc.entityId = entityId;

            vkCmdPushConstants(cmd, m_billboardIdPipeline.layout,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0, sizeof(bpc), &bpc);

            Hephaestus::CountDraw();
            vkCmdDraw(cmd, 4, 1, 0, 0);
        }
    }
    
    vkCmdEndRenderPass(cmd);
}

uint32_t EngineFrameRenderer::PickEntityAt(uint32_t screenX, uint32_t screenY)
{
    if (!m_idPicker.initialized || !m_idPicker.mappedStagingBuffer) {
        return UINT32_MAX;
    }

    if (screenX >= m_idPicker.width || screenY >= m_idPicker.height) {
        return UINT32_MAX;
    }

    m_idPicker.pickCopyRequested = true;
    m_idPicker.pickX = screenX;
    m_idPicker.pickY = screenY;

    return m_idPicker.lastPickedEntity;
}

bool EngineFrameRenderer::TakeViewportPickResult(uint32_t& outEntityId)
{
    if (!m_idPicker.pickJustCompleted) {
        return false;
    }
    m_idPicker.pickJustCompleted = false;
    outEntityId = m_idPicker.lastPickedEntity;
    return true;
}

uint32_t EngineFrameRenderer::resolvePickRegion() const
{
    if (!m_idPicker.mappedStagingBuffer || m_idPicker.sampleW == 0 || m_idPicker.sampleH == 0) {
        return UINT32_MAX;
    }

    const uint8_t* data = static_cast<const uint8_t*>(m_idPicker.mappedStagingBuffer);
    const uint32_t w = m_idPicker.sampleW;
    const uint32_t h = m_idPicker.sampleH;

    // Center of the sample region in local coordinates
    const float cx = static_cast<float>(m_idPicker.pickX - m_idPicker.sampleOriginX);
    const float cy = static_cast<float>(m_idPicker.pickY - m_idPicker.sampleOriginY);

    uint32_t bestEntity = UINT32_MAX;
    float bestDist = 1e9f;

    for (uint32_t sy = 0; sy < h; ++sy) {
        for (uint32_t sx = 0; sx < w; ++sx) {
            const uint32_t offset = (sy * w + sx) * 4;
            uint32_t id = data[offset]
                        | (data[offset + 1] << 8)
                        | (data[offset + 2] << 16)
                        | (data[offset + 3] << 24);

            if (id == UINT32_MAX) continue;

            float dx = static_cast<float>(sx) - cx;
            float dy = static_cast<float>(sy) - cy;
            float dist = dx * dx + dy * dy;
            if (dist < bestDist) {
                bestDist = dist;
                bestEntity = id;
            }
        }
    }

    return bestEntity;
}

void EngineFrameRenderer::cleanupIdPickerResources()
{
    if (!m_device || !m_device->device) return;
    
    VkDevice device = m_device->device;
    VmaAllocator allocator = m_device->allocator;
    
    if (m_idPicker.stagingBuffer) {
        vmaDestroyBuffer(allocator, m_idPicker.stagingBuffer, m_idPicker.stagingAllocation);
        m_idPicker.stagingBuffer = VK_NULL_HANDLE;
    }
    
    if (m_idPicker.pipeline) {
        vkDestroyPipeline(device, m_idPicker.pipeline, nullptr);
        m_idPicker.pipeline = VK_NULL_HANDLE;
    }

    if (m_idPicker.pipelineBackface) {
        vkDestroyPipeline(device, m_idPicker.pipelineBackface, nullptr);
        m_idPicker.pipelineBackface = VK_NULL_HANDLE;
    }
    
    if (m_idPicker.pipelineLayout) {
        vkDestroyPipelineLayout(device, m_idPicker.pipelineLayout, nullptr);
        m_idPicker.pipelineLayout = VK_NULL_HANDLE;
    }
    
    if (m_idPicker.framebuffer) {
        vkDestroyFramebuffer(device, m_idPicker.framebuffer, nullptr);
        m_idPicker.framebuffer = VK_NULL_HANDLE;
    }
    
    if (m_idPicker.renderPass) {
        vkDestroyRenderPass(device, m_idPicker.renderPass, nullptr);
        m_idPicker.renderPass = VK_NULL_HANDLE;
    }
    
    if (m_idPicker.colorImageView) {
        vkDestroyImageView(device, m_idPicker.colorImageView, nullptr);
        m_idPicker.colorImageView = VK_NULL_HANDLE;
    }
    
    if (m_idPicker.colorImage) {
        vmaDestroyImage(allocator, m_idPicker.colorImage, m_idPicker.colorAllocation);
        m_idPicker.colorImage = VK_NULL_HANDLE;
    }
    
    if (m_idPicker.depthImageView) {
        vkDestroyImageView(device, m_idPicker.depthImageView, nullptr);
        m_idPicker.depthImageView = VK_NULL_HANDLE;
    }
    
    if (m_idPicker.depthImage) {
        vmaDestroyImage(allocator, m_idPicker.depthImage, m_idPicker.depthAllocation);
        m_idPicker.depthImage = VK_NULL_HANDLE;
    }
    
    m_idPicker.initialized = false;
    m_idPicker.mappedStagingBuffer = nullptr;
    m_idPicker.pickCopyRequested = false;
    m_idPicker.pickReadPending = false;
    m_idPicker.pickJustCompleted = false;
}

namespace {
bool IsEightBitColour(VkFormat format, bool& bgra)
{
    bgra = format == VK_FORMAT_B8G8R8A8_SRGB || format == VK_FORMAT_B8G8R8A8_UNORM;
    return bgra || format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_R8G8B8A8_UNORM;
}
} // namespace

void EngineFrameRenderer::SetCameraViews(std::vector<CameraViewRequest> views)
{
    if (views.size() > kMaxCameraViews) views.resize(kMaxCameraViews);
    for (CameraViewRequest& view : views) {
        view.width = std::min(view.width, 4096u);
        view.height = std::min(view.height, 4096u);
    }
    m_cameraViewRequests = std::move(views);
}

bool EngineFrameRenderer::TakeCameraViewPixels(uint64_t id, CameraViewPixels& out)
{
    const auto it = m_cameraViewPixels.find(id);
    if (it == m_cameraViewPixels.end()) return false;
    out = std::move(it->second);
    m_cameraViewPixels.erase(it);
    return true;
}

/// Everything one view owns changes places with the main view's, so the same code draws either: its target, camera,
/// uniforms and descriptor sets, what it culls and draws, and its post processing. What the scene owns (instance
/// rows, materials, parameters, textures, meshes, shadow maps, probes) is shared.
void EngineFrameRenderer::swapCameraViewState(CameraViewTarget& view)
{
    if (m_outerSwapchain) {
        m_swapchain = m_outerSwapchain;
        m_outerSwapchain = nullptr;
    } else {
        m_outerSwapchain = m_swapchain;
        m_swapchain = view.frame.get();
    }
    std::swap(m_view, view.state);
    std::swap(m_bloom, view.bloom);
    std::swap(m_toneMap, view.toneMap);
    std::swap(m_history, view.history);
    std::swap(m_uniformBuffers, view.uniformBuffers);
    std::swap(m_lightingBuffers, view.lightingBuffers);
    std::swap(m_descriptorSets, view.descriptorSets);
    std::swap(m_skybox.descriptorSets, view.skyboxSets);
    std::swap(m_mainVisibility, view.visibility);
    std::swap(m_mainVisibilityCulls, view.visibilityCulls);
    std::swap(m_drawLists.main, view.batches);
    std::swap(m_drawLists.translucent, view.translucent);
    std::swap(m_drawLists.viewModelRebase, view.viewModelRebase);
}

FrameRenderConfig EngineFrameRenderer::cameraViewConfig(const FrameRenderConfig& config) const
{
    FrameRenderConfig view; // no editor overlays, nothing hidden in the editor only
    view.renderSkybox = config.renderSkybox;
    view.renderShadows = config.renderShadows;
    view.clearColorR = config.clearColorR;
    view.clearColorG = config.clearColorG;
    view.clearColorB = config.clearColorB;
    return view;
}

bool EngineFrameRenderer::ensureCameraViewTarget(CameraViewTarget& view, uint32_t width, uint32_t height)
{
    const uint32_t imageCount = static_cast<uint32_t>(m_swapchain->images.size());
    if (view.frame && view.frame->extent.width == width && view.frame->extent.height == height &&
        view.frame->images.size() == imageCount && view.frame->format == m_swapchain->format &&
        view.frame->hdrFormat == m_swapchain->hdrFormat &&
        (view.bloom.image != VK_NULL_HANDLE) == (m_bloom.image != VK_NULL_HANDLE) &&
        view.history.Exists() == m_history.Exists()) {
        return true;
    }
    if (view.frame) {
        vkDeviceWaitIdle(m_device->device); // resizing a preview is rare; frames in flight may still read it
        destroyCameraViewTarget(view);
    }
    auto frame = std::make_unique<VulkanSwapchain>();
    frame->hdrFormat = m_swapchain->hdrFormat;
    try {
        frame->InitOffscreen(m_device->physicalDevice, m_device->device, m_device->allocator, m_swapchain->format,
                             width, height, imageCount);
        view.uniformBuffers.resize(imageCount);
        view.lightingBuffers.resize(imageCount);
        for (uint32_t image = 0; image < imageCount; ++image) {
            view.uniformBuffers[image].Create(m_device->allocator, sizeof(UniformBufferObject),
                                              VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VMA_MEMORY_USAGE_CPU_TO_GPU);
            view.lightingBuffers[image].Create(m_device->allocator, sizeof(LightingUBO),
                                               VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VMA_MEMORY_USAGE_CPU_TO_GPU);
        }
    } catch (const std::exception& e) {
        std::cerr << "[EngineFrameRenderer] Failed to create a camera view: " << e.what() << "\n";
        frame->Cleanup();
        destroyCameraViewTarget(view);
        return false;
    }
    view.frame = std::move(frame);
    swapCameraViewState(view);
    const bool toneMapped = createToneMapResources();
    swapCameraViewState(view);
    if (!toneMapped || !createCameraViewDescriptorSets(view, imageCount)) {
        std::cerr << "[EngineFrameRenderer] Failed to create a camera view's resources\n";
        destroyCameraViewTarget(view);
        return false;
    }
    return true;
}

void EngineFrameRenderer::destroyCameraViewTarget(CameraViewTarget& view)
{
    if (view.frame) {
        swapCameraViewState(view);
        cleanupToneMapResources();
        swapCameraViewState(view);
        view.frame->Cleanup();
        view.frame.reset();
    }
    for (auto& buffer : view.uniformBuffers) buffer.Destroy(m_device->allocator);
    for (auto& buffer : view.lightingBuffers) buffer.Destroy(m_device->allocator);
    if (view.descriptorPool) vkDestroyDescriptorPool(m_device->device, view.descriptorPool, nullptr);
    for (auto& readback : view.readback) {
        readback.buffer.Destroy(m_device->allocator);
    }
    view = CameraViewTarget{};
}

bool EngineFrameRenderer::createCameraViewDescriptorSets(CameraViewTarget& view, uint32_t imageCount)
{
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, imageCount * 3}, // camera, lighting; the skybox's camera
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, imageCount},
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, imageCount * (kMaxMaterialTextureSlots + 4 + 1)},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, imageCount * 5}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = imageCount * 2;
    poolInfo.poolSizeCount = static_cast<uint32_t>(std::size(sizes));
    poolInfo.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(m_device->device, &poolInfo, nullptr, &view.descriptorPool) != VK_SUCCESS) return false;
    auto allocate = [&](VkDescriptorSetLayout layout, std::vector<VkDescriptorSet>& sets) {
        const std::vector<VkDescriptorSetLayout> layouts(imageCount, layout);
        VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        info.descriptorPool = view.descriptorPool;
        info.descriptorSetCount = imageCount;
        info.pSetLayouts = layouts.data();
        sets.resize(imageCount);
        return vkAllocateDescriptorSets(m_device->device, &info, sets.data()) == VK_SUCCESS;
    };
    return allocate(m_pipeline->descriptorSetLayout, view.descriptorSets) &&
           (!m_skybox.initialized || allocate(m_skybox.descriptorLayout, view.skyboxSets));
}

void EngineFrameRenderer::writeCameraViewDescriptors(uint32_t imageIndex)
{
    const VkDescriptorSet source = m_descriptorSets[imageIndex];
    forEachCameraView([&](const CameraViewRequest&, CameraViewTarget&) {
        const VkDescriptorBufferInfo camera{m_uniformBuffers[imageIndex].buffer, 0, sizeof(UniformBufferObject)};
        const VkDescriptorBufferInfo lighting{m_lightingBuffers[imageIndex].buffer, 0, sizeof(LightingUBO)};
        VkWriteDescriptorSet writes[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = m_descriptorSets[imageIndex];
            writes[i].dstBinding = i == 0 ? 0 : 2;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            writes[i].pBufferInfo = i == 0 ? &camera : &lighting;
        }
        writeHistoryDescriptor(m_descriptorSets[imageIndex]);
        // Copied from the main view's set every frame, so whatever changed there (textures, grown buffers, shadow
        // maps) can never be missed here.
        const uint32_t bindings[] = {1, 3, 4, 5, 6, 7, 8, 9, 11, 12};
        VkCopyDescriptorSet copies[std::size(bindings)]{};
        for (size_t i = 0; i < std::size(bindings); ++i) {
            copies[i].sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
            copies[i].srcSet = source;
            copies[i].dstSet = m_descriptorSets[imageIndex];
            copies[i].srcBinding = copies[i].dstBinding = bindings[i];
            copies[i].descriptorCount = bindings[i] == 3 ? kMaxMaterialTextureSlots : 1;
        }
        vkUpdateDescriptorSets(m_device->device, 2, writes, static_cast<uint32_t>(std::size(copies)), copies);
    });
}

void EngineFrameRenderer::destroyCameraViews()
{
    for (CameraViewTarget& view : m_cameraViewTargets) destroyCameraViewTarget(view);
    m_cameraViewPixels.clear();
}

void EngineFrameRenderer::prepareCameraViews()
{
    // This frame's fence has signalled, so readbacks recorded with it are complete.
    for (CameraViewTarget& view : m_cameraViewTargets) {
        auto& readback = view.readback[m_currentFrame];
        if (!readback.pending) continue;
        readback.pending = false;
        bool bgra = false;
        void* mapped = nullptr;
        if (!view.frame || !IsEightBitColour(view.frame->format, bgra) ||
            vmaMapMemory(m_device->allocator, readback.buffer.allocation, &mapped) != VK_SUCCESS) {
            continue;
        }
        vmaInvalidateAllocation(m_device->allocator, readback.buffer.allocation, 0, VK_WHOLE_SIZE);
        CameraViewPixels& pixels = m_cameraViewPixels[readback.id];
        pixels.width = readback.width;
        pixels.height = readback.height;
        const auto* source = static_cast<const uint8_t*>(mapped);
        pixels.rgba.assign(source, source + static_cast<size_t>(readback.width) * readback.height * 4);
        vmaUnmapMemory(m_device->allocator, readback.buffer.allocation);
        for (size_t i = 0; i < pixels.rgba.size(); i += 4) {
            if (bgra) std::swap(pixels.rgba[i], pixels.rgba[i + 2]);
            pixels.rgba[i + 3] = 255;
        }
    }
    for (size_t i = 0; i < m_cameraViewTargets.size(); ++i) {
        CameraViewTarget& view = m_cameraViewTargets[i];
        const CameraViewRequest* request = i < m_cameraViewRequests.size() ? &m_cameraViewRequests[i] : nullptr;
        if (request && request->width && request->height) {
            if (ensureCameraViewTarget(view, request->width, request->height)) view.lastUsedFrame = m_frameSerial;
        } else if (view.frame && m_frameSerial - view.lastUsedFrame > kCameraViewIdleFrames) {
            destroyCameraViewTarget(view); // no frame still in flight can be reading it
        }
    }
}

void EngineFrameRenderer::recordCameraViews(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene,
                                            const FrameRenderConfig& viewConfig)
{
    if (!scene) return;
    const FrameStats stats = m_lastFrameStats; // the main view's
    bool recorded = false;
    forEachCameraView([&](const CameraViewRequest& request, CameraViewTarget& view) {
        recorded = true;
        recordMainPass(cmd, imageIndex, scene, viewConfig);

        VkImageMemoryBarrier toCopy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        toCopy.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        toCopy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        toCopy.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        toCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toCopy.srcQueueFamilyIndex = toCopy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toCopy.image = m_swapchain->images[imageIndex];
        toCopy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &toCopy);

        bool bgra = false;
        if (request.readback && IsEightBitColour(m_swapchain->format, bgra)) {
            auto& readback = view.readback[m_currentFrame];
            if (!readback.buffer.buffer) {
                try {
                    readback.buffer.Create(m_device->allocator, static_cast<VkDeviceSize>(request.width) * request.height * 4,
                                           VK_BUFFER_USAGE_TRANSFER_DST_BIT, VMA_MEMORY_USAGE_GPU_TO_CPU);
                } catch (const std::exception& e) {
                    std::cerr << "[EngineFrameRenderer] Failed to create a camera view's readback: " << e.what() << "\n";
                    return;
                }
            }
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {request.width, request.height, 1};
            vkCmdCopyImageToBuffer(cmd, toCopy.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer.buffer, 1,
                                   &region);
            readback.pending = true;
            readback.id = request.id;
            readback.width = request.width;
            readback.height = request.height;
        }
    });
    m_lastFrameStats = stats;
    if (recorded) m_gpuTimer.Mark(cmd, GpuPass::CameraViews);
}

void EngineFrameRenderer::recordCameraViewOverlays(VkCommandBuffer cmd, uint32_t imageIndex)
{
    if (!m_swapchain->supportsCopyInto) return;
    const VkImage target = m_swapchain->images[imageIndex];
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = target;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    bool copied = false;
    for (size_t i = 0; i < m_cameraViewRequests.size(); ++i) {
        const CameraViewRequest& request = m_cameraViewRequests[i];
        const CameraViewTarget& view = m_cameraViewTargets[i];
        if (!request.overlay || !request.width || !request.height || !view.frame) continue;
        const int32_t x0 = std::max(request.overlayX, 0), y0 = std::max(request.overlayY, 0);
        const int32_t x1 = std::min(request.overlayX + static_cast<int32_t>(request.width),
                                    static_cast<int32_t>(m_swapchain->extent.width));
        const int32_t y1 = std::min(request.overlayY + static_cast<int32_t>(request.height),
                                    static_cast<int32_t>(m_swapchain->extent.height));
        if (x1 <= x0 || y1 <= y0) continue;
        if (!copied) {
            barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 0, 0, nullptr, 0, nullptr, 1, &barrier);
            copied = true;
        }
        VkImageCopy region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.dstSubresource = region.srcSubresource;
        region.srcOffset = {x0 - request.overlayX, y0 - request.overlayY, 0};
        region.dstOffset = {x0, y0, 0};
        region.extent = {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0), 1};
        vkCmdCopyImage(cmd, view.frame->images[imageIndex], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }
    if (!copied) return;
    // Back to presentable; a frame capture recorded next copies from it.
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr,
                         0, nullptr, 1, &barrier);
}

} // namespace Hephaestus

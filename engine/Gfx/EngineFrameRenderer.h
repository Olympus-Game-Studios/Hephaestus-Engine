/**
 * @file EngineFrameRenderer.h
 * @brief Shared frame rendering system for both GLFW and Qt editor paths.
 * 
 * This class encapsulates the per-frame rendering logic extracted from main.cpp,
 * allowing both the legacy GLFW renderer and the Qt editor to use identical
 * rendering code. The renderer handles:
 * - Scene mesh rendering with materials
 * - Skybox/environment rendering
 * - Shadow map generation
 * - Selection outlines (editor)
 * - Gizmo rendering (editor)
 * - Billboards for lights (editor)
 */

#pragma once

#include "MaterialTextureSlots.h"

#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>
#include <vector>
#include <memory>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <chrono>
#include <deque>
#include <filesystem>
#include <optional>

#include "VulkanPipeline.h"
#include "VulkanBuffer.h"
#include "VulkanTexture.h"
#include "EditorIcon.h"
#include "OverlayRenderer.h"
#include <array>
#include "VulkanGizmo.h"
#include "VulkanLightGizmo.h"
#include "SkyIrradiance.h"
#include "EnvironmentResources.h"
#include "ProbeBake.h"
#include "ProbeGI.h"
#include "StandardMaterialCompiler.h"
#include "TemporalResolve.h"
#include "FsrUpscaler.h"
#include "LightGrid.h"
#include "EmissiveLights.h"
#include "LocalShadowTiles.h"
#include "NearestLights.h"
#include "MotionVectors.h"
#include "PostEffects.h"
#include "RenderProfiling.h"
#include "../Assets/CompiledMaterialShader.h"
#include "../Assets/DerivedDataCache.h"
#include "../Assets/MeshAsset.h"
#include "../Core/BackgroundJobs.h"
#include "../Material/MaterialAssetLibrary.h"
#include "RenderTypes.h"
#include "../Core/EditorDebugDraw.h"
#include "../Render/FramePicture.h"
#include "../Render/RenderBatching.h"
#include "../Render/RenderMaterialRegistry.h"
#include "../Render/RenderPreparation.h"
#include "../Render/RenderScene.h"
#include "../Render/Renderer.h"
#include "GpuMeshLibrary.h"

// Forward declarations
class VulkanDevice;
class VulkanSwapchain;
class VulkanPipeline;


namespace Hephaestus {


/// What sets one Standard renderer apart from the other on the shared core. Fixed for a renderer's life; everything a
/// user can change is a RendererQualitySettings value instead.
struct StandardFeatures {
    const RendererProfile& (*profile)();
    bool rayTracing;      ///< hardware ray queries, where the device, the settings and the scene use them
    bool fastShadows;     ///< shadow maps filtered with four gathers, without penumbra search or cascade cross-fade
    bool nearestLights;   ///< scenes with too many lights keep the nearest, not the first
};
/// PBR with the full shadow filter, penumbrae and optional ray tracing.
const StandardFeatures& StandardFidelityFeatures();
/// The same materials and scene for frame rate and memory (docs/universal-rendering/STANDARD_PERFORMANCE_ARCHITECTURE.md).
const StandardFeatures& StandardPerformanceFeatures();

/**
 * @brief The shared core of the Standard renderers behind the Renderer interface; StandardFeatures makes it Standard
 * Fidelity or Standard Performance.
 *
 * Hosts use it through Renderer and RendererEditorFeatures. The rest of its public surface is Standard's own
 * diagnostics (RendererDiagnostics reads it) and is not part of the interface.
 */
class EngineFrameRenderer final : public Renderer, public RendererEditorFeatures {
public:
    explicit EngineFrameRenderer(const StandardFeatures& features = StandardFidelityFeatures());
    ~EngineFrameRenderer() override;

    // Non-copyable
    EngineFrameRenderer(const EngineFrameRenderer&) = delete;
    EngineFrameRenderer& operator=(const EngineFrameRenderer&) = delete;

    // --- Renderer ---
    const RendererProfile& Profile() const override { return m_features.profile(); }
    bool Init(const RendererCreateInfo& info) override;
    void Shutdown() override;
    bool IsInitialized() const override { return m_initialized; }
    bool HasDeviceLost() const override { return m_deviceLost; }

    void SetProjectRoot(const std::string& root) override;
    const std::string& GetProjectRoot() const override { return m_projectRoot; }
    /**
     * @brief Prepares what the scene's records need before they are drawn: loads the material assets and compiled
     * graph programs they name and builds the programs' pipelines (in parallel). Hosts call it while loading a scene,
     * after synchronizing it, so the first frames do not build them. RenderFrame prepares anything new (spawned
     * records, edited materials, hot reloads, shader overrides, swapchain recreation) the same way before it
     * records; HEPHAESTUS_PIPELINE_PREPARE=0 turns preparation off (pipelines are then built at first draw).
     * @return Milliseconds spent.
     */
    double PrepareScene(const RenderScene& scene, bool playing = true) override;
    GpuMeshLibrary& Meshes() override { return m_meshes; }
    const GpuMeshLibrary& Meshes() const override { return m_meshes; }
    const std::shared_ptr<Hephaestus::MaterialStore>& Materials() const override { return m_materialStore; }
    /// Textures already loaded are reloaded at the new size, so this waits for the GPU to go idle when anything
    /// changes.
    void SetMaxMaterialTextureSize(uint32_t pixels) override;
    uint32_t GetMaxMaterialTextureSize() const override { return m_maxMaterialTextureSize; }

    const RendererQualitySettings& GetQuality() const override { return m_quality; }
    void SetQuality(const RendererQualitySettings& quality) override;
    UpscalingStatus GetUpscalingStatus() const override;

    void SetDerivedDataRoot(const std::filesystem::path& root, bool writable) override;
    void SetEnvironmentCacheRoot(const std::filesystem::path& root) override;
    void SetPreparers(Hephaestus::TexturePreparer texture, EnvironmentCompressor environment) override
    {
        m_texturePreparer = texture;
        m_environmentCompressor = environment;
    }
    void SetAsyncResources(bool enabled) override { m_asyncResources = enabled; }
    void SetUploadBudgetMs(double ms) override { m_uploadBudgetMs = ms; }
    size_t RequestSceneResources(const RenderScene& scene, size_t from = 0, double budgetMs = 1.0e30) override;
    size_t PendingResources() const override;
    void PumpResources(const RenderScene* scene, const FrameRenderConfig& config) override;
    std::vector<MaterialTextureInfo> MaterialTextures() const override;
    size_t EnvironmentGpuBytes() const override { return m_skybox.gpuBytes; }

    IOverlayRenderer* SetOverlayRenderer(std::unique_ptr<IOverlayRenderer> overlay) override;
    IOverlayRenderer* GetOverlayRenderer() const override { return m_uiOverlay.get(); }
    /// Every pass reads the render scene; none reads the ECS.
    bool RenderFrame(const RenderScene* scene, const RenderCamera& camera, const FrameRenderConfig& config,
                     float deltaTime) override;
    double PacedFrameSeconds() const override { return m_pacedFrameSeconds; }
    void SetScopeLens(const ScopeLens& lens) override { m_scopeLens = lens; }
    const ScopeLens& GetScopeLens() const { return m_scopeLens; }

    void OnResize(uint32_t width, uint32_t height) override;
    bool RequestFrameCapture(std::string& outError) override;
    bool PollFrameCapture(RendererFrameCapture& out, std::string& outError) override;
    void CancelFrameCapture() override;
    bool HasPendingScreenshots() const override;

    const FrameStats& GetLastFrameStats() const override { return m_lastFrameStats; }
    uint64_t RenderedFrameCount() const override { return m_renderedFrameCount; }
    const FrameSample* LatestGpuSample() const override { return m_frameHistory.Find(m_latestGpuFrame); }
    nlohmann::json DescribeState(bool detailed) const override;
    nlohmann::json SummarizeProfile(uint64_t firstFrame, uint64_t frameCount) const override;
    RendererOptimizations GetOptimizations() const override
    {
        return {m_visibilityMode, m_shadowCullingMode, m_instancingEnabled, m_materialCacheEnabled};
    }
    void SetOptimizations(const RendererOptimizations& optimizations) override;

    RendererEditorFeatures* EditorFeatures() override { return m_editorOverlays ? this : nullptr; }

    // --- RendererEditorFeatures ---
    /// Queues a GPU pick at swapchain pixel coordinates (see QtEditorEngine toPixelCoords).
    uint32_t PickEntityAt(uint32_t screenX, uint32_t screenY) override;
    /// If a pick readback finished at the start of the last RenderFrame, the entity id once.
    bool TakeViewportPickResult(uint32_t& outEntityId) override;
    bool IsPickingAvailable() const override { return m_idPicker.initialized; }
    VulkanGizmo* GetGizmo() override { return &m_gizmo; }
    bool IsGizmoAvailable() const override { return m_gizmoInitialized; }
    void UpdateGizmoState(uint32_t selectedEntity, const Mat4& transform, const Mat4& viewMatrix,
                          const Mat4& projMatrix, const Vec3& cameraPos, int mode, int space) override;
    bool CheckGizmoHover(float screenX, float screenY, const Mat4& viewMatrix, const Mat4& projMatrix,
                         int& outAxis) override;
    /** True when a wireframe graphics pipeline was created (requires fillModeNonSolid). */
    bool SupportsWireframe() const override;
    /// The same program again with other textures keeps its pipelines.
    void SetMaterialShaderOverride(RenderId entityId, const CompiledMaterialShader* shader) override;
    // Editor only: packaged games keep no CPU copy. Extracts its own RenderScene from the scene, as an offline
    // consumer.
    ProbeBakeGeometry CollectProbeBakeGeometry(const RenderScene& scene) override;
    bool ProbeHardwareRayTracingAvailable() const override { return m_probeGI.HardwareRayTracingAvailable(); }
    void SetCameraViews(std::vector<CameraViewRequest> views) override;
    bool TakeCameraViewPixels(uint64_t id, CameraViewPixels& out) override;

    // --- Standard diagnostics and comparison switches (RendererDiagnostics, SetOptimizations) ---
    /// The optional render targets that exist now; 0 or false: not allocated.
    struct RenderTargets {
        uint32_t sunAtlas = 0;  ///< side in texels
        uint32_t localTile = 0; ///< one tile of the 8x4 spot and point shadow atlas
        bool probeSun = false;
        bool bloom = false;
        bool history = false;   ///< per view: two HDR images for temporal accumulation or screen-space reflections
        bool motion = false;    ///< motion vectors, for temporal accumulation, FSR 3.1 and motion blur
        FsrMode fsr = FsrMode::Off;
        bool post = false;      ///< depth of field and motion blur, while a camera of the scene asks for either
        bool operator==(const RenderTargets&) const = default;
    };
    const RenderTargets& AllocatedTargets() const { return m_targets; }
    VkExtent2D SceneExtent() const;
    /// Pipeline preparation totals since the renderer started, for diagnostics.
    struct PipelinePreparationInfo {
        bool enabled = true;
        int threads = -1;          ///< HEPHAESTUS_PIPELINE_PREPARE value; -1 automatic
        uint64_t passes = 0;       ///< preparations that built at least one pipeline set
        double totalMs = 0.0;      ///< all preparation, record scans included
        double buildMs = 0.0;      ///< graph pipeline set builds, summed over threads (prepared and draw-time)
        double longestSetMs = 0.0; ///< slowest single set
        uint64_t longestSetFrame = 0;
    };
    PipelinePreparationInfo GetPipelinePreparationInfo() const
    {
        return {m_pipelinePrepareThreads != 0, m_pipelinePrepareThreads, m_programStats.preparePasses,
                m_programStats.prepareMs, m_programStats.pipelineMs, m_programStats.longestSetMs,
                m_programStats.longestSetFrame};
    }

    /// Main-view camera culling of the main and ID passes (default spatial; HEPHAESTUS_VISIBILITY=off|linear|spatial
    /// at startup). Off draws every eligible record, for comparisons with identical camera and settings.
    Hephaestus::VisibilityMode GetVisibilityMode() const { return m_visibilityMode; }
    /// Automatic instancing of compatible draws (default on; HEPHAESTUS_INSTANCING=0 at startup turns it off).
    /// Off issues one draw per instance from the same rows, stream and order, for comparisons.
    bool GetInstancingEnabled() const { return m_instancingEnabled; }
    /// Per-view shadow caster culling of the cascade, spot and point face passes (default spatial;
    /// HEPHAESTUS_SHADOW_CULLING=off|linear|spatial at startup). Independent of main-view visibility and instancing.
    /// Off draws every caster in every cascade and every caster within a local light's range, as before culling.
    Hephaestus::VisibilityMode GetShadowCullingMode() const { return m_shadowCullingMode; }
    /// Persistent resolved materials (default on; HEPHAESTUS_MATERIAL_CACHE=0 at startup turns it off). Off resolves
    /// every record's materials and rebuilds their data every frame, as before the registry, for comparisons; the
    /// registry still deduplicates and uploads only changed entries.
    bool GetMaterialCacheEnabled() const { return m_materialCacheEnabled; }

    /// One shadow view of the last prepared frame (renderer.get_stats).
    struct ShadowViewStats {
        enum class Kind : uint8_t { Cascade, Spot, PointFace };
        Kind kind = Kind::Cascade;
        uint32_t index = 0;               ///< cascade, or face 0-5 (+X, -X, +Y, -Y, +Z, -Z)
        uint32_t tile = 0;                ///< local shadow atlas tile
        uint32_t eligibleRecords = 0;     ///< shadow caster records before this view's culling
        uint32_t keptRecords = 0;         ///< caster records this view kept
        uint32_t submittedInstances = 0;  ///< caster instances (mesh sections) drawn
        uint32_t batches = 0;
        uint32_t fallbackRecords = 0;     ///< records without usable bounds, always kept
        uint32_t boxesTested = 0;
        uint64_t triangles = 0;           ///< submitted, all instances
        float queryMs = 0.0f;             ///< volume setup and visibility query
        float batchMs = 0.0f;
    };
    const std::vector<ShadowViewStats>& LastShadowViews() const { return m_shadowViewStats; }

    VulkanDevice* GetDevice() const { return m_device; }
    VulkanSwapchain* GetSwapchain() const { return m_swapchain; }
    const FrameSampleHistory& FrameHistory() const { return m_frameHistory; }
    const GpuPassTimer& GpuTimer() const { return m_gpuTimer; }
    /** Most recent frame whose GPU timestamps have been read (0 when none). */
    uint64_t LatestGpuFrame() const { return m_latestGpuFrame; }
    VulkanPipeline* GetPipeline() const { return m_pipeline.get(); }
private:
    // Shadow resources
    struct ShadowMap {
        VkImage image = VK_NULL_HANDLE;
        VkImageView imageView = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkRenderPass renderPass = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        uint32_t resolution = 4096;
        bool IsValid() const { return image != VK_NULL_HANDLE; }
    };

    // Initialization helpers
    bool createPipeline();
    bool createSyncObjects();
    bool createCommandBuffers();
    bool createUniformBuffers();
    bool createDescriptorSets();
    bool createShadowResources();
    RenderTargets neededTargets(const RenderScene* scene) const;
    /// Creates what the scene needs (waiting for the GPU when something changes); exact also releases what it does not.
    void updateRenderTargets(const RenderScene* scene, bool exact);
    bool createShadowTarget(ShadowMap& map, uint32_t width, uint32_t height);
    void destroyShadowTarget(ShadowMap& map);
    void destroyShadowResources();
    void writeShadowDescriptors(size_t imageIndex);
    void writeBloomDescriptor();
    /// Makes what turns this view's scene into its picture (temporal history; the main view's motion vectors, FSR and
    /// post effects) match m_targets. The GPU must be done with it.
    void updatePictureResources();
    void releasePictureResources();
    /// Binding 10 of the view's set: its newest history result, or a placeholder.
    void writeHistoryDescriptor(VkDescriptorSet set);
    /// How this frame's scene becomes its picture, decided before anything is prepared.
    struct FramePicture {
        VkExtent2D scene{};              ///< drawn, at the targets' top left
        VkExtent2D resolved{};           ///< of the temporal result
        FsrMode fsr = FsrMode::Off;
        bool accumulate = false;
        Vec2 jitter{};                   ///< how far the scene is moved, in drawn pixels
    };
    FramePicture m_picture;              ///< the main view's
    bool m_scaled = false;               ///< Play and games: drawn at the render scale, jittered and upscaled
    float m_dynamicScale = 1.0f;
    uint32_t m_dynamicCooldown = 0;
    void beginPicture();
    FramePicture viewPicture() const;    ///< the current view's
    /// Whether the scene pass ends early, so something can read it before the tone map.
    bool splitsScenePass() const
    {
        return m_toneMap.bloomThisFrame || m_history.Exists() ||
               (!m_outerSwapchain && (m_fsr.Mode() != FsrMode::Off || m_post.Exists()));
    }
    /// What the tone map shows.
    struct ShownPicture {
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkExtent2D extent{};
    };
    /// Between the scene pass and the pass that resumes it: motion vectors, temporal accumulation, upscaling and the
    /// camera's lens.
    ShownPicture recordPicture(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene);
    /// The viewports of the depth layers (MainDepthLayer) of a scene drawn at this size.
    std::array<VkViewport, 3> layerViewports(VkExtent2D scene) const;
    /// 0 off, 1 mirror, 2 glossy: ray-traced reflections as this device and quality run them.
    uint32_t rayReflectionMode() const;
    bool screenSpaceReflectionsWanted() const { return m_quality.screenSpaceReflections && rayReflectionMode() == 0; }
    /// The surface shaders are built with these terms compiled in only while a setting uses one of them.
    bool extendedLightingWanted() const;
    Cell probeGridCounts() const;
    bool createBillboardResources();
    bool createSkinnedBoneLayout();
    bool createSkinnedMainPipelines();
    bool createSkinnedShadowPipeline();
    bool createSkinnedOutlinePipeline();
    bool createSkinnedIdPipelines();
    void cleanupSkinnedGraphicsPipelines();
    void cleanupSkinnedResources();
    void allocateSkinnedBoneDescriptor(MeshGPU& mesh);
    VkDescriptorSet resolveSkinnedBoneSet(const RenderObject& object, const MeshGPU& mesh);
    /// The pose the last frame drew this object in, once resolveSkinnedBoneSet gave this frame's; changed: it differs.
    VkDescriptorSet previousBoneSet(const RenderObject& object, VkDescriptorSet current, bool& changed) const;
    void destroyCharacterBonePalettes();
    VkPipeline getSkinnedPipeline(bool backfaceCulling, bool wireframe) const;

    // Per-frame helpers
    void updateCameraUBO(uint32_t imageIndex, const RenderScene* scene, const RenderCamera& camera,
                         const FrameRenderConfig& config);
    void updateLightingUBO(uint32_t imageIndex, const RenderScene* scene, const RenderCamera& camera, bool playing,
                           float deltaTime);
    /// The ray-traced scene, brought up to date: only records the last synchronization changed are read again, unless
    /// something happened that can change any of them.
    Hephaestus::ProbeTraceScene& traceScene(const RenderScene& scene);
    void traceObject(const RenderScene& scene, const RenderObject& object);
    void dropTracedObject(uint32_t index);
    struct TracedObject {
        uint32_t generation = 0; ///< of the record; 0: none
        uint32_t first = 0, count = 0; ///< its places in m_traceScene.instances
        uint64_t contentSync = 0;
    };
    struct TraceSources {
        uint64_t scene = 0, generation = 0, meshes = 0, materials = 0;
        bool operator==(const TraceSources&) const = default;
    };
    Hephaestus::ProbeTraceScene m_traceScene;
    std::vector<TracedObject> m_tracedObjects;                 ///< by RenderObjectId::index
    std::vector<Hephaestus::RenderObjectId> m_tracedSkinned;   ///< owners of m_traceScene.skinned
    TraceSources m_traceSources;
    uint64_t m_traceSync = 0;  ///< RenderScene::SyncSerial the scene is of; 0: none
    size_t m_tracedCount = 0, m_unusedPlaces = 0;
    /// Every point and spot light of the frame (points first) and the world grid that finds them, per swapchain image:
    /// set 0 bindings 11 and 12, shared by every view.
    struct LightGridBuffers {
        VulkanBuffer lights, cells;
        void* lightsMapped = nullptr;
        void* cellsMapped = nullptr;
        VkDeviceSize lightsBytes = 0, cellsBytes = 0;
        uint64_t lightsVersion = 0, cellsVersion = 0; ///< what the buffers hold (m_gridLightsVersion, m_gridCellsVersion)
    };
    std::vector<LightGridBuffers> m_lightGrids;
    std::vector<GridLight> m_gridLights; ///< this frame's
    std::vector<Vec4> m_gridBounds;      ///< their spheres, in the same order
    // What the versions stand for. Built and uploaded again only when this frame's lights differ, whatever changed them.
    LightGrid m_lightGrid;
    std::vector<GridLight> m_lastGridLights;
    std::vector<Vec4> m_lastGridBounds;
    uint64_t m_gridLightsVersion = 0, m_gridCellsVersion = 0;
    bool growLightGrid(uint32_t imageIndex, VkDeviceSize lights, VkDeviceSize cells);
    void writeLightGrid(uint32_t imageIndex, struct LightingUBO& lighting);
    LightView lightView(const RenderCamera& camera) const;
    /// The lights of glowing meshes, up to date with the scene (empty until a material that lights its surroundings is
    /// drawn, so other scenes never look for them).
    const std::vector<GridLight>& glowingLights(const RenderScene& scene, bool playing);
    EmissiveLights m_emissiveLights;
    bool m_materialsGlow = false; ///< a material with MaterialUBO::emissiveLight has been compiled
    /// The cascades of the first enabled, shadow-casting directional light for this camera (m_shadowCascadeVP), or
    /// false when there is none. Computed once per frame, before draw lists are prepared, so culling and drawing
    /// use the same matrices.
    bool computeShadowCascades(const RenderScene& scene, const RenderCamera& camera);
    Mat4 m_shadowCascadeVP[CSM_CASCADE_COUNT];
    float m_shadowCascadeSplits[CSM_CASCADE_COUNT + 1] = {};
    float m_shadowCascadeRadius[CSM_CASCADE_COUNT] = {};
    Vec3 m_shadowLightDirection;
    float m_shadowNormalBias = 0.0f;
    bool m_hasShadowCascades = false;
    struct { uint32_t points = 0, spots = 0, areas = 0, glowing = 0, dropped = 0; } m_lightCounts; // the main view's, for diagnostics
    // The cascade matrices and splits the lighting uniforms hold (what the shaders sample with), set by
    // updateLightingUBO. Receiver-based cascade culling needs them to equal the matrices the cascades are drawn with.
    Mat4 m_sampledCascadeVP[CSM_CASCADE_COUNT];
    float m_sampledCascadeSplits[CSM_CASCADE_COUNT] = {};
    bool m_sampledCascadesValid = false;
    void recordShadowPass(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene, const RenderCamera& camera,
                          const FrameRenderConfig& config);
    void recordMainPass(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene, 
                        const FrameRenderConfig& config);
    void recordBillboards(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene);
    void recordLightGizmos(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene,
                           const FrameRenderConfig& config);
    bool recordOutlineMask(VkCommandBuffer cmd, uint32_t imageIndex);
    void recordOutlines(VkCommandBuffer cmd);
    void recordGrid(VkCommandBuffer cmd, uint32_t imageIndex, const FrameRenderConfig& config);
    void recordDebugOverlay(VkCommandBuffer cmd, uint32_t imageIndex, const FrameRenderConfig& config);
    void recordHUIOverlay(VkCommandBuffer cmd, uint32_t imageIndex);
    bool createUIResources();
    bool createGridResources();
    bool createDebugOverlayResources();
    bool createToneMapResources();
    void cleanupToneMapResources();
    void recordToneMap(VkCommandBuffer cmd, const RenderScene* scene, uint32_t imageIndex);
    bool createBloomResources();
    void cleanupBloomResources();
    bool bloomEnabled(const RenderScene* scene);
    void recordBloom(VkCommandBuffer cmd, const RenderEnvironment::PostProcess& post);
    bool createOutlineResources();
    bool createOutlineMask();
    void cleanupOutlineResources();
    
    // ID picking helpers
    bool createIdPickerResources();
    void recordIdPass(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene,
                      const FrameRenderConfig& config);
    void cleanupIdPickerResources();
    uint32_t resolvePickRegion() const;
    
    // Gizmo helpers (Editor only)
    bool createGizmoResources();
    void cleanupGizmoResources();
    bool createLightGizmoResources();
    void cleanupLightGizmoResources();

    // Cleanup helpers
    void cleanupDebugOverlayResources();
    void cleanupSwapchainResources();
    void cleanupBillboardResources();
    void destroyAllResources();

private:
    const StandardFeatures& m_features;
    RendererQualitySettings m_quality;
    RenderTargets m_targets;
    bool m_targetsStale = false;       // a quality change: bring the targets in line before the next frame
    bool m_rayTracingStarted = false;  // the shaders and device structures were chosen with ray tracing
    int cascadeCount() const { return std::clamp(static_cast<int>(m_quality.sunShadowCascades), 1, CSM_CASCADE_COUNT); }

    bool m_initialized = false;
    bool m_swapchainDirty = false;
    bool m_deviceLost = false;
    uint32_t m_pendingWidth = 0;
    uint32_t m_pendingHeight = 0;

    // External resources (not owned)
    VulkanDevice* m_device = nullptr;
    VulkanSwapchain* m_swapchain = nullptr;

    // Runtime HUI overlay (Vulkan backend for the packaged game UI)
    std::unique_ptr<IOverlayRenderer> m_uiOverlay;

    // Owned resources
    std::unique_ptr<VulkanPipeline> m_pipeline;

    // Frame timing
    static constexpr int MAX_FRAMES_IN_FLIGHT = 2;
    uint32_t m_currentFrame = 0;
    uint64_t m_renderedFrameCount = 0;
    struct CaptureReadback {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        uint32_t width = 0, height = 0;
        uint64_t frame = 0;
        VkFence fence = VK_NULL_HANDLE;
        bool requested = false, submitted = false, cancelled = false;
        std::vector<uint8_t> pixels;
        std::string error;
    } m_capture;
    void finishCapture();

    // Synchronization
    std::vector<VkSemaphore> m_imageAvailableSemaphores;
    std::vector<VkSemaphore> m_renderFinishedSemaphores;
    std::vector<VkFence> m_inFlightFences;
    std::vector<VkFence> m_imagesInFlight;

    // Command buffers
    std::vector<VkCommandBuffer> m_commandBuffers;

    // Uniform buffers
    std::vector<VulkanBuffer> m_uniformBuffers;      // Camera UBO
    std::vector<VulkanBuffer> m_lightingBuffers;     // Lighting UBO
    std::vector<VulkanBuffer> m_materialBuffers;     // Dynamic material UBO

    // Descriptor pool and sets
    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_descriptorSets;

    // Dummy texture for unbound slots
    VulkanTexture m_dummyTexture;

    // Meshes records draw (shared service; this renderer drives its retirement and attaches bone sets)
    GpuMeshLibrary m_meshes;

    struct SkinnedPass {
        bool layoutReady = false;
        VkDescriptorSetLayout boneSetLayout = VK_NULL_HANDLE;
        VkDescriptorPool bonePool = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipeline pipelineBackface = VK_NULL_HANDLE;
        VkPipeline pipelineWireframe = VK_NULL_HANDLE;
        VkPipeline pipelineWireframeBackface = VK_NULL_HANDLE;
        VkPipelineLayout shadowLayout = VK_NULL_HANDLE;
        VkPipeline shadowPipeline = VK_NULL_HANDLE;
        VkPipeline outlineMaskPipeline = VK_NULL_HANDLE;
        VkPipelineLayout idLayout = VK_NULL_HANDLE;
        VkPipeline idPipeline = VK_NULL_HANDLE;
        VkPipeline idPipelineBackface = VK_NULL_HANDLE;
    };
    SkinnedPass m_skinned;

    // One palette per frame in flight: a frame still on the GPU keeps reading its own pose while the next is written.
    // Keyed by RenderObjectId::Key(); a buffer is rewritten only when its object's pose version moved on.
    // While motion vectors are drawn there is one more, so the last frame's pose can be read beside this frame's.
    static constexpr int kBoneSlots = MAX_FRAMES_IN_FLIGHT + 1;
    struct CharacterBoneGpu {
        VulkanBuffer buffers[kBoneSlots];
        VkDescriptorSet sets[kBoneSlots] = {};
        uint64_t writtenVersion[kBoneSlots] = {};
        uint64_t lastUsedFrame = 0;
        uint64_t previousUsedFrame = 0; // the frame before lastUsedFrame that used it
    };
    uint32_t m_boneSlot = 0, m_previousBoneSlot = 0; // this frame's and the last frame's
    std::unordered_map<uint64_t, CharacterBoneGpu> m_characterBonePalettes;
    // Renderer-owned derived state per render object: generation of the object whose hidden-mesh textures were
    // loaded, by RenderObjectId::index.
    uint64_t m_frameSerial = 0;
    // Main-view visibility for this frame (computed after the camera uniforms, read by the main and ID passes).
    Hephaestus::VisibilityMode m_visibilityMode = Hephaestus::VisibilityMode::Spatial;
    Hephaestus::RenderVisibilitySet m_mainVisibility;
    bool m_mainVisibilityCulls = false;
    struct MainVisibilityStats {
        Hephaestus::VisibilityQueryStats query;
        Hephaestus::VisibilityMode mode = Hephaestus::VisibilityMode::Off;
        uint32_t eligible = 0;
        uint32_t culled = 0;
        uint32_t culledDraws = 0;
        uint64_t culledTriangles = 0;
        uint32_t mainDraws = 0;
        uint64_t mainTriangles = 0;
    } m_frameVisibility;
    bool mainViewCulls(const Hephaestus::RenderObject& object) const;
    std::chrono::steady_clock::time_point m_lastPacedTime{};
    bool m_hasPacedTime = false;
    double m_pacedFrameSeconds = 0.0;
    void releaseCharacterBonePalette(CharacterBoneGpu& gpu);

    // Material texture slots
    struct MaterialTextureSlot {
        bool valid = false;
        VulkanTexture texture;
        VkDescriptorImageInfo descriptor{};
        std::string key;
        std::string resolvedPath;
        Hephaestus::TextureUsage usage = Hephaestus::TextureUsage::Colour;
        bool prepared = false; // uploaded as the asset pipeline prepared it (else decoded from the file)
        uint64_t lastUsedFrame = 0; // the frame that last looked it up
    };
    // A texture whose slot was given to another, destroyed once every swapchain image's descriptors were rewritten
    // and no frame in flight can read it.
    struct RetiredTexture {
        VulkanTexture texture;
        uint64_t lastUsedFrame = 0;
    };
    std::unordered_map<uint64_t, RetiredTexture> m_retiredTextures;
    uint64_t m_nextRetiredTexture = 0;
    uint32_t m_maxMaterialTextureSize = 0;
    ScopeLens m_scopeLens;
    std::vector<MaterialTextureSlot> m_materialTextureSlots;
    std::unordered_map<std::string, uint32_t> m_materialTextureLookup;
    std::vector<std::vector<uint32_t>> m_pendingTextureSlotUpdates;
    uint32_t m_defaultMaterialTextureSlot = 0;
    // With the array full, slots of materials nothing draws any more are reused: every live entry's textures are
    // marked used once a frame, when the first new texture needs a slot.
    uint64_t m_textureUseMarkedFrame = 0;
    bool m_textureSlotsShort = false; // a texture found no idle slot: unused materials are released next frame
    void markTexturesInUse();

    // Background work: meshes (GpuMeshLibrary), textures and skies are read, decoded and prepared on these workers and
    // uploaded by applyFinishedWork, at the start of a frame, in one command buffer submitted ahead of the frame's own.
    BackgroundJobs m_jobs;
    bool m_asyncResources = false;
    double m_uploadBudgetMs = 4.0; ///< per frame; at least one upload is done
    void applyFinishedWork();
    TextureUploadBatch m_uploadBatch;
    struct SubmittedUploads {
        VkFence fence = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        std::vector<VulkanBuffer> staging;
    };
    std::vector<SubmittedUploads> m_submittedUploads;
    bool beginUploadBatch();
    void submitUploadBatch();
    void retireUploadBatches(bool wait);

    /// A material texture's data, ready to upload.
    struct LoadedTexture {
        std::string key;
        std::string file;
        Hephaestus::TextureUsage usage = Hephaestus::TextureUsage::Colour;
        bool replacement = false; ///< prepared in the background, for a texture that is drawn decoded meanwhile
        DecodedImage image;       ///< the file decoded, when nothing prepared it
        Hephaestus::PreparedTexture prepared; ///< levels > 0 when something did
    };
    /// Fills a texture's data (thread safe): what the package prepared beside it, else what derived data has (null: do
    /// not look), else the file decoded. False, with nothing thrown, when it cannot be read.
    static bool loadTexture(LoadedTexture& texture, uint32_t maxDimension, const DerivedDataCache* cache);
    bool uploadTexture(VulkanTexture& texture, const LoadedTexture& loaded);
    /// A slot for a new texture: kNoMaterialTextureSlot appends one. False when every slot is in use.
    bool findTextureSlot(uint32_t& slot);
    /// Puts a texture in the slot findTextureSlot gave, for its key; every image's descriptors follow.
    uint32_t placeTextureSlot(uint32_t slotIndex, MaterialTextureSlot newSlot);
    uint32_t commitTexture(const LoadedTexture& loaded); ///< the default's slot when it cannot be uploaded
    void replaceWithPrepared(const LoadedTexture& loaded);
    void requestTexture(const std::string& key, const std::string& file, Hephaestus::TextureUsage usage);
    void requestPreparation(const LoadedTexture& texture);
    /// Drops texture loading in the background; what still needs the textures asks again. Not the preparations.
    void cancelTextureLoads();
    /// fn(path, usage) for every texture a record's materials, their compiled graphs and its meshes name.
    template <typename Fn> void forEachTexture(const RenderScene& scene, const RenderObject& object, Fn&& fn);
    const DerivedDataCache* preparedTextureCache() const { return m_texturePreparer ? &m_derivedData : nullptr; }
    std::unordered_map<std::string, BackgroundJobs::Token> m_textureLoads; ///< by texture key, until uploaded
    std::deque<LoadedTexture> m_loadedTextures;                            ///< waiting for their upload
    std::unordered_map<std::string, BackgroundJobs::Token> m_texturePreparations; ///< by texture key; failed ones stay
    std::unordered_set<std::string> m_failedTextures; ///< not read again until something may have changed
    bool m_texturesArrived = false; ///< materials that drew without one are built again next frame
    Hephaestus::TexturePreparer m_texturePreparer = nullptr;
    DerivedDataCache m_derivedData;
    bool m_derivedDataWritable = false;

    // Material table: the registry's entries in a dynamic UBO per image, grown on demand
    VkDeviceSize m_materialStride = 0;           // Aligned stride for one material in the dynamic UBO
    static constexpr uint32_t kInitialMaterialCapacity = 1024;
    static constexpr uint32_t kInitialInstanceCapacity = 4096;  // rows and stream entries; both grow on demand

    // Material asset cache (hot-reloads from .hematerial files)
    // A compiled Material Graph program (A4.7): SPIR-V and pipelines, shared by every material whose `.hemshader` (or
    // editor override) names the same program: same graph code, engine shader sources and interface. Pipelines are
    // built on first draw and dropped with the swapchain; when the last material lets the program go they are retired
    // and destroyed once the frames in flight are done with them (no device wait).
    struct GraphProgram {
        uint64_t key = 0;
        std::vector<uint32_t> spirv;
        std::vector<uint32_t> spirvRayTraced;
        SurfacePipelines pipelines;
        bool pipelinesFailed = false;
        uint32_t users = 0;
        double buildMs = 0.0; // last pipeline build (preparation workers write it, the frame thread reads it)
        // A record that draws with graph pipelines uses it (a rigid mesh part, visible): preparation builds only
        // these. A program bound only for skinned or hidden records never gets pipelines it would not draw with.
        bool needed = false;
    };
    // A material's compiled graph: its bindings (textures, parameter values; compiled.spirv is moved to the program),
    // the program they bind and the material's parameter block. version changes with every rebinding.
    struct MaterialShaderProgram {
        CompiledMaterialShader compiled;
        GraphProgram* program = nullptr;
        const Hephaestus::UniversalMaterial* universal = nullptr; // an asset's: parameter values are read from it
        uint32_t parameterBase = 0; // m_parameterBlocks reference; 0: no runtime parameters
        uint64_t version = 0;
    };
    std::unordered_multimap<uint64_t, std::unique_ptr<GraphProgram>> m_graphPrograms; // by program key
    Hephaestus::RenderParameterBlocks m_parameterBlocks; // runtime parameter values (binding 9)
    static constexpr uint32_t kInitialParameterCapacity = 256; // vec4s per image copy; grows on demand
    /// Binds a material to compiled's program (shared when known) and parameter values (from universal when given);
    /// releases what it had.
    void bindMaterialProgram(MaterialShaderProgram& binding, CompiledMaterialShader&& compiled,
                             const Hephaestus::UniversalMaterial* universal);
    /// The binding's parameter block for its current values (a new reference).
    uint32_t acquireParameterBlock(const MaterialShaderProgram& binding);
    void unbindMaterialProgram(MaterialShaderProgram& binding);
    struct RetiredPipelines {
        SurfacePipelines pipelines;
        uint64_t lastUsedFrame = 0; // m_frameSerial when retired (RetireIdleEntries)
    };
    std::unordered_map<uint64_t, RetiredPipelines> m_retiredPipelines;
    uint64_t m_nextRetiredPipelines = 0;
    void retirePipelines(SurfacePipelines& pipelines);
    /// Destroys retired pipelines no frame in flight can still use; all: every one (the device is idle).
    void destroyRetiredPipelines(bool all);
    struct GraphProgramStats {
        uint64_t loads = 0;            // programs created from loaded bindings
        uint64_t reuses = 0;           // bindings that found their program already loaded
        uint64_t pipelinesCreated = 0; // pipeline sets built (each: opaque, culled, blend, additive)
        double pipelineMs = 0.0;
        uint64_t pipelinesRetired = 0;
        float framePipelineMs = 0.0f;  // this frame
        uint64_t pipelinesPrepared = 0; // sets built by preparation
        uint64_t pipelinesLate = 0;     // of those, requirements that appeared after the scene was prepared
        uint64_t pipelinesDrawTime = 0; // sets built while recording (not prepared)
        uint64_t preparePasses = 0;     // preparations that built at least one set
        double prepareMs = 0.0;         // all preparation, record scans included
        float framePrepareMs = 0.0f;    // this frame (or the PrepareScene before it)
        uint32_t framePrepareRecords = 0;
        double longestSetMs = 0.0;      // slowest single set build so far, and its frame
        uint64_t longestSetFrame = 0;
    } m_programStats;
    // A5.1 pipeline preparation (PrepareScene). A program built for the first time gets its pipelines before the frame
    // records, from the records that name its material; the draw path builds only what preparation missed.
    enum class PipelinePrepareReason : uint8_t { SceneLoad, Incremental, Recreated };
    Hephaestus::RenderPreparationTracker m_preparationTracker;
    std::vector<const RenderObject*> m_preparationRecords;
    bool m_pipelinesPending = false;   // some program has no pipelines (new binding, hot reload, swapchain recreation)
    bool m_pipelinesRecreated = false; // ... because the swapchain's pipeline layout was recreated
    int m_pipelinePrepareThreads = -1; // HEPHAESTUS_PIPELINE_PREPARE: 0 off, n threads, -1 automatic
    /// Loads what new records name and builds the missing pipelines of every program a drawable record uses (playing:
    /// hidden-in-game records do not draw); returns milliseconds spent.
    double preparePipelines(const RenderScene* scene, bool sceneLoad, bool playing);
    /// Builds one program's pipelines (the ray-traced build on GPUs with ray queries); safe on worker threads.
    double buildProgramPipelines(GraphProgram& program, bool rayTraced);
    /// A material that binds the program, for diagnostics.
    std::string programMaterialName(const GraphProgram* program) const;
    // Editor overrides' binding versions as last applied to their records, by entity.
    std::unordered_map<uint32_t, uint64_t> m_appliedOverrideVersions;
    // Material identities and loaded assets (renderer-independent, engine/Material); the renderer keeps what it
    // derives from them: compiled programs by material id, registry entries (m_materialCache).
    std::shared_ptr<Hephaestus::MaterialStore> m_materialStore = std::make_shared<Hephaestus::MaterialStore>();
    Hephaestus::MaterialAssetLibrary m_materialAssets{m_materialStore};
    // Built-ins (MaterialKind::Runtime): identity and universal semantics, created on first use.
    struct BuiltinMaterial {
        Hephaestus::MaterialId id;
        std::optional<Hephaestus::UniversalMaterial> universal;
    };
    BuiltinMaterial m_ghostMaterial;
    BuiltinMaterial m_cameraMaterial;
    Hephaestus::MaterialRef builtinMaterial(BuiltinMaterial& builtin, const RenderMaterial& values);
    using MaterialIdMap = std::unordered_map<Hephaestus::MaterialId, std::unique_ptr<MaterialShaderProgram>,
                                             Hephaestus::MaterialIdHash>;
    MaterialIdMap m_materialShaderPrograms; // asset materials' compiled graphs
    // Graph materials already reported as drawn on a skinned mesh, which has no graph permutation.
    std::unordered_set<Hephaestus::MaterialId, Hephaestus::MaterialIdHash> m_skinnedGraphWarnings;
    // Materials whose compiled program could not be read (missing, stale or malformed cooked data) and whose author
    // chose the diagnostic fallback: drawn as DiagnosticMaterial(), as compatibility would have, not with surface values.
    std::unordered_set<Hephaestus::MaterialId, Hephaestus::MaterialIdHash> m_unreadableProgramDiagnostics;
    // Overrides by entity, and this frame's map from that entity's material identity in the RenderScene to it.
    std::unordered_map<uint32_t, std::unique_ptr<MaterialShaderProgram>> m_materialShaderOverrides;
    std::unordered_map<Hephaestus::MaterialId, MaterialShaderProgram*, Hephaestus::MaterialIdHash>
        m_frameMaterialOverrides;
    MaterialShaderProgram* materialShaderProgram(Hephaestus::MaterialId material) const;
    /// The compiled graph's pipelines for a material, or null to draw it with the standard surface shader. Builds them
    /// if preparation did not (draw-time creation, reported with the pass).
    const SurfacePipelines* materialShaderPipelines(Hephaestus::MaterialId material, const char* pass);
    void destroyMaterialShaderPipelines();
    /// Reads (or drops) an asset's compiled graph after the asset was loaded or reloaded.
    void loadMaterialShaderProgram(const Hephaestus::MaterialAssetLibrary::Asset& asset);
    // What each material path resolved to and when its file was last checked, so draws don't touch the disk.
    struct MaterialPathCheck {
        Hephaestus::MaterialRef material;
        std::chrono::steady_clock::time_point checkedAt{};
    };
    std::unordered_map<std::string, MaterialPathCheck> m_materialPathChecks;
    static constexpr std::chrono::milliseconds kMaterialRecheckInterval{500};
    static constexpr std::chrono::microseconds kMaterialRecheckBudget{250};
    bool m_recheckDefaultsFirst = false;
    bool m_assetChangeChecks = true;
    // Each model's default slot materials (MeshSettings, <model>.hpmesh), rechecked like material paths.
    struct MeshDefaultsCheck {
        std::vector<std::string> materials;
        std::chrono::steady_clock::time_point checkedAt{};
    };
    std::unordered_map<std::string, MeshDefaultsCheck> m_meshDefaultMaterials;
    const std::vector<std::string>& meshDefaultMaterials(const std::string& meshAssetPath);

    // Persistent material registry (I1): material GPU data deduplicated by value under stable ids, shared by every
    // pass and rebuilt only when a material changes; each record's resolved materials are cached by record id.
    // m_materialCache is invalidated when something any resolved material depends on changes: a material asset or
    // its compiled graph reloaded, a path resolving to another material, a model's default materials, a shader
    // override, the project root, the texture slots.
    Hephaestus::RenderMaterialRegistry m_materialRegistry;
    Hephaestus::RenderMaterialCache m_materialCache{m_materialRegistry, *m_materialStore};
    using ResolvedMaterial = Hephaestus::RenderMaterialCache::Slot;
    struct MaterialSourceAdapter final : Hephaestus::RenderMaterialSource {
        explicit MaterialSourceAdapter(EngineFrameRenderer& owner) : renderer(owner) {}
        Hephaestus::MaterialRef ResolveSlot(const RenderScene& scene, const RenderObject& object, int slot) override
        {
            return renderer.resolveMaterialForSlot(scene, object, slot);
        }
        size_t SlotCount(const RenderObject& object) override;
        bool BuildData(const Hephaestus::MaterialRef& material, void* data) override;
        bool HasProgram(const Hephaestus::MaterialRef& material) override
        {
            return renderer.materialShaderProgram(material.id) != nullptr;
        }
        EngineFrameRenderer& renderer;
    } m_materialSource{*this};
    std::chrono::steady_clock::time_point m_materialRetryAt{}; // materials with unloaded textures retry this often
    bool m_materialCacheEnabled = true;
    std::vector<uint32_t> m_transientMaterialEntries;  // this frame's per-draw materials (particles), one reference each
    std::vector<uint32_t> m_previousTransientEntries;
    std::array<uint32_t, 2> m_pendingMaterialBlocks{}; // the last built material's layers and deformation: kept until
                                                       // its registry entry holds them
    void takeMaterialBlocks(const MaterialUBO& material); // the new pending blocks; gives back the ones before
    struct MaterialFrameStats {
        float sourcesMs = 0.0f;   // material files and model defaults rechecked
        float syncMs = 0.0f;      // registry entries and parameter blocks written to this image's copies
        uint32_t entriesUploaded = 0;
        uint64_t uploadBytes = 0;
        bool fullUpload = false;
        uint32_t parameterBlocksUploaded = 0;
        uint64_t parameterUploadBytes = 0;
    } m_materialFrame;
    /// Compiles a material's Standard data from its universal semantics (lowering a record's own copy first);
    /// false when a texture it asks for did not load (yet).
    bool buildMaterialData(const Hephaestus::MaterialRef& material, Hephaestus::MaterialUBO& out);
    /// The compiled Standard blend mode of a registry entry (pass routing reads the compiled data).
    uint32_t entryBlendMode(uint32_t entry) const;
    struct TextureSlotsAdapter final : Hephaestus::StandardTextureSlots {
        explicit TextureSlotsAdapter(EngineFrameRenderer& owner) : renderer(owner) {}
        uint32_t DefaultSlot() const override { return renderer.m_defaultMaterialTextureSlot; }
        uint32_t Slot(const std::string& path, Hephaestus::TextureUsage usage) override
        {
            return renderer.ensureMaterialTextureSlot(path, usage);
        }
        EngineFrameRenderer& renderer;
    } m_textureSlots{*this};
    /// A record slot's resolved material (cached).
    ResolvedMaterial resolvedMaterial(const RenderScene& scene, const RenderObject& object, int slot);
    /// Once per frame: recheck material sources, apply the cache switch, release destroyed records' entries.
    void beginMaterialFrame(const RenderScene* scene);
    void resetMaterialRegistry();

    // Material system helpers
    Hephaestus::MaterialRef resolveMaterialFromPath(const std::string& materialPath);
    Hephaestus::MaterialRef loadMaterialFromPath(const std::string& materialPath);
    /// The slot of a texture, loading it first; asynchronous resources only ask for it (the default's slot meanwhile).
    uint32_t ensureMaterialTextureSlot(const std::string& rawPath, Hephaestus::TextureUsage usage);
    std::filesystem::path resolveTexturePath(const std::string& rawPath) const; ///< empty: no such file
    void loadSceneTextures(const RenderScene& scene); ///< those of m_preparationRecords
    void updateEnvironmentReflectionDescriptor(uint32_t imageIndex);
    Hephaestus::MaterialRef resolveMaterialForSlot(const RenderScene& scene, const RenderObject& object, int slot);
    void prepareEnvironment(const RenderScene* scene, const FrameRenderConfig& config, uint32_t imageIndex);
    void updateTextureSlotInDescriptors(uint32_t slotIndex, uint32_t imageIndex);
    void flushPendingTextureDescriptorUpdates(uint32_t imageIndex);

    // Per-frame stats (written during RenderFrame, read via GetLastFrameStats)
    FrameStats m_lastFrameStats;
    GpuPassTimer m_gpuTimer;
    FrameSampleHistory m_frameHistory;
    uint64_t m_latestGpuFrame = 0;
    uint32_t m_statsLogInterval = 0;  // HEPHAESTUS_RENDER_STATS_LOG: log a profile summary every N frames

    // Debug: material system logging
    bool m_materialDebugLogged = false;
    int m_materialDebugDrawCount = 0;

    ShadowMap m_directionalShadow;

    // Point (six tiles each) and spot light shadows share one depth atlas of 8x4 square tiles, m_targets.localTile
    // texels wide (shaders/triangle.frag:localShadow): room for the most RendererQualitySettings allows, 4 and 8.
    static constexpr uint32_t kLocalShadowColumns = 8;
    static constexpr uint32_t kLocalShadowRows = 4;
    ShadowMap m_localShadow;  // shares m_directionalShadow's render pass, pipelines and sampler
    struct LocalShadowJob {
        Mat4 viewProj;
        Vec3 lightPos;
        float range = 0.0f;
        uint32_t tile = 0;
        int face = -1;  // point light face 0-5, -1 for a spot light
    };
    std::vector<LocalShadowJob> m_localShadowJobs;  // filled by updateLightingUBO, one per tile a light uses
    std::vector<uint32_t> m_localShadowDraws;       // of them, the ones drawn this frame: the others' tiles still hold it
    VkRenderPass m_localShadowLoadPass = VK_NULL_HANDLE; // m_directionalShadow's, keeping what the atlas holds
    NearestLights m_nearestLights[2]; ///< points, and spot and area lights, where the settings limit them
    NearestLights m_nearestGlows;
    LocalShadowSlots m_shadowSlots;
    LocalShadowTileCache m_shadowTiles;
    bool m_shadowTilesKept = false;                 // some tile outside m_localShadowDraws holds shadows to keep
    std::vector<uint32_t> m_levelChanges;           // records whose drawn level is another than when last noted
    void noteLevel(uint32_t slot, size_t part, const MeshGPU& mesh, const MeshLodLevel* level);
    std::vector<uint8_t> m_notedLevels;             // by record slot * kLevelParts
    bool m_traceShadows = false;    // some light asked for ray-traced shadows this frame (set by updateLightingUBO)
    bool m_lightsTrace = false;     // the scene has had a light set to ray-traced shadows since it opened
    bool m_sceneExtends = false;    // it has had area lights or surface detail since, or the editor's inspection views
    /// Notes what in the scene needs the extended surface shaders; they are rebuilt before the next frame draws.
    void noteExtendedLighting(const RenderScene& scene, bool newScene, bool inspecting);
    bool recreateSwapchainResources();
    bool m_sunRayTraced = false;    // the sun's shadow is ray traced, so the cascade pass is skipped
    void transitionShadowMapForSampling(VkImage image);
    void recordLocalShadowPass(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene, const FrameRenderConfig& config);
    // The ray-query build of triangle.frag reads the scene acceleration structure in ProbeGI's set.
    const char* surfaceFragmentShader() const {
        return m_probeGI.HardwareRayTracingAvailable() ? "triangle_rt.frag.spv" : "triangle.frag.spv";
    }
    // Automatic instancing (docs/universal-rendering/RENDER_INSTANCING_ARCHITECTURE.md). Per swapchain image: the
    // instance rows (one per render object slot, then this frame's transient rows) and the instance stream, set 0
    // bindings 7 and 8, both persistently mapped. The material table is m_materialBuffers (binding 1).
    struct InstanceBuffers {
        VulkanBuffer rows;
        VulkanBuffer stream;
        void* rowsMapped = nullptr;
        void* streamMapped = nullptr;
        void* materialsMapped = nullptr;  // m_materialBuffers[image]
        uint32_t rowCapacity = 0;
        uint32_t streamCapacity = 0;
        uint32_t materialCapacity = 0;
        uint64_t materialCursor = 0;      // registry changes this image's table has applied
        bool materialsWritten = false;    // false: the table holds nothing yet (new buffer)
        VulkanBuffer parameters;          // graph parameter blocks (binding 9), vec4s
        void* parametersMapped = nullptr;
        uint32_t parameterCapacity = 0;   // vec4s
        uint64_t parameterCursor = 0;     // m_parameterBlocks changes this copy has applied
        bool parametersWritten = false;
        Hephaestus::InstanceRowTracker tracker;
    };
    std::vector<InstanceBuffers> m_instanceBuffers;
    bool m_instancingEnabled = true;
    Hephaestus::VisibilityMode m_shadowCullingMode = Hephaestus::VisibilityMode::Spatial;
    std::vector<ShadowViewStats> m_shadowViewStats;
    struct TranslucentDraw {
        const MeshGPU* mesh = nullptr;
        uint32_t blendMode = 0;            // compiled Standard blend mode (translucent: 1 or 2)
        Hephaestus::MaterialId materialId; // none for per-draw values (particles)
        uint32_t materialIndex = 0;
        uint32_t row = 0;
        uint32_t instance = 0;   // its entry in the stream
        uint32_t indexOffset = 0;
        uint32_t indexCount = 0;
        int depthLayer = 0;
        float distance = 0.0f;
    };
    struct BatchRange {
        uint32_t first = 0;
        uint32_t count = 0;
    };
    // This frame's batches, built by prepareDrawLists before any pass is recorded (buffers can only grow then).
    struct FrameDrawLists {
        Hephaestus::DrawBatcher batcher;
        Hephaestus::DrawMaterialOrder materialOrder; // batch order of materials this frame (first use)
        Hephaestus::DrawBatcher shadowBatcher; // grouped once over shadowCasters, shared by every shadow view
        std::vector<Hephaestus::DrawItem> items;
        std::vector<uint32_t> stream;
        uint32_t transientBase = 0;          // first row after the render scene's slots
        std::vector<Hephaestus::RenderInstanceRow> transientRows;
        std::vector<Hephaestus::DrawBatch> batches;  // every pass's batches; the ranges below index it
        BatchRange main;
        std::vector<TranslucentDraw> translucent;
        std::optional<Mat4> viewModelRebase;  // play: view models drawn in the camera's frame (main pass layer 2)
        std::array<BatchRange, CSM_CASCADE_COUNT> cascades;  // one per directional cascade
        std::vector<BatchRange> localShadows;   // one per m_localShadowDraws entry
        std::vector<Hephaestus::DrawItem> shadowCasters;  // instances of casters some shadow view kept (rows are slots)
        struct ShadowViewQuery {
            Hephaestus::Frustum frustum;
            Hephaestus::ShadowLightRange range{};
            bool hasRange = false;
            BatchRange* out = nullptr;
        };
        std::vector<ShadowViewQuery> shadowQueries;                    // this frame's shadow views, in draw order
        std::vector<Hephaestus::RenderVisibilitySet> shadowViewSets;  // one per shadow view, reused across frames
        BatchRange probeSun;
        BatchRange id;
        BatchRange outline; // what the selection outline mask draws
        bool hasDirectionalShadow = false, hasLocalShadows = false, hasProbeSun = false, hasId = false;
        Hephaestus::DrawBatchStats mainStats;
        uint32_t shadowInstances = 0, shadowBatches = 0;  // all shadow views
        uint32_t shadowCasterRecords = 0, shadowCollectedRecords = 0, shadowEligible = 0, shadowKept = 0;
        uint32_t shadowFallback = 0, shadowViews = 0;
        uint64_t shadowTriangles = 0;
        float shadowQueryMs = 0.0f, shadowBatchMs = 0.0f, shadowCollectMs = 0.0f;
        Hephaestus::VisibilityMode shadowMode = Hephaestus::VisibilityMode::Off;  // applied this frame
        uint32_t materialOverflow = 0;        // draws that fell back to the default material (table not grown)
        uint32_t streamOverflow = 0;          // instances dropped because the stream could not grow
        uint64_t rowsWritten = 0;
        uint64_t uploadBytes = 0;
        float buildMs = 0.0f, uploadMs = 0.0f;
        float mainPrepareMs = 0.0f, mainBatchMs = 0.0f;  // main pass item collection and batching
        uint32_t drawnMain = 0;
        int skipped = 0;
        uint32_t meshesReduced = 0;
        uint64_t trianglesSaved = 0;
        // What the motion vector pass draws: collected with the main view's draws, then sorted so copies of a mesh
        // share one instanced draw.
        struct MotionItem {
            Hephaestus::MotionDraw draw;
            Hephaestus::MotionRow row;
        };
        std::vector<MotionItem> motionItems;
        std::vector<uint32_t> motionOrder;
        std::vector<Hephaestus::MotionDraw> motionDraws;
        std::vector<Hephaestus::MotionRow> motionRows;
    } m_drawLists;
    bool m_materialOverflowLogged = false;
    void prepareDrawLists(const RenderScene* scene, const FrameRenderConfig& config, uint32_t imageIndex);
    uint64_t m_motionSync = 0; ///< RenderScene::SyncSerial of the last frame whose motion was collected
    void batchMotion();
    /// The coarser level of a mesh part the current view draws; null: the original. remember: the main view's choice,
    /// which keeps a mesh at a threshold from flickering.
    const MeshLodLevel* drawnLevel(const RenderObject& object, size_t part, const MeshGPU& mesh, bool remember) {
        return mesh.lods.empty() || m_quality.meshDetailError <= 0 ? nullptr : chooseLevel(object, part, mesh, remember);
    }
    const MeshLodLevel* chooseLevel(const RenderObject& object, size_t part, const MeshGPU& mesh, bool remember);
    // shortcut: parts past the fourth of an object share the fourth's level memory; widen when models with more parts
    // flicker between levels.
    static constexpr size_t kLevelParts = 4;
    std::vector<uint8_t> m_drawnLevels; ///< by record slot * kLevelParts
    /// Fills m_drawLists.shadowCasters with the instances of every shadow caster that at least one of this frame's
    /// shadow views kept (shadowViewSets), each caster's items adjacent.
    void collectShadowCasters(const RenderScene& scene, const FrameRenderConfig& config);
    void uploadDrawLists(const RenderScene* scene, uint32_t imageIndex);
    bool growInstanceBuffers(uint32_t imageIndex, uint32_t rows, uint32_t stream, uint32_t materials,
                             uint32_t parameters);
    void writeInstanceDescriptors(uint32_t imageIndex);
    void destroyInstanceBuffers();
    uint64_t instanceBufferBytes() const;
    void drawShadowBatches(VkCommandBuffer cmd, uint32_t imageIndex, const Mat4& viewProj, BatchRange range);
    // Masked (alpha cutout) static surfaces in the shadow passes; reads materialTextures from the main set 0.
    VkPipelineLayout m_maskedShadowLayout = VK_NULL_HANDLE;
    VkPipeline m_maskedShadowPipeline = VK_NULL_HANDLE;
    bool createMaskedShadowPipeline();
    void destroyMaskedShadowPipeline();

    // Render targets (RenderTargets.h): off-screen images the UI shows, drawn unlit after the main pass from their
    // own cameras with only the meshes sent to them, so the UI shows the previous frame's picture.
    struct RenderTargetGpu {
        uint32_t width = 0, height = 0;
        VkImage colour = VK_NULL_HANDLE;
        VmaAllocation colourAllocation = VK_NULL_HANDLE;
        VkImageView colourView = VK_NULL_HANDLE;
        VkImageView materialView = VK_NULL_HANDLE; // sRGB decoding, for materials: colourView or an sRGB view of it
        VkImage depth = VK_NULL_HANDLE;
        VmaAllocation depthAllocation = VK_NULL_HANDLE;
        VkImageView depthView = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        bool drawn = false; // has a picture (a new image is transparent)
    };
    struct RenderTargetDraw {
        std::string target;
        const MeshGPU* mesh = nullptr;
        Mat4 model;
        uint32_t indexOffset = 0, indexCount = 0, materialEntry = 0;
    };
    std::unordered_map<std::string, RenderTargetGpu> m_renderTargets;
    std::vector<RenderTargetDraw> m_renderTargetDraws; // gathered by prepareDrawLists, drawn by recordRenderTargets
    VkRenderPass m_renderTargetPass = VK_NULL_HANDLE;
    VkFormat m_renderTargetFormat = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineLayout m_renderTargetLayout = VK_NULL_HANDLE;
    VkPipeline m_renderTargetPipeline = VK_NULL_HANDLE;
    VkSampler m_renderTargetSampler = VK_NULL_HANDLE;
    bool createRenderTargetPipeline();
    void destroyRenderTargetPipeline(); // and every render target
    bool createRenderTarget(const std::string& imageId, uint32_t width, uint32_t height);
    void destroyRenderTarget(const std::string& imageId);
    // Before this frame's descriptors are written: a target dropped here leaves no material sampling it.
    void syncRenderTargets();
    void collectRenderTargetDraws(const RenderScene& scene, const RenderObject& object);
    // A material texture slot sampling the render target `imageId`, or kNoMaterialTextureSlot without one.
    uint32_t renderTargetMaterialSlot(const std::string& imageId);
    // RenderTargetRequests readbacks of drawn targets, copied and waited for at once (they are rare).
    void readBackRenderTargets();
    // ScreenshotRequests: one at a time through the frame capture, written when its pixels are back.
    void serviceScreenshots();
    bool m_screenshotCapturing = false;
    uint64_t m_resourceBytes = 0; ///< Costs().resourceBytes at the last frame
    std::string m_screenshotPath;
    uint32_t m_screenshotMaxWidth = 0;
    void recordRenderTargets(VkCommandBuffer cmd, uint32_t imageIndex);

    double m_shaderTime = 0.0;  // material graph Time: the frames' own steps, so an offline export animates at its frame rate
    ProbeGI m_probeGI;  // set 2 of the main and skinned surface pipelines
    void recordProbeGISunPass(VkCommandBuffer cmd, uint32_t imageIndex);

    // Billboard resources for light icons
    struct BillboardPipeline {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
        bool initialized = false;
        void Cleanup();
    };
    BillboardPipeline m_billboardPipeline;
    VkDescriptorPool m_billboardDescriptorPool = VK_NULL_HANDLE;
    // Per Hephaestus::EditorIcon; an icon whose image is missing has no sets and is not drawn.
    std::array<VulkanTexture, static_cast<size_t>(Hephaestus::EditorIcon::Count)> m_editorIconTextures;
    std::array<std::vector<VkDescriptorSet>, static_cast<size_t>(Hephaestus::EditorIcon::Count)> m_editorIconSets;

    // Billboard ID picking pipeline (renders billboards into the entity-ID buffer)
    struct BillboardIdPipeline {
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        bool initialized = false;

        struct PushConstants {
            float posX, posY, posZ;
            float size;
            uint32_t entityId;
            uint32_t padding[3];
        };
    };
    BillboardIdPipeline m_billboardIdPipeline;

    // Skybox
    struct Skybox {
        bool initialized = false;
        bool hasHDRI = false;
        VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        std::vector<VkDescriptorSet> descriptorSets;

        // What the scene's HDRI becomes (EnvironmentResources): the visible sky, the reflection map (its levels for
        // rougher surfaces) and diffuse irradiance. Solid white until one is loaded.
        VulkanTexture environmentTexture;
        VulkanTexture reflectionTexture;
        IrradianceSH irradianceSH{};
        size_t gpuBytes = 0;

        // Cube vertex buffer for skybox
        VkBuffer vertexBuffer = VK_NULL_HANDLE;
        VmaAllocation vertexAllocation = VK_NULL_HANDLE;

        // Cached loaded path (empty if none loaded)
        std::string loadedHDRIPath;

        // Push constants for the skybox shader
        struct SkyboxPushConstants {
            float intensity = 1.0f;
            float solidColorR = 0.1f;
            float solidColorG = 0.2f;
            float solidColorB = 0.3f;
            int useSolidColor = 1; // 1 = solid, 0 = HDRI
        };

        bool Init(VkDevice device, VkRenderPass renderPass, VkExtent2D extent,
                  VmaAllocator allocator, VkPhysicalDevice physDevice,
                  VkCommandPool cmdPool, VkQueue queue, uint32_t frameCount);
        void Recreate(VkDevice device, VkRenderPass renderPass, VkExtent2D extent);
        bool LoadEnvironment(const std::string& path, const EnvironmentResources& resources, VmaAllocator allocator,
                             VkPhysicalDevice physDevice, VkCommandPool cmdPool, VkQueue queue, VkDevice device);
        void UpdateDescriptorSet(uint32_t imageIndex, VkBuffer cameraUBO, VkDevice device);
        void Draw(VkCommandBuffer cmd, uint32_t imageIndex, const SkyboxPushConstants& pc);
        void Cleanup(VmaAllocator allocator, VkDevice device);

    private:
        VkDevice m_device = VK_NULL_HANDLE;
        void CreateCubeVertexBuffer(VmaAllocator allocator);
        void CreateDescriptorSetLayout(VkDevice device);
        void CreatePipeline(VkDevice device, VkRenderPass renderPass, VkExtent2D extent);
    };
    Skybox m_skybox;
    bool createSkyboxResources();
    std::string m_lastSkyboxPath;  // skyIdentity of what m_skybox shows (or failed to load)
    // Derived from the HDRI at the quality's sizes, on a worker with asynchronous resources (the previous sky stays
    // until the next is ready).
    DerivedDataCache m_environmentCache; ///< without a root: m_derivedData
    EnvironmentCompressor m_environmentCompressor = nullptr;
    struct PreparedSky {
        std::string path; ///< resolved file; empty: not found
        EnvironmentResources resources;
        bool ok = false;
        bool fromCache = false;
        double milliseconds = 0.0;
    };
    std::string resolveHdriPath(const std::string& hdriPath) const;
    std::string skyIdentity(const std::string& hdriPath) const; ///< the HDRI and the sizes it is derived for
    const DerivedDataCache& skyCache(bool& writable) const;
    /// BC6H when the GPU samples it and something prepared it (the package, or derived data, which the editor fills in
    /// the background: the sky is loaded again then), else half floats.
    EnvironmentResourceSettings environmentSettings(const std::string& resolvedHdri);
    void requestSky(const std::string& hdriPath);
    void showSky(const PreparedSky& sky);
    std::unordered_map<std::string, BackgroundJobs::Token> m_environmentCompressions; ///< by cache key; failed ones stay
    std::string m_skyRequested;                 ///< identity of the sky being prepared or waiting in m_preparedSky
    BackgroundJobs::Token m_skyJob;
    std::shared_ptr<PreparedSky> m_preparedSky;
    float m_lastSkyboxIntensity = -1.0f;
    std::string m_projectRoot;    // Project root for resolving relative asset paths

    // Editor grid
    struct EditorGrid {
        bool initialized = false;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkDescriptorSetLayout descriptorLayout = VK_NULL_HANDLE;
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        std::vector<VkDescriptorSet> descriptorSets;
        
        struct GridPushConstants {
            float gridSize = 100.0f;      // Size of grid in world units
            float cellSize = 1.0f;        // Size of each cell
            float fadeDistance = 50.0f;   // Distance to start fading
            float lineWidth = 1.0f;       // Line width in pixels
        };

        void Init(VkDevice device, VkRenderPass renderPass, VkExtent2D extent,
                  VkDescriptorSetLayout cameraDescLayout, VmaAllocator allocator);
        void Recreate(VkDevice device, VkRenderPass renderPass, VkExtent2D extent,
                      VkDescriptorSetLayout cameraDescLayout);
        void Draw(VkCommandBuffer cmd, VkDescriptorSet cameraDescSet, const GridPushConstants& pc);
        void Cleanup(VkDevice device);
    };
    EditorGrid m_editorGrid;

    struct DebugOverlay {
        bool initialized = false;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        // One buffer per frame in flight: a frame still on the GPU keeps reading its own while the next is written
        // or grown.
        VulkanBuffer vertexBuffers[MAX_FRAMES_IN_FLIGHT];
        uint32_t vertexCapacity[MAX_FRAMES_IN_FLIGHT] = {};
        uint32_t vertexCount = 0;
    };
    DebugOverlay m_debugOverlay;

    struct ToneMap {
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        VkDescriptorSet historySets[2] = {}; // reading a temporal result instead; written while the history exists
        VkDescriptorSet upscaledSet = VK_NULL_HANDLE, lensSet = VK_NULL_HANDLE; // FSR's and the post effects' output
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE; // linear, clamped: bloom and scene reads
        uint32_t frame = 0;
        bool bloomThisFrame = false;
    };
    ToneMap m_toneMap;
    Hephaestus::TemporalResolve m_temporal;
    Hephaestus::TemporalHistory m_history; // the view's (swapCameraViewState)
    Hephaestus::MotionVectorPass m_motion; // the main view's, with FSR and the camera's lens
    Hephaestus::FsrUpscaler m_fsr;
    Hephaestus::PostEffects m_post;

    struct Bloom {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation allocation = VK_NULL_HANDLE;
        std::vector<VkImageView> mipViews;
        std::vector<VkExtent2D> mipSizes;
        VkSampler sampler = VK_NULL_HANDLE;
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        std::vector<VkDescriptorSet> sets;  // bright pass, downsamples, then upsamples
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        bool layoutReady = false;
    };
    Bloom m_bloom;

    // Entity ID picker for viewport selection
    struct IdPicker {
        bool initialized = false;
        
        // Offscreen ID buffer
        VkImage colorImage = VK_NULL_HANDLE;
        VkImageView colorImageView = VK_NULL_HANDLE;
        VmaAllocation colorAllocation = VK_NULL_HANDLE;
        VkImage depthImage = VK_NULL_HANDLE;
        VkImageView depthImageView = VK_NULL_HANDLE;
        VmaAllocation depthAllocation = VK_NULL_HANDLE;
        
        // Render pass and framebuffer
        VkRenderPass renderPass = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        
        // Pipelines for rendering entity IDs
        VkPipeline pipeline = VK_NULL_HANDLE; // No culling
        VkPipeline pipelineBackface = VK_NULL_HANDLE; // Backface culling enabled
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        
        // Readback staging buffer (sized for SAMPLE_SIDE x SAMPLE_SIDE region)
        VkBuffer stagingBuffer = VK_NULL_HANDLE;
        VmaAllocation stagingAllocation = VK_NULL_HANDLE;
        void* mappedStagingBuffer = nullptr;
        
        // Current dimensions
        uint32_t width = 0;
        uint32_t height = 0;
        
        // Multi-pixel sample region (must be odd). 5x5 = 25 pixels.
        static constexpr uint32_t SAMPLE_RADIUS = 2;
        static constexpr uint32_t SAMPLE_SIDE = SAMPLE_RADIUS * 2 + 1;
        static constexpr uint32_t SAMPLE_PIXEL_COUNT = SAMPLE_SIDE * SAMPLE_SIDE;
        static constexpr uint32_t STAGING_BYTES = SAMPLE_PIXEL_COUNT * 4; // RGBA8
        
        // GPU pick state
        bool pickCopyRequested = false;
        bool pickReadPending = false;
        bool pickJustCompleted = false;
        uint32_t pickX = 0;
        uint32_t pickY = 0;
        uint32_t sampleOriginX = 0; // top-left of the copied region (clamped)
        uint32_t sampleOriginY = 0;
        uint32_t sampleW = 0;       // actual copied width/height (may be < SAMPLE_SIDE near edges)
        uint32_t sampleH = 0;
        uint32_t lastPickedEntity = UINT32_MAX;
        
        // Push range of the ID pipeline layouts; mesh draws now take transform and ID from the instance row.
        struct IdPushConstants {
            Mat4 model;
            uint32_t entityId;
            uint32_t padding[3];
        };
    };
    IdPicker m_idPicker;

    // Selection outline: outlined meshes are drawn into a depth-only mask before the main pass, then an edge pass in
    // the overlay subpass draws a fixed-width ring around the mask (shaders/outline.frag).
    struct OutlineRenderer {
        bool initialized = false;
        bool maskReady = false; // the mask holds this frame's outlined meshes
        VkImage maskImage = VK_NULL_HANDLE;
        VmaAllocation maskAllocation = VK_NULL_HANDLE;
        VkImageView maskView = VK_NULL_HANDLE;
        VkRenderPass maskPass = VK_NULL_HANDLE;
        VkFramebuffer maskFramebuffer = VK_NULL_HANDLE;
        VkPipelineLayout maskLayout = VK_NULL_HANDLE;
        VkPipeline maskPipeline = VK_NULL_HANDLE; // shadowmap_masked shaders, so cutouts stay cut out
        VkSampler sampler = VK_NULL_HANDLE;
        VkDescriptorSetLayout edgeSetLayout = VK_NULL_HANDLE;
        VkDescriptorPool edgePool = VK_NULL_HANDLE;
        VkDescriptorSet edgeSet = VK_NULL_HANDLE;
        VkPipelineLayout edgeLayout = VK_NULL_HANDLE;
        VkPipeline edgeVisiblePipeline = VK_NULL_HANDLE;
        VkPipeline edgeHiddenPipeline = VK_NULL_HANDLE; // the part of the ring behind other geometry, dimmed
    };
    OutlineRenderer m_outlineRenderer;

    // Transform gizmo (editor-only)
    VulkanGizmo m_gizmo;
    bool m_gizmoInitialized = false;
    uint32_t m_gizmoTargetEntity = UINT32_MAX;
    Mat4 m_gizmoTargetTransform = Mat4::Identity();
    Mat4 m_gizmoViewMatrix = Mat4::Identity();
    Mat4 m_gizmoProjectionMatrix = Mat4::Identity();
    Vec3 m_gizmoCameraPos = Vec3(0, 0, 0);

    // Directional light gizmo (editor-only)
    VulkanLightGizmo m_lightGizmo;
    bool m_lightGizmoInitialized = false;
    // One view's own state: the camera of the frame being recorded. Whatever a view must remember from one frame to
    // the next belongs here, so it can never be another view's.
    struct ViewState {
        Mat4 view = Mat4::Identity();
        Mat4 projection = Mat4::Identity();
        Vec3 position = Vec3(0, 0, 0);
        Mat4 frame = Mat4::Identity(); // forward/up/right world frame
        Vec4 cameraDepth = Vec4(0.1f, 1000.0f, 1.0f, 0.0f); // near, far, 1 = perspective
        Mat4 drawnProjection = Mat4::Identity(); // projection with this frame's jitter: what the GPU draws with
        // Against the last frame. hasPrevious false (a new view, changed settings) or a camera cut starts afresh:
        // nothing of the frames before may show.
        bool hasPrevious = false;
        bool cut = true;
        Hephaestus::ViewKey key;
        Mat4 previousViewProj = Mat4::Identity(); // unjittered; this frame's after a cut
    };
    ViewState m_view; // the main view's, or the camera view's being prepared or recorded

    bool m_editorOverlays = false;

    // Camera views (RendererEditorFeatures::SetCameraViews): nothing is allocated for one until it is asked for, and
    // it is released once it has not been for a while.
    static constexpr uint64_t kCameraViewIdleFrames = 120;
    struct CameraViewTarget {
        std::unique_ptr<VulkanSwapchain> frame; // targets like the swapchain's
        uint64_t lastUsedFrame = 0;             // m_frameSerial
        // What swapCameraViewState swaps in.
        ViewState state;
        Bloom bloom;
        ToneMap toneMap;
        Hephaestus::TemporalHistory history;
        std::vector<VulkanBuffer> uniformBuffers, lightingBuffers; // per swapchain image
        std::vector<VkDescriptorSet> descriptorSets, skyboxSets;
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        Hephaestus::RenderVisibilitySet visibility;
        bool visibilityCulls = false;
        BatchRange batches;
        std::vector<TranslucentDraw> translucent;
        std::optional<Mat4> viewModelRebase; // never set: view models belong to the main view's player
        struct Readback {
            VulkanBuffer buffer;
            uint64_t id = 0;
            bool pending = false;
            uint32_t width = 0, height = 0;
        } readback[MAX_FRAMES_IN_FLIGHT];
    };
    std::array<CameraViewTarget, kMaxCameraViews> m_cameraViewTargets;
    std::vector<CameraViewRequest> m_cameraViewRequests;
    std::unordered_map<uint64_t, CameraViewPixels> m_cameraViewPixels;
    VulkanSwapchain* m_outerSwapchain = nullptr; // the real swapchain while a camera view's state is swapped in
    void swapCameraViewState(CameraViewTarget& view);
    template <typename F> void forEachCameraView(F&& visit); // with each requested view's state swapped in
    FrameRenderConfig cameraViewConfig(const FrameRenderConfig& config) const;
    bool ensureCameraViewTarget(CameraViewTarget& view, uint32_t width, uint32_t height);
    bool createCameraViewDescriptorSets(CameraViewTarget& view, uint32_t imageCount);
    void writeCameraViewDescriptors(uint32_t imageIndex);
    void destroyCameraViewTarget(CameraViewTarget& view);
    void destroyCameraViews();
    void prepareCameraViews(); // collects finished readbacks and (re)creates the requested targets
    void recordCameraViews(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene,
                           const FrameRenderConfig& viewConfig);
    void recordCameraViewOverlays(VkCommandBuffer cmd, uint32_t imageIndex);
};

} // namespace Hephaestus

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
#include "../Scene/EditorIcons.h"
#include <array>
#include "VulkanGizmo.h"
#include "VulkanLightGizmo.h"
#include "SkyIrradiance.h"
#include "ProbeBake.h"
#include "ProbeGI.h"
#include "StandardMaterialCompiler.h"
#include "RenderProfiling.h"
#include "../Assets/CompiledMaterialShader.h"
#include "../Assets/MeshAsset.h"
#include "../Material/MaterialAssetLibrary.h"
#include "../Scene/Components.h"
#include "../Core/EditorDebugDraw.h"
#include "../Render/RenderBatching.h"
#include "../Render/RenderMaterialRegistry.h"
#include "../Render/RenderPreparation.h"
#include "../Render/RenderScene.h"
#include "../UI/HephaestusUI/UIRenderer.h"

// Forward declarations
class VulkanDevice;
class VulkanSwapchain;
class VulkanPipeline;
class Scene;

namespace Hephaestus::HephaestusUI {
class VulkanHUIRenderer;
} // namespace Hephaestus::HephaestusUI

namespace Hephaestus {

/**
 * @brief Camera projection mode for rendering.
 */
enum class ProjectionMode {
    Perspective = 0,
    Orthographic = 1
};

/**
 * @brief Viewport shading mode (editor view modes).
 */
enum class ViewShadingMode {
    Lit = 0,
    Unlit = 1,
    Wireframe = 2
};

/**
 * @brief Camera data for rendering - platform agnostic.
 */
struct RenderCamera {
    float positionX = 0.0f;
    float positionY = 0.0f;
    float positionZ = 5.0f;
    float yawDeg = 90.0f;
    float pitchDeg = 0.0f;
    float rollDeg = 0.0f;
    float nearPlane = 0.1f;
    float farPlane = 10000.0f;
    float fovDeg = 60.0f;
    float orthoHalfExtent = 10.0f;
    ProjectionMode projectionMode = ProjectionMode::Perspective;
    
    // Helper to compute forward direction
    void GetForwardDirection(float& outX, float& outY, float& outZ) const;
    
    // Helper to get camera position as array
    void GetPosition(float* outPos) const {
        outPos[0] = positionX;
        outPos[1] = positionY;
        outPos[2] = positionZ;
    }
};

/**
 * @brief Configuration for frame rendering.
 */
struct FrameRenderConfig {
    bool renderSkybox = true;
    bool renderShadows = true;
    bool renderGizmo = true;
    bool renderBillboards = true;
    bool renderOutlines = true;
    bool renderGrid = true;         // World grid overlay (editor viewport only)
    bool isEditorMode = false;      // Editor sets true; game / standalone defaults off
    bool isPlaying = false;
    bool isPaused = false;
    ViewShadingMode shadingMode = ViewShadingMode::Lit;
    
    // Clear color (used if no skybox)
    float clearColorR = 0.1f;
    float clearColorG = 0.2f;
    float clearColorB = 0.3f;
    
    // Selection for outline rendering (entt::entity as uint32_t)
    uint32_t selectedEntity = static_cast<uint32_t>(-1); // entt::null (primary)
    std::vector<uint32_t> selectedEntities;               // All selected entities for multi-select outlines
    std::vector<uint32_t> editorHiddenEntities; ///< sorted ascending
    std::vector<uint32_t> editorIsolatedEntities;
    std::vector<uint32_t> editorLockedEntities;
    
    // Gizmo configuration (read from EditorContext)
    int gizmoMode = 1;      // 0=None, 1=Translate, 2=Rotate, 3=Scale
    int gizmoSpace = 0;     // 0=World, 1=Local
    bool enableSnap = false;
    float snapValue = 1.0f; // Current snap value based on mode

    std::vector<EditorDebugLine> debugLines;
    std::vector<EditorDebugPoint> debugPoints;
};

/**
 * @brief Per-frame rendering statistics collected during RenderFrame().
 */
struct FrameStats {
    int drawCalls   = 0;
    int meshesDrawn = 0;
    int entitiesSkipped = 0;
    float probeGIGpuMs = -1.0f;  // last measured probe GI update, negative when unknown or inactive
    FrameSample sample;          // CPU phase times and command counts for this frame (its GPU times arrive later)
    RenderSceneStats renderScene; // the render scene this frame consumed, as of its last synchronization
};

/**
 * @brief Shared frame rendering system.
 * 
 * Usage:
 * 1. Create instance
 * 2. Call Init() with device/swapchain
 * 3. Each frame: call RenderFrame()
 * 4. On resize: call OnResize()
 * 5. On shutdown: call Shutdown()
 */
class EngineFrameRenderer : public Hephaestus::RenderMeshBoundsSource {
public:
    EngineFrameRenderer();
    ~EngineFrameRenderer() override;

    // Non-copyable
    EngineFrameRenderer(const EngineFrameRenderer&) = delete;
    EngineFrameRenderer& operator=(const EngineFrameRenderer&) = delete;

    /**
     * @brief Initialize the renderer with Vulkan resources.
     * @param device Initialized VulkanDevice (must outlive renderer)
     * @param swapchain Initialized VulkanSwapchain (must outlive renderer)
     * @param editorOverlays Create grid, gizmo, billboard, outline, ID-picker and debug-overlay resources
     * @return true if initialization succeeded
     */
    bool Init(VulkanDevice* device, VulkanSwapchain* swapchain, bool editorOverlays);

    /**
     * @brief Handle viewport resize.
     * @param width New width
     * @param height New height
     */
    void OnResize(uint32_t width, uint32_t height);

    /**
     * @brief Render a frame.
     * @param scene Extracted scene to render, synchronized by the host for this frame (null for an empty frame).
     *        Every pass reads it; none reads the ECS.
     * @param camera Camera data for view/projection
     * @param config Render configuration
     * @param deltaTime Time since last frame in seconds
     * @return true if frame was rendered successfully
     */
    bool RenderFrame(const RenderScene* scene, const RenderCamera& camera, 
                     const FrameRenderConfig& config, float deltaTime);

    /**
     * @brief Seconds between the last two frames' pacing points (where waiting for the GPU and the swapchain
     * returns), or 0 when the last RenderFrame did not reach it. Gameplay stepped by it moves evenly on screen.
     */
    double PacedFrameSeconds() const { return m_pacedFrameSeconds; }

    /**
     * @brief Shutdown and cleanup all resources.
     */
    void Shutdown();

    /**
     * @brief Check if renderer is initialized and ready.
     */
    bool IsInitialized() const { return m_initialized; }
    bool HasDeviceLost() const { return m_deviceLost; }

    const FrameStats& GetLastFrameStats() const { return m_lastFrameStats; }

    /**
     * @brief Set the project root directory for resolving relative asset paths (HDRI, fonts, UI images).
     */
    void SetProjectRoot(const std::string& root);
    const std::string& GetProjectRoot() const { return m_projectRoot; }

    /**
     * @brief Caps material textures to this many pixels on their longer side (0 = their full size). Textures
     * already loaded are reloaded at the new size, so this waits for the GPU to go idle when anything changes.
     */
    void SetMaxMaterialTextureSize(uint32_t pixels);

    /// Draws an entity's own MaterialComponent (the Material Editor preview's) with a compiled graph; null removes it.
    /// The same program again with other textures keeps its pipelines.
    void SetMaterialShaderOverride(entt::entity entity, const CompiledMaterialShader* shader);

    /**
     * @brief Prepares what the scene's records need before they are drawn: loads the material assets and compiled
     * graph programs they name and builds the programs' pipelines (in parallel). Hosts call it while loading a scene,
     * after synchronizing it, so the first frames do not build them. RenderFrame prepares anything new (spawned
     * records, edited materials, hot reloads, shader overrides, swapchain recreation) the same way before it
     * records; HEPHAESTUS_PIPELINE_PREPARE=0 turns preparation off (pipelines are then built at first draw).
     * @return Milliseconds spent.
     */
    double PrepareScene(const RenderScene& scene, bool playing = true);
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
    /// Material identities this renderer resolves (assets, built-ins). Hosts pass it to RenderScene::Synchronize
    /// (RenderSceneSyncOptions::materials) so records' own materials get identities in the same store.
    const std::shared_ptr<Hephaestus::MaterialStore>& Materials() const { return m_materialStore; }
    uint32_t GetMaxMaterialTextureSize() const { return m_maxMaterialTextureSize; }

    /**
     * @brief A full-screen rifle scope drawn by the tone map pass: the scene through a round lens (barrel
     * distortion, colour fringing and darker edges), a dark tube around it, black outside and an optional
     * mil-dot reticle. A radius of 0 turns it off.
     */
    struct ScopeLens {
        float radius = 0.0f;         ///< lens radius as a fraction of the screen height
        float distortion = 0.12f;    ///< barrel distortion at the lens edge
        float aberration = 0.006f;   ///< colour fringing at the edge, as a fraction of the radius
        float edgeDarkening = 0.45f; ///< 0 to 1
        float ringWidth = 0.14f;     ///< the tube's width, as a fraction of the radius
        float opacity = 1.0f;        ///< fades the whole scope in and out
        bool reticle = true;
    };
    void SetScopeLens(const ScopeLens& lens) { m_scopeLens = lens; }
    const ScopeLens& GetScopeLens() const { return m_scopeLens; }

    // --- Runtime HUI Overlay ---

    /**
     * @brief Provide the current HUI draw commands to render as an overlay.
     * The vector must stay alive until RenderFrame() (which consumes it)
     * returns. Pass an empty list or skip calling to draw no overlay.
     */
    void SubmitHUICommands(const std::vector<Hephaestus::HephaestusUI::UIDrawCommand>& commands);

    /** @brief True when the Vulkan HUI overlay backend was initialized. */
    bool HasHUIOverlay() const;

    // --- Mesh Library Management ---

    /**
     * @brief Add a mesh to the library.
     * @param mesh MeshGPU to add (takes ownership)
     * @return Handle to the mesh
     */
    size_t AddMesh(MeshGPU mesh);

    /**
     * @brief Upload static mesh data to device-local buffers and add it to the library.
     * @return Mesh handle, or MeshRendererComponent::InvalidMesh when there is no geometry
     */
    size_t AddStaticMesh(const std::string& name, const MeshData& data,
                         const std::filesystem::path& sourcePath, bool imported);

    /**
     * @brief Upload a skinned mesh (rest-pose bone UBO, eval/palette joint indices).
     */
    size_t AddSkinnedMesh(const std::string& name,
                          const std::vector<SkinnedVertex>& vertices,
                          const std::vector<uint32_t>& indices,
                          const std::vector<MeshData::Submesh>& submeshes,
                          const AABB& bounds,
                          const std::vector<Mat4>& bonePalette,
                          const std::filesystem::path& sourcePath,
                          bool imported = false);

    /**
     * @brief Get mesh by handle.
     * @param handle Mesh handle from AddMesh
     * @return Pointer to mesh or nullptr if invalid
     */
    MeshGPU* GetMesh(size_t handle);

    /**
     * @brief Get mesh handle by source key.
     * @param sourceKey Mesh source key (path)
     * @return Handle or SIZE_MAX if not found
     */
    size_t GetMeshHandle(const std::string& sourceKey) const;

    // Static, visible mesh triangles in world space for probe baking. Editor only: packaged games keep no CPU copy.
    // Extracts its own RenderScene from the scene, as an offline consumer.
    ProbeBakeGeometry CollectProbeBakeGeometry(Scene& scene);
    bool ProbeHardwareRayTracingAvailable() const { return m_probeGI.HardwareRayTracingAvailable(); }

    /**
     * @brief Register an additional lookup key (alias) for an existing mesh.
     * @param aliasKey Alternative key (e.g. relative asset path)
     * @param handle   Handle returned by AddMesh
     *
     * This allows the same mesh to be found by both its absolute source
     * path and a portable relative path such as "assets/meshes/Cube.glb".
     */
    void AddMeshAlias(const std::string& aliasKey, size_t handle);

    /** Destroy GPU mesh data keyed by source/alias so the next upload recreates it. */
    void InvalidateMesh(const std::string& sourceKey);

    /// RenderMeshBoundsSource: bounds of the geometry behind a handle. Hosts pass the renderer as
    /// RenderSceneSyncOptions::meshBounds so render scene bounds describe what is drawn.
    bool MeshBounds(size_t meshHandle, Hephaestus::RenderMeshBounds& out) const override;
    uint64_t MeshBoundsRevision() const override { return m_meshBoundsRevision; }

    /// Main-view camera culling of the main and ID passes (default spatial; HEPHAESTUS_VISIBILITY=off|linear|spatial
    /// at startup). Off draws every eligible record, for comparisons with identical camera and settings.
    void SetVisibilityMode(Hephaestus::VisibilityMode mode) { m_visibilityMode = mode; }
    Hephaestus::VisibilityMode GetVisibilityMode() const { return m_visibilityMode; }

    /// Automatic instancing of compatible draws (default on; HEPHAESTUS_INSTANCING=0 at startup turns it off).
    /// Off issues one draw per instance from the same rows, stream and order, for comparisons.
    void SetInstancingEnabled(bool enabled) { m_instancingEnabled = enabled; }
    bool GetInstancingEnabled() const { return m_instancingEnabled; }

    /// Per-view shadow caster culling of the cascade, spot and point face passes (default spatial;
    /// HEPHAESTUS_SHADOW_CULLING=off|linear|spatial at startup). Independent of main-view visibility and instancing.
    /// Off draws every caster in every cascade and every caster within a local light's range, as before culling.
    void SetShadowCullingMode(Hephaestus::VisibilityMode mode) { m_shadowCullingMode = mode; }
    Hephaestus::VisibilityMode GetShadowCullingMode() const { return m_shadowCullingMode; }

    /// Persistent resolved materials (default on; HEPHAESTUS_MATERIAL_CACHE=0 at startup turns it off). Off resolves
    /// every record's materials and rebuilds their data every frame, as before the registry, for comparisons; the
    /// registry still deduplicates and uploads only changed entries.
    void SetMaterialCacheEnabled(bool enabled) { m_materialCacheEnabled = enabled; }
    /// Whether material files and model defaults are rechecked on disk while rendering (editor hot reload). A packaged
    /// game's assets don't change, so its host turns this off and resolved paths stay as first loaded.
    void SetAssetChangeChecks(bool enabled) { m_assetChangeChecks = enabled; }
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

    /**
     * @brief Upload a mesh that is replaced often (construction shapes) into host-visible buffers.
     * Replacing never waits on the GPU: the previous buffers are released once no frame in flight reads them.
     * @param handle Slot to replace, or MeshRendererComponent::InvalidMesh for a new slot
     * @return The slot holding the mesh, or InvalidMesh when there is no geometry
     */
    size_t UploadDynamicMesh(size_t handle, const std::string& name, const MeshData& data);
    /** Free a slot from UploadDynamicMesh; its buffers are released after the frames in flight. */
    void ReleaseDynamicMesh(size_t handle);

    /** Wait until in-flight frames finish. Required before destroying GPU meshes. */
    void WaitGpuIdle();

    /**
     * @brief Get total mesh count.
     */
    size_t GetMeshCount() const { return m_meshLibrary.size(); }

    /**
     * @brief Access mesh library directly (for compatibility with existing code).
     */
    std::vector<MeshGPU>& GetMeshLibrary() { return m_meshLibrary; }
    const std::vector<MeshGPU>& GetMeshLibrary() const { return m_meshLibrary; }

    // --- Entity ID Picking ---

    /**
     * @brief Queue a GPU pick at swapchain pixel coordinates (see QtEditorEngine toPixelCoords).
     * @return Stale lastPickedEntity; use TakeViewportPickResult after the next successful frame
     *         to read the resolved id once GPU readback completes (typically one frame later).
     */
    uint32_t PickEntityAt(uint32_t screenX, uint32_t screenY);

    /**
     * @brief If a pick readback finished at the start of the last RenderFrame, return the entity id once.
     * @param outEntityId Raw uint32 entity handle; UINT32_MAX means empty / background.
     */
    bool TakeViewportPickResult(uint32_t& outEntityId);

    /**
     * @brief Check if ID picking is available.
     */
    bool IsPickingAvailable() const { return m_idPicker.initialized; }

    // One-shot readback of the completed editor frame, after 3D/editor/HUI drawing.
    // Request on the render thread; PollFrameCapture never waits for the GPU.
    struct FrameCapture {
        uint32_t width = 0, height = 0;
        uint64_t frame = 0;
        std::vector<uint8_t> rgba;
    };
    bool RequestFrameCapture(std::string& outError);
    bool PollFrameCapture(FrameCapture& out, std::string& outError);
    void CancelFrameCapture();

    // --- Transform Gizmo (Editor only) ---

    /**
     * @brief Get the transform gizmo for direct manipulation.
     */
    VulkanGizmo* GetGizmo() { return &m_gizmo; }
    
    /**
     * @brief Check if gizmo is available.
     */
    bool IsGizmoAvailable() const { return m_gizmoInitialized; }

    /**
     * @brief Update gizmo state for rendering.
     * @param selectedEntity Entity handle to manipulate (entt::null if none)
     * @param transform Transform of the selected entity
     * @param viewMatrix Current view matrix
     * @param projMatrix Current projection matrix
     * @param cameraPos Camera position
     * @param mode Gizmo mode (translate/rotate/scale)
     * @param space Coordinate space (world/local)
     */
    void UpdateGizmoState(uint32_t selectedEntity, const Mat4& transform,
                          const Mat4& viewMatrix, const Mat4& projMatrix,
                          const Vec3& cameraPos, int mode, int space);

    /**
     * @brief Check if gizmo is being hovered at screen coordinates.
     * @param screenX X coordinate in viewport pixels
     * @param screenY Y coordinate in viewport pixels  
     * @param outAxis Output: hovered axis (-1 if none)
     * @return true if hovering over gizmo
     */
    bool CheckGizmoHover(float screenX, float screenY, const Mat4& viewMatrix, 
                         const Mat4& projMatrix, int& outAxis);

    // --- Accessors ---

    VulkanDevice* GetDevice() const { return m_device; }
    VulkanSwapchain* GetSwapchain() const { return m_swapchain; }

    // --- Profiling (read-only; see RendererDiagnostics.h) ---
    const FrameSampleHistory& FrameHistory() const { return m_frameHistory; }
    uint64_t RenderedFrameCount() const { return m_renderedFrameCount; }
    const GpuPassTimer& GpuTimer() const { return m_gpuTimer; }
    /** Most recent frame whose GPU timestamps have been read (0 when none). */
    uint64_t LatestGpuFrame() const { return m_latestGpuFrame; }
    VulkanPipeline* GetPipeline() const { return m_pipeline.get(); }

    /** True when a wireframe graphics pipeline was created (requires fillModeNonSolid). */
    bool SupportsWireframe() const;

private:
    // Initialization helpers
    bool createPipeline();
    bool createSyncObjects();
    bool createCommandBuffers();
    bool createUniformBuffers();
    bool createDescriptorSets();
    bool createShadowResources();
    bool createBillboardResources();
    bool createSkinnedBoneLayout();
    bool createSkinnedMainPipelines();
    bool createSkinnedShadowPipeline();
    bool createSkinnedOutlinePipelines();
    bool createSkinnedIdPipelines();
    void cleanupSkinnedGraphicsPipelines();
    void cleanupSkinnedResources();
    void allocateSkinnedBoneDescriptor(MeshGPU& mesh);
    VkDescriptorSet resolveSkinnedBoneSet(const RenderObject& object, const MeshGPU& mesh);
    void destroyCharacterBonePalettes();
    VkPipeline getSkinnedPipeline(bool backfaceCulling, bool wireframe) const;

    // Per-frame helpers
    void updateCameraUBO(uint32_t imageIndex, const RenderCamera& camera,
                         const FrameRenderConfig& config);
    void updateLightingUBO(uint32_t imageIndex, const RenderScene* scene, const RenderCamera& camera);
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
    void recordOutlines(VkCommandBuffer cmd, uint32_t imageIndex, const RenderScene* scene, 
                        const FrameRenderConfig& config);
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
    void recordBloom(VkCommandBuffer cmd, const EnvironmentComponent::PostProcess& post);
    bool createOutlineResources();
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
    bool m_initialized = false;
    bool m_swapchainDirty = false;
    bool m_deviceLost = false;
    uint32_t m_pendingWidth = 0;
    uint32_t m_pendingHeight = 0;

    // External resources (not owned)
    VulkanDevice* m_device = nullptr;
    VulkanSwapchain* m_swapchain = nullptr;

    // Runtime HUI overlay (Vulkan backend for the packaged game UI)
    std::unique_ptr<Hephaestus::HephaestusUI::VulkanHUIRenderer> m_uiOverlay;
    const std::vector<Hephaestus::HephaestusUI::UIDrawCommand>* m_uiCommands = nullptr;
    bool m_uiCommandsSubmitted = false;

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

    // Mesh library
    std::vector<MeshGPU> m_meshLibrary;
    std::unordered_map<std::string, size_t> m_meshLibraryLookup;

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
        VkPipelineLayout outlineLayout = VK_NULL_HANDLE;
        VkPipeline outlinePipeline = VK_NULL_HANDLE;
        VkPipeline outlineMaskPipeline = VK_NULL_HANDLE;
        VkPipelineLayout idLayout = VK_NULL_HANDLE;
        VkPipeline idPipeline = VK_NULL_HANDLE;
        VkPipeline idPipelineBackface = VK_NULL_HANDLE;
    };
    SkinnedPass m_skinned;

    // One palette per frame in flight: a frame still on the GPU keeps reading its own pose while the next is written.
    // Keyed by RenderObjectId::Key(); a buffer is rewritten only when its object's pose version moved on.
    struct CharacterBoneGpu {
        VulkanBuffer buffers[MAX_FRAMES_IN_FLIGHT];
        VkDescriptorSet sets[MAX_FRAMES_IN_FLIGHT] = {};
        uint64_t writtenVersion[MAX_FRAMES_IN_FLIGHT] = {};
        uint64_t lastUsedFrame = 0;
    };
    std::unordered_map<uint64_t, CharacterBoneGpu> m_characterBonePalettes;
    // Renderer-owned derived state per render object: generation of the object whose hidden-mesh textures were
    // loaded, by RenderObjectId::index.
    struct RetiredMesh {
        MeshGPU mesh;
        uint64_t lastUsedFrame = 0;
    };
    std::unordered_map<uint64_t, RetiredMesh> m_retiredMeshes;
    uint64_t m_nextRetiredMesh = 0;
    std::vector<size_t> m_freeDynamicMeshSlots;
    void retireMesh(MeshGPU&& mesh);
    uint64_t m_frameSerial = 0;
    uint64_t m_meshBoundsRevision = 1;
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
        bool linear = false;
    };
    uint32_t m_maxMaterialTextureSize = 0;
    ScopeLens m_scopeLens;
    std::vector<MaterialTextureSlot> m_materialTextureSlots;
    std::unordered_map<std::string, uint32_t> m_materialTextureLookup;
    std::vector<std::vector<uint32_t>> m_pendingTextureSlotUpdates;
    uint32_t m_defaultMaterialTextureSlot = 0;
    static constexpr uint32_t kMaxMaterialTextureSlots = 128;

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
    Hephaestus::MaterialRef builtinMaterial(BuiltinMaterial& builtin, const MaterialComponent& values);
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
        uint32_t Slot(const std::string& path, bool linear) override
        {
            return renderer.ensureMaterialTextureSlot(path, linear);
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
    uint32_t ensureMaterialTextureSlot(const std::string& rawPath, bool linear = false);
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
        void Destroy();
    };
    ShadowMap m_directionalShadow;

    // Point and spot light shadows share one depth atlas of 512x512 tiles (shaders/triangle.frag:localShadow).
    static constexpr uint32_t kLocalShadowTile = 512;
    static constexpr uint32_t kLocalShadowColumns = 8;
    static constexpr uint32_t kLocalShadowRows = 4;
    static constexpr int kMaxShadowedPointLights = 4;  // six tiles each
    static constexpr int kMaxShadowedSpotLights = 8;
    ShadowMap m_localShadow;  // shares m_directionalShadow's render pass, pipelines and sampler
    struct LocalShadowJob {
        Mat4 viewProj;
        Vec3 lightPos;
        float range = 0.0f;
        uint32_t tile = 0;
        int face = -1;  // point light face 0-5, -1 for a spot light
    };
    std::vector<LocalShadowJob> m_localShadowJobs;  // filled by updateLightingUBO, drawn by recordLocalShadowPass
    bool m_traceShadows = false;    // some light asked for ray-traced shadows this frame (set by updateLightingUBO)
    bool m_sunRayTraced = false;    // the sun's shadow is ray traced, so the cascade pass is skipped
    bool createLocalShadowResources();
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
        std::vector<BatchRange> localShadows;   // one per m_localShadowJobs entry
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
    } m_drawLists;
    bool m_materialOverflowLogged = false;
    void prepareDrawLists(const RenderScene* scene, const FrameRenderConfig& config, uint32_t imageIndex);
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

    std::chrono::steady_clock::time_point m_startTime = std::chrono::steady_clock::now();  // material graph Time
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

        // Environment texture (loaded HDRI or fallback)
        VulkanTexture environmentTexture;
        IrradianceSH irradianceSH{};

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
        bool LoadHDRI(const std::string& path, VmaAllocator allocator,
                      VkPhysicalDevice physDevice, VkCommandPool cmdPool, VkQueue queue,
                      VkDevice device);
        void UpdateDescriptorSet(uint32_t imageIndex, VkBuffer cameraUBO, VkDevice device);
        void Draw(VkCommandBuffer cmd, uint32_t imageIndex, const SkyboxPushConstants& pc);
        void Cleanup(VmaAllocator allocator, VkDevice device);

    private:
        VkDevice m_device = VK_NULL_HANDLE;
        void CreateCubeVertexBuffer(VmaAllocator allocator);
        void CreateDescriptorSetLayout(VkDevice device);
        void CreatePipeline(VkDevice device, VkRenderPass renderPass, VkExtent2D extent);
        static std::vector<char> ReadShaderFile(const std::string& name);
        VkShaderModule CreateShaderModule(VkDevice device, const std::vector<char>& code);
    };
    Skybox m_skybox;
    bool createSkyboxResources();
    std::string m_lastSkyboxPath;  // For live-editing change detection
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
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        uint32_t frame = 0;
        bool bloomThisFrame = false;
    };
    ToneMap m_toneMap;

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

    // Selection outline
    struct OutlineRenderer {
        bool initialized = false;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkPipeline maskPipeline = VK_NULL_HANDLE; // Depth-only pass so hidden meshes still clip the hull
        VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
        
        // Uses the same descriptor set layout as the main pipeline (camera UBO)
        struct OutlinePushConstants {
            Mat4 model;
            float expand;
            float padding[3];
        };
        
        void Init(VkDevice device, VkRenderPass renderPass, VkExtent2D extent,
                  VkDescriptorSetLayout cameraDescLayout, VmaAllocator allocator);
        void Recreate(VkDevice device, VkRenderPass renderPass, VkExtent2D extent,
                      VkDescriptorSetLayout cameraDescLayout);
        void Draw(VkCommandBuffer cmd, VkDescriptorSet cameraDescSet, 
                  VkBuffer vertexBuffer, VkBuffer indexBuffer, uint32_t indexCount,
                  const Mat4& modelMatrix, bool depthMaskFirst);
        void Cleanup(VkDevice device);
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
    Mat4 m_frameViewMatrix = Mat4::Identity();        // camera of the frame being recorded
    Mat4 m_frameProjectionMatrix = Mat4::Identity();
    Vec3 m_frameCameraPos = Vec3(0, 0, 0);
    Mat4 m_frameViewFrame = Mat4::Identity();         // forward/up/right world frame of the frame's view

    bool m_editorOverlays = false;
};

// Releases and erases the entries (with a lastUsedFrame) that no frame still in flight can be reading.
template <typename Map, typename Release>
void RetireIdleEntries(Map& entries, uint64_t frame, uint64_t framesInFlight, Release&& release)
{
    for (auto it = entries.begin(); it != entries.end();) {
        if (frame - it->second.lastUsedFrame >= framesInFlight) {
            release(it->second);
            it = entries.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace Hephaestus

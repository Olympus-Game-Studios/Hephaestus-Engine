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
#include <filesystem>

#include "VulkanPipeline.h"
#include "VulkanBuffer.h"
#include "VulkanTexture.h"
#include "FrameScene.h"
#include <array>
#include "VulkanGizmo.h"
#include "VulkanLightGizmo.h"
#include "SkyIrradiance.h"
#include "EnvironmentResources.h"
#include "ProbeBake.h"
#include "ProbeGI.h"
#include "../Assets/CompiledMaterialShader.h"
#include "RenderQuality.h"
#include "TemporalResolve.h"
#include "FsrUpscaler.h"
#include "Screenshots.h"
#include "MotionVectors.h"
#include "PostEffects.h"
#include "GpuFrameTimer.h"
#include "../Assets/MeshAsset.h"
#include "../Assets/DerivedDataCache.h"
#include "../Assets/DetailBake.h"
#include "../Core/BackgroundJobs.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include "RenderTypes.h"
#include "../Core/EditorDebugDraw.h"
#include "OverlayRenderer.h"

// Forward declarations
class VulkanDevice;
class VulkanSwapchain;
class VulkanPipeline;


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
    Wireframe = 2,
    Levels = 3,   ///< each mesh coloured by the version drawn (original grey, simpler ones green to red; blue tint = surface detail)
    LightCost = 4 ///< each pixel coloured by how many point and spot lights reach it (blue few, red many)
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
    /// The world ray through (u, v) of a view of this camera at aspect = width / height, u and v from 0 at the
    /// top-left corner to 1 at the bottom-right (CameraViewRay with the matrices the frame is drawn with).
    Ray ViewRay(float aspect, float u, float v) const;
    
    // Helper to get camera position as array
    void GetPosition(float* outPos) const {
        outPos[0] = positionX;
        outPos[1] = positionY;
        outPos[2] = positionZ;
    }
};

inline constexpr const char* kEditorCameraMeshKey = ".engine/meshes/Camera.glb";
inline constexpr float kEditorCameraMeshScale = 0.3f; // Camera.glb is about a metre long

/**
 * @brief Configuration for frame rendering.
 */
struct FrameRenderConfig {
    /// Temporal upscaling in Play and packaged games: the scene is drawn at this fraction of the output size (0.33 to
    /// 1) with a sub-pixel jitter, and the temporal resolve builds the full-size picture over frames.
    float renderScale = 1.0f;
    /// Jitter at full resolution too (temporal anti-aliasing at native size).
    bool temporalAntiAliasing = false;
    bool renderSkybox = true;
    bool renderShadows = true;
    bool renderGizmo = true;
    bool renderBillboards = true;
    bool renderOutlines = true;
    bool renderGrid = true;         // World grid overlay (editor viewport only)
    bool renderGIProbes = false;    // Camera-following GI probes as spheres (editor viewport only)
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
    int meshesCulled = 0;        // outside the camera frustum this frame
    uint64_t triangles = 0;      // drawn in the main view's scene pass
    int meshesReduced = 0;       // drawn at a coarser automatic level (MeshLod)
    uint64_t trianglesSaved = 0; // triangles those coarser levels left out
    int pointLights = 0;         // in the lighting UBO this frame
    int spotLights = 0;
    int lightsDropped = 0;       // enabled point and spot lights past the light grid's 1,024
    int localShadowTiles = 0;    // point/spot shadow atlas tiles in use
    int localShadowTilesCached = 0; // of those, reused from an earlier frame (nothing in their light's reach changed)
    float cpuWaitMs = 0.0f;      // blocked on frame fences and image acquire before recording
    float cpuRenderMs = 0.0f;    // recording and submitting after the wait
    float cpuPresentMs = 0.0f;   // inside vkQueuePresentKHR, which can block under FIFO (vsync)
    float frameIntervalMs = 0.0f;  // time since the previous frame started recording
    float probeGIGpuMs = -1.0f;  // last measured probe GI update, negative when unknown or inactive
    GpuFrameTimes gpu;           // per-stage GPU time, averaged over recent frames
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
struct LightGridLight;  // one light of the frame's light grid (EngineFrameRenderer.cpp)

class EngineFrameRenderer {
public:
    EngineFrameRenderer();
    ~EngineFrameRenderer();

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
     * @param frame What to draw (null for an empty frame); read only during the call
     * @param camera Camera data for view/projection
     * @param config Render configuration
     * @param deltaTime Time since last frame in seconds
     * @return true if frame was rendered successfully
     */
    bool RenderFrame(const FrameScene* frame, const RenderCamera& camera,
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
    // Device-local memory this process uses and the budget the driver gives it, in bytes (VMA heap budgets).
    void GetGpuMemory(uint64_t& usedBytes, uint64_t& budgetBytes) const;

    // Visual quality tier; Init sets DefaultRenderQuality for the GPU. Takes effect on the next frame.
    void SetRenderQuality(RenderQuality quality) { m_renderQuality = quality; }
    RenderQuality GetRenderQuality() const { return m_renderQuality; }
    bool RayTracingAvailable() const { return m_probeGI.HardwareRayTracingAvailable(); }
    RenderQualityProfile GetRenderQualityProfile() const {
        return ResolveRenderQuality(m_renderQuality, RayTracingAvailable());
    }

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
    /// Builds prepared (block-compressed) textures in the background: the editor passes Hephaestus::PrepareTexture
    /// (TextureBuild), which the game does not link. Without one, textures without a prepared copy are decoded.
    using TexturePreparer = bool (*)(const std::filesystem::path&, Hephaestus::TextureUsage, DerivedDataCache*, bool,
                                     Hephaestus::PreparedTexture&, std::string&, bool*);
    void SetTexturePreparer(TexturePreparer preparer) { m_texturePreparer = preparer; }
    /// Compresses environments (BC6H) in the background: the editor passes TextureBuild's CompressEnvironmentResources.
    void SetEnvironmentCompressor(EnvironmentCompressor compressor) { m_environmentCompressor = compressor; }
    /// Each loaded material texture: its file, use, format, sizes and GPU memory (for texture statistics).
    struct MaterialTextureInfo {
        std::string file;
        Hephaestus::TextureUsage usage;
        bool prepared;
        Hephaestus::TextureFormat format;
        uint32_t sourceWidth, sourceHeight, width, height, levels;
        size_t gpuBytes;
    };
    std::vector<MaterialTextureInfo> MaterialTextureStats() const;

    /// Draws a material that is not a file (the Material Editor preview's) with a compiled graph; null removes it.
    /// The component must stay at the same address while the override is set.
    void SetMaterialShaderOverride(const RenderMaterial* material, const CompiledMaterialShader* shader);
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

    // --- Overlay drawn over the finished frame (the packaged game's UI) ---

    /// Takes the overlay and starts it on this renderer's swapchain (now, or in Init). Returns it, or null when it
    /// could not start. It draws in the overlay subpass on frames where it has draw commands.
    IOverlayRenderer* SetOverlayRenderer(std::unique_ptr<IOverlayRenderer> overlay);
    IOverlayRenderer* GetOverlayRenderer() const { return m_uiOverlay.get(); }

    // --- Mesh Library Management ---

    /**
     * @brief Add a mesh to the library.
     * @param mesh MeshGPU to add (takes ownership)
     * @return Handle to the mesh
     */
    size_t AddMesh(MeshGPU mesh);

    /**
     * @brief Upload static mesh data to device-local buffers and add it to the library.
     * @return Mesh handle, or RenderMesh::InvalidMesh when there is no geometry
     */
    /// Automatic decimation: the largest error, in drawn pixels, a coarser level of a static mesh may show.
    /// 0 draws every mesh's original geometry. Levels are built when a mesh is added (AddStaticMesh).
    void SetMeshLodPixelError(float pixels) { m_lodPixelError = std::max(0.0f, pixels); }
    float GetMeshLodPixelError() const { return m_lodPixelError; }
    /// Instance batching: runs of identical draws (same mesh range, material and state) as one instanced draw.
    void SetInstanceBatching(bool enabled) { m_instanceBatching = enabled; }
    /// A screenshot is queued or being read back (offline export waits for each frame's).
    bool HasPendingScreenshots() const { return m_screenshotCapturing || !ScreenshotRequests::Instance().Empty(); }
    size_t AddStaticMesh(const std::string& name, const MeshData& data,
                         const std::filesystem::path& sourcePath, bool imported);
    /// Uploads `data` again into an existing static mesh's slot (its Optimise settings changed); the old buffers are
    /// released after the frames in flight.
    void ReplaceStaticMesh(size_t handle, const MeshData& data);
    /// Where static meshes' automatic levels are cached (derived data) and relative model paths resolve: the project
    /// in the editor (writable), the package in a game (read only; a build prepares every model's levels).
    void SetDerivedDataRoot(const std::filesystem::path& root, bool writable);
    /// Editor: static meshes appear at once with their original geometry, and their levels and surface detail are
    /// prepared on a worker thread and swapped in when ready, so the artist can keep working. Replacing or
    /// invalidating a mesh cancels its pending preparation.
    void SetBackgroundMeshPreparation(bool enabled) { m_backgroundMeshes = enabled; }
    /// Meshes whose levels are still being prepared (editor status), and whether one of them is.
    size_t PendingMeshPreparations() const;
    bool IsMeshPreparing(size_t handle) const;
    /// Stops the preparation queued for a mesh (it keeps what it has).
    void CancelMeshPreparation(size_t handle);

    /// Asynchronous resources (games): models are imported, textures decoded and skies decoded on worker threads
    /// and uploaded within a per-frame budget, so loading never stalls a frame. Until then a mesh is not drawn, a
    /// texture shows its material's colour and the previous sky stays. The game holds a scene's simulation (and so
    /// its cinematic clock) until PendingResources() reaches 0, and prepares a cinematic's next scene while it plays.
    void SetAsyncResources(bool enabled) { m_asyncResources = enabled; }
    bool AsyncResources() const { return m_asyncResources; }
    /// Milliseconds of uploads per frame (a scene being prepared behind a black frame may take more).
    void SetUploadBudgetMs(double ms) { m_uploadBudgetMs = ms; }
    /// A model file's static mesh, loading in the background: its handle at once (drawn once ready), or the handle
    /// `key` already has. `file` is the model on disk; `key` is how scenes name it (and where its derived data is).
    size_t RequestStaticMesh(const std::string& key, const std::filesystem::path& file);
    /// Starts preparing what `frame` will draw: its materials' textures and its sky (its meshes are requested by the
    /// host, which resolves their files). Used for the scene being loaded and for one coming up next.
    /// With a budget it stops after about budgetMs and returns where to go on from (rom next time); SIZE_MAX when
    /// it has done the whole scene. A scene prepared ahead can so be spread over frames.
    size_t PrepareSceneResources(const FrameScene& frame, const FrameRenderConfig& config, size_t from = 0,
                                 double budgetMs = 1.0e30);
    /// Resources requested and not ready yet (meshes, textures, the sky); ones that failed are not counted.
    size_t PendingResources() const;
    /// Meshes that finished loading since the last call (their submesh counts are known now).
    std::vector<size_t> TakeLoadedMeshes();
    /// Applies finished background work without drawing (a scene change holding the last picture on screen):
    /// uploads within the budget, and the scene's sky once it is decoded.
    void PumpResources(const FrameScene* frame, const FrameRenderConfig& config);
    /// Where a game keeps environment derived data (a writable folder; the package's own cache is read only).
    void SetEnvironmentCacheRoot(const std::filesystem::path& root)
    {
        m_environmentCache.SetRoot(root);
        m_environmentCacheSet = !root.empty();
    }
    /// GPU memory of the loaded sky, reflection map and their levels.
    size_t EnvironmentGpuBytes() const { return m_skybox.gpuBytes; }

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
    ProbeBakeGeometry CollectProbeBakeGeometry(const FrameScene& frame);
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

    /**
     * @brief Upload a mesh that is replaced often (construction shapes) into host-visible buffers.
     * Replacing never waits on the GPU: the previous buffers are released once no frame in flight reads them.
     * @param handle Slot to replace, or RenderMesh::InvalidMesh for a new slot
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

    // --- Camera views (editor camera previews) ---

    /// Another camera drawn each frame into its own image, lit and post-processed like the main view but without
    /// editor overlays and with hidden-in-game meshes left out. Shadow cascades follow the main camera.
    struct CameraViewRequest {
        uint64_t id = 0;              ///< caller's key for TakeCameraViewPixels
        RenderCamera camera;
        uint32_t width = 0, height = 0;
        bool readback = false;        ///< copy the picture to the CPU (TakeCameraViewPixels)
        bool overlay = false;         ///< copy it over the main view, framed, at overlayX/overlayY (pixels)
        int32_t overlayX = 0, overlayY = 0;
    };
    static constexpr uint32_t kMaxCameraViews = 4;
    /// The views drawn from the next frame on, until changed; the first kMaxCameraViews are kept.
    void SetCameraViews(std::vector<CameraViewRequest> views);
    struct CameraViewPixels {
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> rgba;    ///< 8-bit sRGB, opaque
    };
    /// The newest finished readback of the view with this id since the last call; false when there is none.
    bool TakeCameraViewPixels(uint64_t id, CameraViewPixels& out);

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
    VkDescriptorSet resolveSkinnedBoneSet(RenderId id, std::span<const Mat4> bonePalette, const MeshGPU& mesh);
    void destroyCharacterBonePalettes();
    VkPipeline getSkinnedPipeline(bool backfaceCulling, bool wireframe) const;

    // Per-frame helpers
    void updateCameraUBO(uint32_t imageIndex, const RenderCamera& camera,
                         const FrameRenderConfig& config);
    void updateLightingUBO(uint32_t imageIndex, const FrameScene& frame, const RenderCamera& camera);
    void recordShadowPass(VkCommandBuffer cmd, uint32_t imageIndex, const FrameScene* frame, const RenderCamera& camera,
                          const FrameRenderConfig& config);
    // frameSlot picks the per-view camera/material buffers and descriptor sets (imageIndex for the main view).
    void recordMainPass(VkCommandBuffer cmd, uint32_t imageIndex, uint32_t frameSlot, const FrameScene* frame,
                        const FrameRenderConfig& config);
    void recordBillboards(VkCommandBuffer cmd, uint32_t imageIndex, const FrameScene* frame);
    void recordLightGizmos(VkCommandBuffer cmd, uint32_t imageIndex, const FrameScene* frame,
                           const FrameRenderConfig& config);
    bool recordOutlineMask(VkCommandBuffer cmd, uint32_t imageIndex, const FrameScene* frame,
                           const FrameRenderConfig& config);
    void recordOutlines(VkCommandBuffer cmd);
    void recordGrid(VkCommandBuffer cmd, uint32_t imageIndex, const FrameRenderConfig& config);
    void recordDebugOverlay(VkCommandBuffer cmd, uint32_t imageIndex, const FrameRenderConfig& config);
    void recordHUIOverlay(VkCommandBuffer cmd, uint32_t imageIndex);
    bool createUIResources();
    bool createGridResources();
    bool createDebugOverlayResources();
    void cleanupDebugOverlayResources();
    bool createToneMapResources();
    void cleanupToneMapResources();
    void recordToneMap(VkCommandBuffer cmd, const FrameScene* frame);
    bool createBloomResources();
    void cleanupBloomResources();
    bool bloomEnabled(const FrameScene* frame);
    void recordBloom(VkCommandBuffer cmd, const RenderEnvironment::PostProcess& post);
    bool createOutlineResources();
    void cleanupOutlineResources();
    
    // ID picking helpers
    bool createIdPickerResources();
    void recordIdPass(VkCommandBuffer cmd, uint32_t imageIndex, const FrameScene* frame,
                      const FrameRenderConfig& config);
    void cleanupIdPickerResources();
    uint32_t resolvePickRegion() const;
    
    // Gizmo helpers (Editor only)
    bool createGizmoResources();
    void cleanupGizmoResources();
    bool createLightGizmoResources();
    void cleanupLightGizmoResources();

    // Cleanup helpers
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
    // Instance batching: model matrices of batched draws, one buffer per frame slot (index 0 unused: instance 0
    // reads the push constant), filled from 1 each frame; and the set the shadow pipeline reads them through.
    static constexpr uint32_t kMaxBatchedInstances = 32768;
    std::vector<VulkanBuffer> m_instanceBuffers;
    std::vector<Mat4*> m_instanceMapped;
    std::vector<std::vector<Mat4>> m_instanceStaging;  // written here, copied to the mapped buffer a batch at a time
    void uploadInstances(uint32_t slot, uint32_t first, uint32_t count);
    std::vector<uint32_t> m_instanceCursor;
    VkDescriptorSetLayout m_shadowInstanceSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_shadowInstancePool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> m_shadowInstanceSets;
    // The next instance slot holding `model` in this frame slot's buffer; 0 when it is full (draw unbatched).
    uint32_t batchInstance(uint32_t slot, const Mat4& model);
    bool m_instanceBatching = true;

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
        VkPipeline outlineMaskPipeline = VK_NULL_HANDLE;
        VkPipelineLayout idLayout = VK_NULL_HANDLE;
        VkPipeline idPipeline = VK_NULL_HANDLE;
        VkPipeline idPipelineBackface = VK_NULL_HANDLE;
    };
    SkinnedPass m_skinned;

    // One palette per frame in flight: a frame still on the GPU keeps reading its own pose while the next is written.
    struct CharacterBoneGpu {
        VulkanBuffer buffers[MAX_FRAMES_IN_FLIGHT];
        VkDescriptorSet sets[MAX_FRAMES_IN_FLIGHT] = {};
        uint64_t writtenFrame[MAX_FRAMES_IN_FLIGHT] = {};
        uint64_t lastUsedFrame = 0;
        // Last frame's pose, for motion vectors: its own buffer per frame in flight, so it is never rewritten while
        // a frame still reads it.
        VulkanBuffer previousBuffers[MAX_FRAMES_IN_FLIGHT];
        VkDescriptorSet previousSets[MAX_FRAMES_IN_FLIGHT] = {};
        std::vector<Mat4> lastPalette;
    };
    VkDescriptorSet previousSkinnedBoneSet(RenderId id);
    std::unordered_map<uint32_t, CharacterBoneGpu> m_characterBonePalettes;
    struct RetiredMesh {
        MeshGPU mesh;
        uint64_t lastUsedFrame = 0;
    };
    std::unordered_map<uint64_t, RetiredMesh> m_retiredMeshes;
    uint64_t m_nextRetiredMesh = 0;
    std::vector<size_t> m_freeDynamicMeshSlots;
    void retireMesh(MeshGPU&& mesh);
    uint64_t m_frameSerial = 0;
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

    // Per-frame material UBO parameters
    VkDeviceSize m_materialStride = 0;           // Aligned stride for one material in the dynamic UBO
    static constexpr uint32_t kMaxMaterialsPerFrame = 1024;

    // Material asset cache (hot-reloads from .hematerial files)
    // A material's compiled graph (`.hemshader`); its pipelines are built on first draw and dropped with the swapchain.
    struct MaterialShaderProgram {
        CompiledMaterialShader compiled;
        SurfacePipelines pipelines;
        bool pipelinesFailed = false;
    };
    struct MaterialCacheEntry {
        RenderMaterial material;
        std::filesystem::file_time_type lastWriteTime{};
        std::filesystem::file_time_type shaderWriteTime{};
        std::unique_ptr<MaterialShaderProgram> shader;
    };
    std::unordered_map<const RenderMaterial*, MaterialShaderProgram*> m_materialShaderPrograms;
    std::unordered_map<const RenderMaterial*, std::unique_ptr<MaterialShaderProgram>> m_materialShaderOverrides;
    /// The compiled graph's pipelines for a material, or null to draw it with the standard surface shader.
    const SurfacePipelines* materialShaderPipelines(const RenderMaterial* material);
    void destroyMaterialShaderPipelines();
    std::unordered_map<std::string, MaterialCacheEntry> m_materialAssetCache;
    std::unordered_map<std::string, std::filesystem::file_time_type> m_materialAssetCacheFailed;
    // What each material path resolved to and when its file was last checked, so draws don't touch the disk.
    struct MaterialPathCheck {
        const RenderMaterial* material = nullptr;
        std::chrono::steady_clock::time_point checkedAt{};
    };
    std::unordered_map<std::string, MaterialPathCheck> m_materialPathChecks;
    static constexpr std::chrono::milliseconds kMaterialRecheckInterval{500};
    // Each model's default slot materials (MeshSettings, <model>.hpmesh), rechecked like material paths.
    struct MeshDefaultsCheck {
        std::vector<std::string> materials;
        std::chrono::steady_clock::time_point checkedAt{};
    };
    std::unordered_map<std::string, MeshDefaultsCheck> m_meshDefaultMaterials;
    const std::vector<std::string>& meshDefaultMaterials(const std::string& meshAssetPath);

    // Material system helpers
    const RenderMaterial* resolveMaterialFromPath(const std::string& materialPath);
    const RenderMaterial* loadMaterialFromPath(const std::string& materialPath);
    uint32_t ensureMaterialTextureSlot(const std::string& rawPath,
                                       Hephaestus::TextureUsage usage = Hephaestus::TextureUsage::Colour);
    void updateEnvironmentReflectionDescriptor(uint32_t imageIndex);
    const RenderMaterial* resolveMaterialForSlot(const FrameMesh& frameMesh, int slot);
    std::unordered_set<RenderId> m_warmedHiddenMeshes;
    std::pair<uint64_t, uint64_t> m_warmedHiddenScene{0, 0};
    // Loads every texture a frame's materials use before the frame is recorded, and writes the new ones into this
    // frame's descriptor set, so a texture is never sampled before its descriptor is written (a first use, such as a
    // face swapping skins, drew the default white for a frame or two).
    void warmFrameTextures(const FrameScene* frame, const FrameRenderConfig& config, uint32_t imageIndex);
    void warmMaterialTextures(const RenderMaterial* material);
    std::unordered_set<const RenderMaterial*> m_warmedMaterials; // cleared now and then: pointers can be reused
    std::string textureKey(const std::string& rawPath, Hephaestus::TextureUsage usage) const;
    std::filesystem::path resolveTexturePath(const std::string& rawPath) const;
    uint32_t m_warmFrames = 0;
    void prepareEnvironment(const FrameScene* frame, const FrameRenderConfig& config, uint32_t imageIndex);
    void updateTextureSlotInDescriptors(uint32_t slotIndex, uint32_t imageIndex);
    void flushPendingTextureDescriptorUpdates(uint32_t imageIndex);

    // Per-frame stats (written during RenderFrame, read via GetLastFrameStats)
    FrameStats m_lastFrameStats;
    struct { int point = 0, spot = 0, area = 0, emissive = 0, dropped = 0; } m_frameLights;  // updateLightingUBO's counts for the stats
    // Adaptive Lighting: every point and spot light of the frame, and a world-space grid over their reach whose
    // cells list the lights touching them (built on the CPU each frame; triangle.frag reads it).
    static constexpr uint32_t kMaxGridLights = 1024;
    static constexpr uint32_t kMaxGridCells = 32 * 32 * 32;
    static constexpr uint32_t kMaxGridRefs = 1u << 18;
    std::vector<VulkanBuffer> m_lightGridLights;
    std::vector<VulkanBuffer> m_lightGridCells;
    // Bins `lights` (LightGridLight records) into the slot's grid buffers; outMin.w = 0 when there is no grid.
    void buildLightGrid(uint32_t slot, const std::vector<LightGridLight>& lights, Vec4& outMin, Vec4& outCells);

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
    // Shadow caching: a tile is drawn again only when its light moved or something casting into it changed.
    VkRenderPass m_localShadowLoadPass = VK_NULL_HANDLE; // as the shadow pass, but keeping the atlas's other tiles
    struct CachedShadowTile {
        bool valid = false;
        Mat4 viewProj{};
        uint64_t casters = 0;
    };
    std::array<CachedShadowTile, 32> m_cachedShadowTiles{};
    uint32_t m_shadowTilesDrawn = 0;   // this frame (statistics)
    uint32_t m_shadowTilesCached = 0;
    uint64_t localShadowSignature(const FrameScene& frame, const FrameRenderConfig& config, const Vec3& center, float radius,
                                  bool& animated);
    struct LocalShadowJob {
        Mat4 viewProj;
        Vec3 lightPos;
        float range = 0.0f;
        uint32_t tile = 0;
    };
    std::vector<LocalShadowJob> m_localShadowJobs;  // filled by updateLightingUBO, drawn by recordLocalShadowPass
    bool m_traceShadows = false;    // some light asked for ray-traced shadows this frame (set by updateLightingUBO)
    RenderQuality m_renderQuality = RenderQuality::High;
    bool m_sunRayTraced = false;    // the sun's shadow is ray traced, so the cascade pass is skipped
    bool createLocalShadowResources();
    void transitionShadowMapForSampling(VkImage image);
    void recordLocalShadowPass(VkCommandBuffer cmd, uint32_t imageIndex, const FrameScene* frame, const FrameRenderConfig& config);
    // The ray-query build of triangle.frag reads the scene acceleration structure in ProbeGI's set.
    const char* surfaceFragmentShader() const {
        return m_probeGI.HardwareRayTracingAvailable() ? "triangle_rt.frag.spv" : "triangle.frag.spv";
    }
    void drawShadowCasters(VkCommandBuffer cmd, uint32_t imageIndex, const FrameScene& frame, const FrameRenderConfig& config,
                           const Mat4& viewProj, const Vec3* cullCenter, float cullRadius);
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
        uint32_t indexOffset = 0, indexCount = 0, materialSlot = 0;
    };
    std::unordered_map<std::string, RenderTargetGpu> m_renderTargets;
    std::vector<RenderTargetDraw> m_renderTargetDraws; // gathered by recordMainPass, drawn by recordRenderTargets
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
    // A material texture slot sampling the render target `imageId`, or kNoMaterialTextureSlot without one.
    uint32_t renderTargetMaterialSlot(const std::string& imageId);
    // RenderTargetRequests readbacks of drawn targets, copied and waited for at once (they are rare).
    void readBackRenderTargets();
    // ScreenshotRequests: one at a time through the frame capture, written when its pixels are back.
    void serviceScreenshots();
    bool m_screenshotCapturing = false;
    std::string m_screenshotPath;
    uint32_t m_screenshotMaxWidth = 0;
    void recordRenderTargets(VkCommandBuffer cmd, uint32_t imageIndex);

    std::chrono::steady_clock::time_point m_startTime = std::chrono::steady_clock::now();  // material graph Time
    ProbeGI m_probeGI;  // set 2 of the main and skinned surface pipelines
    TemporalResolve m_temporal;  // between the scene pass and tone mapping
    FsrUpscaler m_fsr;           // AMD FSR 1 and 3.1, before the resolve (Upscaler setting)
    bool m_fsrReady = false;
    Upscaler m_frameUpscaler = Upscaler::Engine;  // what makes this frame's picture
    std::chrono::steady_clock::time_point m_lastUpscaleTime{};
    MotionVectorPass m_motionVectors; // moving and skinned meshes' motion, for the temporal resolve
    PostEffects m_post;               // depth of field and motion blur, after the resolve
    bool m_postReady = false;
    bool m_postThisFrame = false;
    bool m_motionVectorsReady = false;
    std::vector<MotionDraw> m_motionDraws;            // gathered by recordMainPass
    // Automatic decimation (MeshLod): each drawn entity mesh's level, kept for hysteresis; the largest error in
    // drawn pixels a level may show (0 draws the original everywhere).
    std::unordered_map<uint32_t, uint32_t> m_lodLevels;
    float m_lodPixelError = 0.5f; // Mesh Detail "Fine"
    const MeshLodLevel* drawnLod(uint32_t key, const MeshGPU& mesh, const Mat4& model, bool remember);
    DerivedDataCache m_derivedData;
    std::unordered_set<uint32_t> m_shadowedLights; // lights given shadow tiles last frame (they keep them unless clearly outranked)
    std::filesystem::path m_derivedRoot;
    bool m_derivedDataWritable = false;
    // A static mesh made ready on the CPU: its geometry (with its own second UV set when surface detail needed
    // one), the indices of the original and its levels, and what surface detail decided. Thread safe.
    struct PreparedStaticMesh {
        MeshData data;
        std::vector<uint32_t> indices;
        std::vector<MeshLodLevel> lods;
        bool lodsFromCache = false;
        bool hasDetail = false;
        SurfaceDetailFiles detail;
        SurfaceDetailChoice choice;
    };
    static PreparedStaticMesh PrepareStaticMesh(const std::string& name, const MeshData& input, const std::filesystem::path& model,
                                                bool file, DerivedDataCache* cache, bool writable,
                                                const std::atomic<bool>* cancelled = nullptr);
    MeshGPU uploadStaticMesh(const std::string& name, PreparedStaticMesh& prepared, const std::filesystem::path& sourcePath,
                             bool imported);
    std::filesystem::path modelPath(const std::filesystem::path& sourcePath, bool& file) const;
    // Background preparation: the editor's mesh optimisation (SetBackgroundMeshPreparation) and asynchronous
    // resources (SetAsyncResources) share one pool of workers; results are applied on the render thread.
    std::unique_ptr<BackgroundJobs> m_jobs; // stopped in Shutdown, before the device goes
    BackgroundJobs& jobs();
    struct PreparedMeshResult {
        size_t handle = 0;
        uint64_t token = 0;
        bool fresh = false; // a requested mesh's first geometry (else a replacement for what it shows)
        PreparedStaticMesh prepared;
    };
    bool m_backgroundMeshes = false;
    std::deque<PreparedMeshResult> m_meshUploads; // prepared, waiting for their upload
    std::unordered_map<size_t, std::pair<uint64_t, BackgroundJobs::Token>> m_meshJobTokens; // main thread
    uint64_t m_nextMeshJobToken = 1;
    std::vector<size_t> m_loadedMeshes;
    void queueMeshPreparation(size_t handle, const std::string& name, const MeshData& input, const std::filesystem::path& sourcePath);
    void pollMeshPreparations(); // applies finished background work: uploads within the frame's budget
    void stopMeshPreparations();
    bool m_asyncResources = false;
    double m_uploadBudgetMs = 4.0;
    double m_uploadSpentMs = 0.0; // this frame's uploads
    bool uploadBudgetLeft() const { return m_uploadSpentMs < m_uploadBudgetMs; }
    struct DecodedTexture {
        std::string file;
        Hephaestus::TextureUsage usage = Hephaestus::TextureUsage::Colour;
        DecodedImage image;
        Hephaestus::PreparedTexture prepared; // levels > 0 when there was one
    };
    /// A material texture's data (thread safe): what the package prepared beside it, else (in the editor) what
    /// derived data has, else the file decoded.
    static bool loadMaterialTexture(DecodedTexture& texture, uint32_t maxDimension, DerivedDataCache* cache);
    bool uploadMaterialTexture(VulkanTexture& texture, const DecodedTexture& decoded);
    TexturePreparer m_texturePreparer = nullptr;
    std::unordered_map<std::string, BackgroundJobs::Token> m_texturePreparations; // texture key -> preparing
    void requestTexturePreparation(const std::string& key, const std::string& file, Hephaestus::TextureUsage usage);
    std::unordered_map<std::string, BackgroundJobs::Token> m_textureDecodes; // texture key -> decoding
    std::unordered_map<std::string, DecodedTexture> m_decodedTextures;      // texture key -> waiting for upload
    std::unordered_set<std::string> m_failedTextures;
    void requestTextureDecode(const std::string& key, const std::string& file, Hephaestus::TextureUsage usage);
    uint32_t commitTexture(const std::string& key, const std::filesystem::path& file, Hephaestus::TextureUsage usage,
                           DecodedTexture* decoded, uint32_t reuse);
    struct PreparedSky {
        std::string path; // resolved file
        EnvironmentResources resources;
        bool ok = false;
        bool fromCache = false;
        double milliseconds = 0.0;
    };
    // Environment derived data: the project's cache in the editor; a writable one under the player's saved data in
    // games (SetEnvironmentCacheRoot), as the package's own is read only.
    DerivedDataCache m_environmentCache;
    bool m_environmentCacheSet = false;
    /// The tier's sizes, BC6H when the GPU samples it and they exist (the package carries them, or the editor's
    /// derived data has them; else the editor compresses them in the background and the sky reloads once they are).
    EnvironmentResourceSettings environmentSettings(const std::string& resolvedHdri);
    EnvironmentCompressor m_environmentCompressor = nullptr;
    std::unordered_map<std::string, BackgroundJobs::Token> m_environmentCompressions; // cache key -> compressing
    std::string skyIdentity(const std::string& hdriPath) const; // the HDRI and the settings it is derived for
    std::string m_skyRequested;                 // the environment's hdriPath being decoded or decoded
    BackgroundJobs::Token m_skyDecode;
    std::shared_ptr<PreparedSky> m_preparedSky; // decoded, waiting for its upload
    std::string resolveHdriPath(const std::string& hdriPath) const;
    void requestSky(const std::string& hdriPath);
    // Uploads recorded into one command buffer and submitted before the frame (no waiting on the GPU per upload).
    TextureUploadBatch m_uploadBatch;
    struct SubmittedUploads {
        VkFence fence = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        std::vector<VulkanBuffer> staging;
    };
    std::vector<SubmittedUploads> m_submittedUploads;
    void beginUploadBatch();
    void submitUploadBatch();
    void retireUploadBatches(bool wait);
    std::unordered_map<uint32_t, Mat4> m_lastModels;  // each drawn entity's model matrix last frame
    std::unordered_map<uint32_t, Mat4> m_thisModels;
    VkExtent2D m_internalExtent{};  // what the scene is drawn at this frame (at most the swapchain's extent)
    Vec2 m_jitter{0.0f, 0.0f};      // this frame's sub-pixel offset, internal pixels
    uint32_t m_jitterIndex = 0;
    Mat4 m_jitteredViewProj = Mat4::Identity();
    Mat4 m_lastViewProj = Mat4::Identity(); // unjittered, last frame
    bool m_resetHistoryNextFrame = false;
    RenderId m_lastViewCamera = kNoRenderId;
    Vec3 m_lastViewPosition{0.0f, 0.0f, 0.0f};
    UpscaleSettings m_upscale;
    float m_dynamicScale = 1.0f;
    uint32_t m_dynamicCooldown = 0;

public:
    /// What the last frame was drawn at, for settings screens and benchmarks.
    VkExtent2D InternalExtent() const { return m_internalExtent; }
    /// Upscaling for Play and games (independent of the quality tier). Dynamic resolution holds the target frame rate
    /// from the GPU's own frame time.
    void SetUpscaling(const UpscaleSettings& settings);
    const UpscaleSettings& GetUpscaling() const { return m_upscale; }
    /// Whether an upscaler can run here (FSR 3.1 needs AMD's runtime DLL); an unavailable one falls back to Engine.
    bool UpscalerAvailable(Upscaler upscaler) const;
    /// The upscaler setting as it runs, with the fallback named ("Engine (FSR 3.1 unavailable)").
    std::string UpscalerInUse() const;
    /// The fraction of each side the scene is drawn at now (Dynamic's current choice).
    float CurrentRenderScale() const;
    /// Discards temporal history on the next frame (a camera cut the renderer cannot see).
    void ResetTemporalHistory() { m_resetHistoryNextFrame = true; }

private:
    GpuFrameTimer m_gpuTimer;
    static constexpr uint32_t kMaxTimedImages = 8;  // swapchain images beyond this are not timed
    Mat4 m_viewProj = Mat4::Identity();  // this frame's camera, set by updateCameraUBO
    Vec4 m_cameraDepth{0.1f, 1000.0f, 1.0f, 0.0f};  // near, far, 1 = perspective; set by updateCameraUBO
    std::pair<uint64_t, uint64_t> m_temporalScene{0, 0};  // scene identity and generation the history belongs to
    uint32_t m_frameIndex = 0;  // varies stochastic sampling patterns so the temporal pass averages them
    void recordProbeGISunPass(VkCommandBuffer cmd, const FrameScene* frame);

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
        VkDescriptorSet descriptorSets[3] = {};  // one per temporal history image, then the post effects' output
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
    Mat4 m_frameViewMatrix = Mat4::Identity();        // camera of the frame being recorded
    Mat4 m_frameProjectionMatrix = Mat4::Identity();
    Vec3 m_frameCameraPos = Vec3(0, 0, 0);
    Mat4 m_frameViewFrame = Mat4::Identity();         // forward/up/right world frame of the frame's view

    bool m_editorOverlays = false;

    // Camera views: each has frame targets like the swapchain's, its own bloom and tone map, and a readback buffer
    // per frame in flight. Its buffers and descriptor sets are frame slots imageIndex + imageCount * (view + 1).
    struct CameraViewTarget {
        std::unique_ptr<VulkanSwapchain> frame;
        Bloom bloom;
        ToneMap toneMap;
        TemporalResolve temporal;  // the view's own history, sized to its frame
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
    bool m_recordingCameraView = false;
    uint32_t frameSlotCount() const;
    bool ensureCameraViewTarget(CameraViewTarget& view, uint32_t width, uint32_t height);
    void destroyCameraViewTarget(CameraViewTarget& view);
    void destroyCameraViews();
    void prepareCameraViews(); // collects finished readbacks and (re)creates the requested targets
    void recordCameraViews(VkCommandBuffer cmd, uint32_t imageIndex, const FrameScene* frame, const FrameRenderConfig& config);
    void recordCameraViewOverlays(VkCommandBuffer cmd, uint32_t imageIndex);
    // Points the swapchain-shaped state (target, bloom, tone map) at a view while it is created, drawn or destroyed.
    void swapCameraViewState(CameraViewTarget& view);
    VulkanSwapchain* m_outerSwapchain = nullptr; // the real swapchain while a view's state is swapped in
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

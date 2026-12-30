/**
 * @file Renderer.h
 * @brief The renderer-independent interface hosts render through (editor viewport, packaged game, previews).
 *
 * A host owns the shared graphics services (VulkanDevice: device, queues, allocator, pipeline cache; VulkanSwapchain:
 * the presentation target) and creates one Renderer per target through CreateRenderer. The renderer consumes the
 * Shared Render Scene (RenderScene) and the Universal Material Architecture (MaterialStore identities); it owns
 * everything it creates and releases it in Shutdown, before the host destroys the target and the device.
 * Standard Fidelity and Standard Performance are implemented; hosts pick one with ResolveGraphics (GraphicsSettings.h).
 * See docs/universal-rendering/RENDERER_INTERFACE_ARCHITECTURE.md and MULTI_RENDERER_ARCHITECTURE.md.
 */

#pragma once

#include "GraphicsSettings.h"
#include "RenderScene.h"
#include "RenderVisibility.h"
#include "../Assets/TextureFormat.h"
#include "../Core/EditorDebugDraw.h"
#include "../Gfx/EnvironmentResources.h"
#include "../Gfx/RenderProfiling.h"
#include "../Material/MaterialCompatibility.h"
#include "../Gfx/OverlayRenderer.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class VulkanDevice;
class VulkanSwapchain;
class VulkanGizmo;

namespace Hephaestus {

class GpuMeshLibrary;
struct CompiledMaterialShader;
struct ProbeBakeGeometry;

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
    Levels = 3,    ///< which simplified version each mesh draws, and which ones have surface detail
    LightCost = 4  ///< how many point, spot and area lights each pixel evaluates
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

/**
 * @brief Configuration for frame rendering.
 */
struct FrameRenderConfig {
    bool renderSkybox = true;
    bool renderShadows = true;
    bool renderGizmo = true;
    bool renderBillboards = true;
    bool renderOutlines = true;
    bool renderGIProbes = false;    // Debug: the finest camera-following GI grid's probes (editor viewport only)
    bool renderGrid = true;         // World grid overlay (editor viewport only)
    bool isEditorMode = false;      // Editor sets true; game / standalone defaults off
    bool isPlaying = false;
    bool isPaused = false;
    ViewShadingMode shadingMode = ViewShadingMode::Lit;
    
    // Clear color (used if no skybox)
    float clearColorR = 0.1f;
    float clearColorG = 0.2f;
    float clearColorB = 0.3f;
    
    // Selection for outline rendering (host ids: entities in the editor)
    uint32_t selectedEntity = kNoRenderId;     // primary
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
 * @brief A full-screen rifle scope drawn after the scene: the scene through a round lens (barrel distortion, colour
 * fringing and darker edges), a dark tube around it, black outside and an optional mil-dot reticle. A radius of 0
 * turns it off. Set by gameplay (Lua Graphics.setScopeLens); a renderer without the effect ignores it.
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

/// One-shot readback of a completed frame, after scene, editor and HUI drawing.
struct RendererFrameCapture {
    uint32_t width = 0, height = 0;
    uint64_t frame = 0;
    std::vector<uint8_t> rgba;
};

/// How the picture is made from what the scene is drawn at right now (dynamic resolution moves it).
struct UpscalingStatus {
    float scale = 1.0f; ///< of each side of the target
    uint32_t width = 0, height = 0;
    std::string upscaler = "Engine"; ///< UpscalerName of the one in use, after falling back
    bool fsr3Available = false;      ///< its runtime is installed and has not failed
};

/// A material texture as the GPU holds it.
struct MaterialTextureInfo {
    std::string file;
    TextureUsage usage = TextureUsage::Colour;
    bool prepared = false; ///< block compressed or given prebuilt levels, else decoded from the file
    TextureFormat format{};
    uint32_t sourceWidth = 0, sourceHeight = 0;
    uint32_t width = 0, height = 0, levels = 0;
    size_t gpuBytes = 0;   ///< its allocation
};

/// What a renderer needs from its host. Both pointers are borrowed and must outlive the renderer's Shutdown.
struct RendererCreateInfo {
    VulkanDevice* device = nullptr;      ///< initialized shared device (queues, allocator, pipeline cache)
    VulkanSwapchain* target = nullptr;   ///< initialized presentation target; recreated by the host, then OnResize
    bool editorOverlays = false;         ///< editor hosts: picking, outlines, gizmos, grid, billboards, CPU mesh copies
    bool assetChangeChecks = true;       ///< recheck material files on disk while rendering (off in packaged games)
    RendererQualitySettings quality{};   ///< GraphicsSelection::settings
};

/// Shared optimizations a host can turn off for comparisons (automation renderer.set_*). Defaults come from the
/// renderer's startup environment (HEPHAESTUS_VISIBILITY, HEPHAESTUS_SHADOW_CULLING, HEPHAESTUS_INSTANCING,
/// HEPHAESTUS_MATERIAL_CACHE).
struct RendererOptimizations {
    VisibilityMode visibility = VisibilityMode::Spatial;    ///< main-view culling
    VisibilityMode shadowCulling = VisibilityMode::Spatial; ///< per shadow view caster culling
    bool instancing = true;                                 ///< automatic instancing of compatible draws
    bool materialCache = true;                              ///< persistent resolved materials
};

/**
 * @brief Editor composition a renderer may provide: picking, the transform gizmo, wireframe shading, the Material
 * Editor's compiled-graph preview and probe-bake geometry. Renderer::EditorFeatures returns null when a renderer has
 * none; editor hosts then go without them.
 */
class RendererEditorFeatures {
public:
    virtual ~RendererEditorFeatures() = default;

    /// Queues a GPU pick at target pixel coordinates; the result arrives through TakeViewportPickResult once the
    /// readback completes (typically one frame later). Returns the last resolved id.
    virtual uint32_t PickEntityAt(uint32_t screenX, uint32_t screenY) = 0;
    /// The id of a completed pick, once. UINT32_MAX means background.
    virtual bool TakeViewportPickResult(uint32_t& outEntityId) = 0;
    virtual bool IsPickingAvailable() const = 0;

    /// The transform gizmo (hit testing and drag math run on the CPU; the renderer draws it).
    virtual VulkanGizmo* GetGizmo() = 0;
    virtual bool IsGizmoAvailable() const = 0;
    virtual void UpdateGizmoState(uint32_t selectedEntity, const Mat4& transform, const Mat4& viewMatrix,
                                  const Mat4& projMatrix, const Vec3& cameraPos, int mode, int space) = 0;
    virtual bool CheckGizmoHover(float screenX, float screenY, const Mat4& viewMatrix, const Mat4& projMatrix,
                                 int& outAxis) = 0;

    /// ViewShadingMode::Wireframe can be drawn on this device.
    virtual bool SupportsWireframe() const = 0;

    /// Draws a record's own material with a compiled graph (Material Editor preview); null removes it.
    virtual void SetMaterialShaderOverride(RenderId entityId, const CompiledMaterialShader* shader) = 0;

    /// Static, visible triangles in world space for probe baking.
    virtual ProbeBakeGeometry CollectProbeBakeGeometry(const RenderScene& scene) = 0;
    virtual bool ProbeHardwareRayTracingAvailable() const = 0;

    /// Another camera drawn each frame into its own image, lit and post-processed like the main view but without editor
    /// overlays and with hidden-in-game meshes left out. Shadow cascades cover what the main camera sees.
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
    virtual void SetCameraViews(std::vector<CameraViewRequest> views) = 0;
    struct CameraViewPixels {
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> rgba;    ///< 8-bit sRGB, opaque
    };
    /// The newest finished readback of the view with this id since the last call; false when there is none.
    virtual bool TakeCameraViewPixels(uint64_t id, CameraViewPixels& out) = 0;
};

/**
 * @brief The interface every rendering host uses. One instance renders one target.
 *
 * Lifecycle: CreateRenderer → Init → (SetProjectRoot, PrepareScene for each activated scene, then per frame:
 * synchronize the RenderScene with SceneSyncOptions, submit the overlay's commands, RenderFrame; OnResize after the host recreates
 * the target) → Shutdown → destroy. Shutdown waits for frames in flight and releases every renderer-owned resource
 * (meshes, materials, pipelines, render targets); the host then destroys the target and the device.
 */
class Renderer {
public:
    virtual ~Renderer() = default;

    /// Identity and capability contract (the A4.6 profile material compatibility is evaluated against).
    virtual const RendererProfile& Profile() const = 0;

    // --- Lifecycle ---
    virtual bool Init(const RendererCreateInfo& info) = 0;
    virtual void Shutdown() = 0;
    virtual bool IsInitialized() const = 0;
    virtual bool HasDeviceLost() const = 0;

    // --- Scenes and resources ---
    /// Root for resolving project-relative paths (materials, HDRIs, fonts, UI images).
    virtual void SetProjectRoot(const std::string& root) = 0;
    virtual const std::string& GetProjectRoot() const = 0;
    /// Scene activation: prepares what the synchronized scene's records need (materials, programs, pipelines) so its
    /// first frames build nothing. RenderFrame prepares anything that appears later. Returns milliseconds spent.
    /// Scene-dependent resources need no unload call: they are released when no record uses them any more.
    virtual double PrepareScene(const RenderScene& scene, bool playing = true) = 0;
    /// GPU meshes records refer to by handle (shared upload, lookup and retirement; see GpuMeshLibrary).
    virtual GpuMeshLibrary& Meshes() = 0;
    virtual const GpuMeshLibrary& Meshes() const = 0;
    /// Material identities this renderer resolves; records' own materials get identities in the same store.
    virtual const std::shared_ptr<MaterialStore>& Materials() const = 0;
    /// What synchronizing a RenderScene needs from this renderer (mesh bounds and the material store).
    RenderSceneSyncOptions SceneSyncOptions(bool editorData) const;
    /// Caps material textures to this many pixels on their longer side (0 = full size).
    virtual void SetMaxMaterialTextureSize(uint32_t pixels) = 0;
    virtual uint32_t GetMaxMaterialTextureSize() const = 0;
    /// Live quality changes, applied before the next frame (allocations wait for the GPU). What this renderer could not
    /// apply without restarting shows as a difference in GetQuality (QualityChangesNeedingRestart).
    virtual void SetQuality(const RendererQualitySettings& quality) = 0;
    virtual const RendererQualitySettings& GetQuality() const = 0;
    virtual UpscalingStatus GetUpscalingStatus() const = 0;

    // --- Asynchronous resources ---
    /// Where prepared meshes, textures and skies are kept (derived data under a project, or beside a package's content).
    virtual void SetDerivedDataRoot(const std::filesystem::path& root, bool writable) = 0;
    /// Skies derived at this machine's sizes are kept here instead (games: a package is read only).
    virtual void SetEnvironmentCacheRoot(const std::filesystem::path& root) = 0;
    /// Compress textures and skies in the background and use the result once ready (editor hosts; null: never).
    virtual void SetPreparers(TexturePreparer texture, EnvironmentCompressor environment) = 0;
    /// Textures and skies load on worker threads and show as they arrive, instead of the frame that needs them waiting.
    virtual void SetAsyncResources(bool enabled) = 0;
    /// Time per frame spent uploading what has arrived (at least one resource is).
    virtual void SetUploadBudgetMs(double ms) = 0;
    /// Asks for what a scene needs without releasing anything the current one uses, from its record number `from` on and
    /// for about `budgetMs`. Returns where to go on, or SIZE_MAX when all of it was asked for.
    virtual size_t RequestSceneResources(const RenderScene& scene, size_t from = 0, double budgetMs = 1.0e30) = 0;
    /// Meshes, textures and skies still being loaded or waiting for their upload.
    virtual size_t PendingResources() const = 0;
    /// Uploads what has arrived without drawing a frame (a host that keeps the last picture while a scene loads).
    virtual void PumpResources(const RenderScene* scene, const FrameRenderConfig& config) = 0;
    virtual std::vector<MaterialTextureInfo> MaterialTextures() const = 0;
    virtual size_t EnvironmentGpuBytes() const = 0;

    // --- Frames ---
    /// What draws over the finished frame, such as the game UI (HephaestusUI::AttachHUIOverlay). Set before or after
    /// Init; the renderer owns it and shuts it down. Returns it, or null when it could not start.
    virtual IOverlayRenderer* SetOverlayRenderer(std::unique_ptr<IOverlayRenderer> overlay) = 0;
    virtual IOverlayRenderer* GetOverlayRenderer() const = 0;
    /// Renders and presents one frame of a scene synchronized for this frame (null for an empty frame) from one view.
    /// False when the frame was not presented (target out of date, or device lost: see HasDeviceLost).
    virtual bool RenderFrame(const RenderScene* scene, const RenderCamera& camera, const FrameRenderConfig& config,
                             float deltaTime) = 0;
    /// Seconds between the last two frames' pacing points, or 0 when unknown (hosts step gameplay by it).
    virtual double PacedFrameSeconds() const = 0;
    virtual void SetScopeLens(const ScopeLens&) {}

    // --- Render target ---
    /// The host recreated the target (resize, surface change); called after the recreation, device idle.
    virtual void OnResize(uint32_t width, uint32_t height) = 0;
    /// Readback of the next completed frame; PollFrameCapture never waits for the GPU.
    virtual bool RequestFrameCapture(std::string& outError) = 0;
    virtual bool PollFrameCapture(RendererFrameCapture& out, std::string& outError) = 0;
    virtual void CancelFrameCapture() = 0;
    /// Requested screenshots (ScreenshotRequests) are not written yet.
    virtual bool HasPendingScreenshots() const = 0;

    // --- Diagnostics ---
    virtual const FrameStats& GetLastFrameStats() const = 0;
    virtual uint64_t RenderedFrameCount() const = 0;
    /// The newest frame whose GPU timings have arrived, or null.
    virtual const FrameSample* LatestGpuSample() const = 0;
    /// renderer.get_stats and renderer.profile (automation): current state, and a summary of recorded frames.
    virtual nlohmann::json DescribeState(bool detailed) const = 0;
    virtual nlohmann::json SummarizeProfile(uint64_t firstFrame, uint64_t frameCount) const = 0;
    virtual RendererOptimizations GetOptimizations() const = 0;
    virtual void SetOptimizations(const RendererOptimizations& optimizations) = 0;

    /// Editor composition, once Init was told to provide it (editorOverlays); null before, and when this renderer has none.
    virtual RendererEditorFeatures* EditorFeatures() { return nullptr; }
};

/// How a renderer is known before one exists: its profile (identity, capabilities, requirements, cooking target) and its
/// factory. Built in, not a plugin interface: no binary compatibility is promised.
struct RendererRegistration {
    const RendererProfile& (*profile)();
    std::unique_ptr<Renderer> (*create)();
    /// Adjusts the presentation target before the host creates it (scene colour format); null: the defaults.
    void (*prepareTarget)(const VulkanDevice& device, VulkanSwapchain& target);
};

/// Renderers this build provides, the default (Standard Fidelity) first, then Standard Performance.
const std::vector<RendererRegistration>& RegisteredRenderers();
/// By id or alias, the default renderer when id is empty; null for an id no registration has.
std::unique_ptr<Renderer> CreateRenderer(std::string_view id = {});
/// Call before VulkanSwapchain::Init for the renderer that will draw into the target.
void PrepareRendererTarget(std::string_view id, const VulkanDevice& device, VulkanSwapchain& target);
/// Draws with the session's profile and the player's choices from now on, and saves the choices where the session keeps
/// them. Returns what only takes effect after a restart (setting keys, "renderer"); `messages` are for the log.
std::vector<std::string> ApplyGraphicsChoice(const GraphicsSession& session, Renderer& renderer,
                                             std::vector<std::string>& messages);
/// The device as renderer selection sees it.
DeviceProfile DescribeDevice(const VulkanDevice& device);

} // namespace Hephaestus

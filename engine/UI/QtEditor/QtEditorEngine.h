#pragma once

/**
 * @file QtEditorEngine.h
 * @brief Engine integration for Qt-based editor.
 *
 * This class manages the engine lifecycle within the Qt editor:
 * - Initializes Vulkan without GLFW
 * - Attaches renderer to Qt viewport's native surface
 * - Runs QTimer-driven tick loop
 * - Forwards input from Qt viewport to engine
 * - Handles clean shutdown
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include <QObject>
#include <QTimer>
#include <QElapsedTimer>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>
#include <functional>
#include <vulkan/vulkan.h>

#include <entt/entt.hpp>

#include "../../Core/Math.h"

#include "QtViewportWindow.h"
#include "../../Gfx/NativeSurface.h"
#include "../../Render/Renderer.h"
#include "../HephaestusUI/UIRenderer.h"
#include "../../Core/EditorContext.h"
#include "../../Core/EditorCameraController.h"
#include "../../Scene/SceneAuthoring.h"
#include "../../Scene/SceneSync.h"
#include "../../Automation/AutomationBackend.h"
#include "../../Core/PlayModeManager.h"
#include "../../Construction/ConstructionSystem.h"
#include "../../Construction/ConstructionTool.h"
#include "../../Input/InputSystem.h"

// Forward declarations (avoid including heavy engine headers)
class VulkanDevice;
struct VulkanSwapchain;
class VulkanPipeline;
class Scene;
class LuaScriptEngine;
class PluginScriptHost;
class ScriptEngine;
class AudioEngine;
struct GLFWwindow;
struct RenderMesh;
using MeshRendererComponent = RenderMesh;

namespace Physics {
class JoltPhysicsEngine;
class JoltPhysicsSystem;
class CharacterControllerSystem;
}

namespace Hephaestus {
namespace QtEditor {

/**
 * @brief State of the editor engine.
 */
enum class EngineState {
    Uninitialized,
    InitializingVulkan,
    WaitingForViewport,
    CreatingSwapchain,
    Running,
    ShuttingDown,
    Shutdown
};

/**
 * @brief Engine integration for Qt editor.
 *
 * This is the bridge between the Qt UI and the engine renderer.
 * It manages the Vulkan lifecycle and frame ticking independently
 * of GLFW, using only native Qt window handles.
 */
class QtEditorEngine : public QObject
{
    Q_OBJECT

public:
    explicit QtEditorEngine(QObject* parent = nullptr);
    ~QtEditorEngine() override;

    /**
     * @brief Initialize Vulkan instance and device (no surface yet).
     * @return true on success.
     */
    bool InitializeVulkan();

    /**
     * @brief Attach to a Qt viewport window for rendering.
     * 
     * This creates the Vulkan surface and swapchain from the native handle.
     * Should be called when the viewport emits viewportReady().
     * 
     * @param viewport The Qt viewport window to render into.
     * @return true on success.
     */
    bool AttachToViewport(QtViewportWindow* viewport);

    /**
     * @brief Move rendering and game input to another window, such as a separate Play window; nullptr returns
     * to the editor viewport. Applied at the start of the next frame (never mid-frame), then
     * presentationTargetChanged is emitted. The window must stay alive until it is no longer the target.
     */
    void PresentTo(QtViewportWindow* window);
    QtViewportWindow* PresentationTarget() const { return m_viewport; }
    bool IsPresentingToPlayWindow() const { return m_viewport && m_viewport != m_editorViewport; }

    /**
     * @brief Start the render loop timer.
     * 
     * Call this after AttachToViewport() succeeds.
     */
    void StartRenderLoop();

    /**
     * @brief Stop the render loop and shutdown the engine.
     */
    void Shutdown();

    /**
     * @brief Handle viewport resize.
     * @param width New width in pixels.
     * @param height New height in pixels.
     */
    void OnViewportResized(uint32_t width, uint32_t height);

    /**
     * @brief Handle input from the viewport.
     * @param event The input event from QtViewportWindow.
     */
    void OnViewportInput(const InputEvent& event);

    /**
     * @brief Get the current engine state.
     */
    EngineState GetState() const { return m_state; }

    /**
     * @brief Check if the engine is ready to render.
     */
    bool IsReadyToRender() const { return m_state == EngineState::Running; }

    /**
     * @brief Get the editor context (shared state for scene, selection, etc.)
     */
    Hephaestus::EditorContext* GetEditorContext() { return &m_editorContext; }
    const Hephaestus::EditorContext* GetEditorContext() const { return &m_editorContext; }

    /**
     * @brief Set the project root directory for mesh path resolution.
     *
     * Call this when a project is opened so that RebuildSceneMeshes()
     * can resolve relative mesh asset paths without having to
     * re-discover the project root from the scene file path.
     */
    void SetProjectRoot(const std::string& projectRoot);

    /**
     * @brief Rebuild meshes in the renderer for the current scene.
     * 
     * Call this after loading a scene to ensure all meshes are uploaded
     * to the GPU and entity handles are set correctly.
     */
    void RebuildSceneMeshes();
    /// Loads these model files again (after they changed on disk) for every mesh renderer that shows them.
    void ReloadMeshFiles(const std::vector<std::string>& meshAssetPaths);
    AudioEngine* GetAudioEngine() const { return m_audioEngine.get(); }

    /**
     * @brief Focus the camera on the currently selected entity.
     * 
     * If no entity is selected, focuses on the world origin.
     * Computes bounds if mesh is present, otherwise uses entity position.
     */
    void FocusOnSelection();
    void FocusAll();
    void BeginPlacement(entt::entity previewEntity);

    /// Raycast scene mesh bounds from viewport-local coordinates.
    bool RaycastViewport(float x, float y,
                         Hephaestus::SceneAuthoring::SceneRaycastHit& outHit,
                         const std::unordered_set<entt::entity>& ignored = {});
    /// The construction shape face under viewport-local coordinates.
    bool PickConstructionFace(float x, float y, Hephaestus::Construction::ConstructionHit& outHit);

    /**
     * @brief Get the camera controller for external configuration.
     */
    Hephaestus::EditorCameraController* GetCameraController() { return &m_cameraController; }

    void SetGizmoSize(float size);
    void SetPlayPhysicsEnabled(bool enabled) { m_playPhysicsEnabled = enabled; }

    /// The view a camera entity shows in Play (position, angles, FOV and clip planes); false if it has no camera.
    bool MakeCameraEntityView(entt::entity camera, Hephaestus::RenderCamera& out);
    /// Show the selected camera's view in the viewport's lower right while editing.
    void SetSelectedCameraPreviewEnabled(bool enabled) { m_selectedCameraPreview = enabled; }
    /// Pilot: the viewport looks through `camera` (its lens and roll) and flying the view moves the camera, as an
    /// undoable edit that Auto Key keys; when something else moves the camera (scrubbing a sequence) the view
    /// follows it. Null stops and gives the viewport its own lens back. Editing only.
    void SetPilotCamera(entt::entity camera);
    entt::entity PilotCamera() const { return m_pilotCamera; }
    /// Lines over the piloted view: the frame at `aspect` (a sequence's letterbox; 0 is the whole view), its thirds
    /// and the 90% title-safe area.
    void SetFramingGuides(bool on, float aspect)
    {
        m_framingGuides = on;
        m_framingAspect = aspect;
    }
    /// The Camera window's views, drawn each frame after the selected camera's preview until changed.
    void SetCameraPanelViews(std::vector<Hephaestus::RendererEditorFeatures::CameraViewRequest> views) {
        m_cameraPanelViews = std::move(views);
    }

    /**
     * @brief Get the frame renderer (for direct mesh library access if needed).
     */
    Hephaestus::Renderer* GetFrameRenderer() { return m_frameRenderer.get(); }
    /// Rereads the project's graphics settings and applies what can change while running. Returns what the user should
    /// know: a fallback, a damaged file, or what waits for an editor restart (the renderer itself). Empty: all is applied.
    std::vector<std::string> ReloadGraphicsSettings();
    /// Draws with another quality profile until the editor closes ("" returns to the project's default). Nothing is saved.
    std::vector<std::string> PreviewQualityProfile(const std::string& profile);
    /// Draws with these settings (GraphicsSettings.h keys) over every profile until the editor closes, in Play too.
    /// Nothing is saved.
    void PreviewGraphicsOverrides(const nlohmann::json& settings);
    /// The quality profile in effect.
    const std::string& QualityProfile() const { return m_graphics.profile; }
    /// The device as renderer selection sees it; no name before the viewport exists.
    const Hephaestus::DeviceProfile& GetGraphicsDevice() const { return m_graphics.device; }
    /// Editor composition of the renderer (picking, gizmo, wireframe, material preview), or null.
    Hephaestus::RendererEditorFeatures* GetRendererEditorFeatures()
    {
        return m_frameRenderer ? m_frameRenderer->EditorFeatures() : nullptr;
    }
    /// The viewport's presentation target, or null before the renderer starts.
    const VulkanSwapchain* GetSwapchain() const { return m_swapchain.get(); }

    void SetPreRenderCallback(std::function<void(float dt)> callback) {
        m_preRenderCallback = std::move(callback);
    }
    /// Runs as Play starts, before the scene is snapshotted, such as to undo an editor preview.
    void SetBeforePlayCallback(std::function<void()> callback) {
        m_beforePlayCallback = std::move(callback);
    }

    void SetDebugOverlay(std::vector<EditorDebugLine> lines, std::vector<EditorDebugPoint> points) {
        m_debugLines = std::move(lines);
        m_debugPoints = std::move(points);
    }

    // Construction shapes: their evaluation and the viewport tools that draw and edit them.
    Hephaestus::Construction::ConstructionSystem& GetConstruction() { return m_construction; }
    void SetConstructionToolMode(Hephaestus::Construction::ToolMode mode);
    Hephaestus::Construction::ToolMode GetConstructionToolMode() const { return m_constructionTool.Mode(); }
    std::string ConstructionStatusText() const { return m_constructionTool.StatusText(); }
    std::string MeasureSummary() const { return m_constructionTool.MeasureSummary(); }
    // Lines drawn over the level in the editor (not in Play), such as a playtest heatmap; empty clears them.
    void SetHeatmapLines(std::vector<EditorDebugLine> lines) { m_heatmapLines = std::move(lines); }
    /// The Sequencer's motion trail of the selected object: its path over the sequence, with a tick per frame.
    void SetMotionTrail(std::vector<EditorDebugLine> lines, std::vector<EditorDebugPoint> points)
    {
        m_motionTrailLines = std::move(lines);
        m_motionTrailPoints = std::move(points);
    }
    /// Lets the editor take a left-button drag in the viewport when the gizmo does not (the motion trail's key dots):
    /// phase 0 press (true takes the drag), 1 move, 2 release; swapchain pixels, the view-projection and the pointer ray.
    std::function<bool(int phase, float x, float y, float width, float height, const Mat4& viewProj, const Vec3& rayOrigin,
                       const Vec3& rayDirection)>
        viewportDrag;
    /// Evaluate construction shapes now, so automation sees up-to-date geometry and collision.
    void UpdateConstruction();

    // ── Play Mode API ─────────────────────────────────────────────────────

    /**
     * @brief Start play mode – snapshots scene, inits scripts, transitions camera.
     */
    void StartPlayMode();

    /**
     * @brief Start play mode with the player standing where the editor camera is, facing the same way.
     * The scene snapshot is taken first, so Stop puts the player back where it was authored.
     */
    void StartPlayModeFromHere();

    /**
     * @brief Stop play mode – tears down scripts, restores scene + editor camera.
     */
    void StopPlayMode();

    /**
     * @brief Toggle pause while in play mode.
     */
    void TogglePause();

    /**
     * @brief Query current play state.
     */
    Hephaestus::PlayState GetPlayState() const;
    bool IsPlaying() const;
    /// The gameplay Lua engine; null until Play has started once.
    LuaScriptEngine* GetLuaScriptEngine() const { return m_luaScriptEngine.get(); }
    bool IsPaused() const;
    bool IsRealtime() const;
    void SetRealtime(bool realtime);

    /**
     * @brief Forward a key event to the Lua runtime input state.
     * 
     * Used by EditorMainWindow to ensure Lua scripts receive keyboard input
     * even when the viewport window doesn't have direct keyboard focus.
     */
    void ForwardKeyEvent(int qtKey, bool pressed);

    /**
     * @brief Forward a mouse event from the UI overlay to the runtime UI system.
     * 
     * Used by EditorMainWindow to route mouse events captured by the overlay
     * to the HephaestusUI system during play mode.
     */
    void ForwardOverlayMouseEvent(int type, float x, float y, int button);

    /**
     * @brief Get runtime UI draw commands produced during play mode.
     */
    const std::vector<::Hephaestus::HephaestusUI::UIDrawCommand>& GetRuntimeUIDrawCommands() const;

    /**
     * @brief True when play-mode UI wants a free cursor (menus), not FPS capture.
     */
    bool IsRuntimeUICursorMode() const;

    /**
     * @brief Get the PlayModeManager for external queries.
     */
    Hephaestus::PlayModeManager* GetPlayModeManager() { return &m_playModeManager; }

    /**
     * @brief Get the gameplay InputSystem for automation input injection.
     */
    Hephaestus::InputSystem& GetGameplayInput() { return m_gameplayInput; }

    /**
     * @brief Advance exactly @p count simulation frames with a fixed @p fixedDt.
     *
     * Valid only while Play Mode is active (Playing or Paused). Runs the full
     * simulation body (input, physics, scripts, runtime UI) without rendering.
     * From Paused the state machine remains Paused (classic single-step). The
     * frame timer is reset afterward so the next free-running tick applies a
     * normal delta time.
     */
    bool StepFrames(std::uint32_t count, float fixedDt, std::string& outError);

    /**
     * @brief Force the live Lua runtime to reload all scripts.
     *
     * Returns false (with a message) when no script runtime exists yet, for
     * example before Play Mode has ever been started. Reuses LuaScriptEngine's
     * existing mtime reload path.
     */
    bool ReloadScripts(std::string& outError);

    bool CopyRuntimeUI(std::vector<Hephaestus::Automation::AutomationBackend::UIScreenNode>& out,
                       std::string& outError);
    bool ResolveRuntimeUI(const Hephaestus::Automation::AutomationBackend::UISelector& selector,
                          Hephaestus::Automation::AutomationBackend::UINode& out, std::string& outError);
    bool QueueRuntimeUIClick(const Hephaestus::Automation::AutomationBackend::UISelector& selector,
                             Hephaestus::Automation::AutomationBackend::UIBounds& outBounds,
                             float& outX, float& outY, std::uint64_t& outSerial,
                             std::uint64_t& outClickToken, std::string& outId, std::string& outScreen,
                             std::string& outError);
    void CancelRuntimeUIClick(std::uint64_t token);
    [[nodiscard]] std::uint64_t RuntimeUIUpdateSerial() const { return m_runtimeUIUpdateSerial; }

    bool PhysicsRaycast(const Hephaestus::Automation::AutomationBackend::PhysicsVec3& origin,
                        const Hephaestus::Automation::AutomationBackend::PhysicsVec3& direction,
                        float maxDistance, entt::entity ignore,
                        Hephaestus::Automation::AutomationBackend::PhysicsRaycastResult& out,
                        std::string& outError, const std::string* layerName = nullptr);
    bool ListPhysicsBodies(std::vector<Hephaestus::Automation::AutomationBackend::PhysicsBodySnapshot>& out,
                           std::string& outError);
    bool GetPhysicsBody(entt::entity entity,
                        Hephaestus::Automation::AutomationBackend::PhysicsBodySnapshot& out,
                        std::string& outError);
    bool GetCharacterState(entt::entity entity,
                           Hephaestus::Automation::AutomationBackend::PhysicsBodySnapshot& pose,
                           bool& grounded, std::string& outError);

    /**
     * @brief Upload a mesh to the GPU and add it to the mesh library.
     * @return Mesh handle, or InvalidMesh on failure.
     */
    size_t uploadMeshToGPU(const std::string& name, const MeshData& data,
                           const std::filesystem::path& sourcePath, bool imported);

    /// Finds, loads and uploads a renderer's mesh (or reuses a loaded one) and sets its handle.
    void loadRendererMesh(MeshRendererComponent& renderer);

signals:
    void sceneHierarchyChanged();
    void deleteSelectionRequested();
    // A kit piece was clicked in the viewport; its shape is selected and ConstructionSystem::PickedPiece names it.
    void kitPiecePicked();
    void viewportContextMenuRequested(float x, float y);
    void cameraSpeedChanged(float speed);
    void pilotCameraChanged(); ///< piloting started or stopped (also when the piloted camera goes away)

    /**
     * @brief Emitted when engine initialization completes.
     * @param success true if initialization succeeded.
     */
    void engineInitialized(bool success);

    /**
     * @brief Emitted when a frame has been rendered.
     * @param dt Delta time since last frame in seconds.
     */
    void frameRendered(float dt);

    /**
     * @brief Emitted when an error occurs.
     * @param message Error description.
     */
    void engineError(const QString& message);

    /**
     * @brief Emitted when play mode state changes.
     */
    void playStateChanged(bool playing, bool paused);

    /** @brief Rendering moved to this window (the editor viewport, or a Play window). */
    void presentationTargetChanged(QtViewportWindow* window);

    /** @brief The construction tool changed mode or what it is asking for. */
    void constructionStatusChanged(const QString& status);

private slots:
    /**
     * @brief Called by QTimer to tick the engine.
     */
    void onTick();

private:
    void placePlayerAtEditorCamera(Scene& scene);
    void ensureConstructionSink();
    bool createVulkanInstance();
    bool initializeVulkanDevice();
    void applyPresentationTarget();
    void connectViewport(QtViewportWindow* window);
    bool createSwapchain();
    /// The open project's configuration resolved for this device and the editor, which starts even when the project's
    /// own choice cannot run, so that it can be corrected.
    Hephaestus::GraphicsSelection resolveProjectGraphics();
    void renderFrame();
    /** Applies GPU viewport pick once readback completes (see RendererEditorFeatures::TakeViewportPickResult). */
    void tryApplyCompletedViewportPick();
    void createTestMesh();
    void cleanupVulkanResources();
    void createBuiltinMeshes();
    void loadEditorCameraMesh(const std::filesystem::path& projectRoot);
    std::string normalizeAssetPath(const std::string& assetPath) const;
    
    // Input helper methods
    void updateKeyState(int key, bool pressed);
    void resetInputState();
    void populateGameplayInput();
    void loadProjectInputMap();
    void syncViewportCursorCapture();
    void runSimulationFrame(float dt);
    void simulateGameplayFrame(float dt);
    bool reloadRuntimeScene(const std::string& scenePath, std::string& outError);
    void captureGizmoMultiDragWorldStarts(Scene* scene);
    // Moves a translated world transform so the moved shape's faces sit flush on nearby shapes' faces.
    void SnapMovedFacesToNeighbours(Scene& scene, entt::entity primary, Mat4& newWorldPrimary) const;
    void clearGizmoMultiDragWorldStarts();
    void selectEntitiesInViewportRect(float x0, float y0, float x1, float y1,
                                      bool add, bool toggle);

    EngineState m_state = EngineState::Uninitialized;
    bool m_builtinMeshesCreated = false;

    // Project root directory for mesh path resolution (set by EditorMainWindow)
    std::string m_projectRoot;
    Hephaestus::GraphicsSession m_graphics;              // the open project's
    nlohmann::json m_previewOverrides = nlohmann::json::object();
    Hephaestus::GraphicsSession m_playGraphics;          // the same for the game running in Play
    Hephaestus::RendererQualitySettings m_editorQuality; // restored when Play stops
    std::string m_assetRoot;
    // Resolves mesh asset keys to files; set by RebuildSceneMeshes for the loaded scene's project.
    std::function<std::filesystem::path(const std::string&)> m_meshFileResolver;

    // Runtime input tracking (for Lua scripts in Qt path)
    // Indexed by GLFW key codes; true = pressed.
    static constexpr int kMaxTrackedKeys = 512;
    bool m_runtimeKeys[kMaxTrackedKeys] = {};
    // Mouse buttons indexed by GLFW button code
    static constexpr int kMaxTrackedMouse = 8;
    bool m_runtimeMouseButtons[kMaxTrackedMouse] = {};
    double m_runtimeMouseX = 0.0;
    double m_runtimeMouseY = 0.0;
    double m_runtimeMouseDeltaX = 0.0;
    double m_runtimeMouseDeltaY = 0.0;
    double m_runtimeScrollDeltaY = 0.0;
    std::string m_runtimeTypedText;
    Hephaestus::InputSystem m_gameplayInput;

    // Vulkan resources (owned by main.cpp in legacy mode, but we need our own here)
    VkInstance m_instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_debugMessenger = VK_NULL_HANDLE;
    std::unique_ptr<VulkanDevice> m_device;
    std::unique_ptr<VulkanSwapchain> m_swapchain;
    
    // Shared frame renderer
    std::unique_ptr<Hephaestus::Renderer> m_frameRenderer;
    // Render-relevant state extracted from the active scene once per frame, just before RenderFrame.
    Hephaestus::SceneSync m_renderScene;
    std::function<void(float dt)> m_preRenderCallback;
    std::function<void()> m_beforePlayCallback;
    std::vector<EditorDebugLine> m_debugLines;
    std::vector<EditorDebugPoint> m_debugPoints;
    
    // Editor context - single source of truth for scene, selection, etc.
    Hephaestus::EditorContext m_editorContext;
    
    // Camera controller - UE5-style navigation
    Hephaestus::EditorCameraController m_cameraController;
    
    // Camera state for rendering
    Hephaestus::RenderCamera m_camera;
    Hephaestus::FrameRenderConfig m_renderConfig;
    
    // Input state tracking
    Hephaestus::CameraInputState m_inputState;
    float m_lastMouseX = 0.0f;
    float m_lastMouseY = 0.0f;
    bool m_hasLastMousePos = false;

    // Gizmo interaction state
    bool m_gizmoDragging = false;
    bool m_viewportDragOwned = false; // viewportDrag took the left-button drag
    int m_gizmoActiveAxis = -1;
    /** Per-entity world matrices at gizmo drag start (multi-select). */
    std::vector<std::pair<entt::entity, Mat4>> m_gizmoDragEntityWorldStart;
    Mat4 m_gizmoDragPrimaryWorldStart = Mat4::Identity();

    // Play Mode
    Hephaestus::PlayModeManager m_playModeManager;
    std::unique_ptr<AudioEngine> m_audioEngine;
    std::unique_ptr<LuaScriptEngine> m_luaScriptEngine;
    // After Lua: destroyed first, since plugin scripts may call into Lua.
    std::unique_ptr<PluginScriptHost> m_pluginScriptHost;
    std::unique_ptr<ScriptEngine>    m_cppScriptEngine;
    std::unique_ptr<Physics::JoltPhysicsEngine> m_joltPhysicsEngine;
    std::unique_ptr<Physics::JoltPhysicsSystem> m_joltPhysicsSystem;
    std::unique_ptr<Physics::CharacterControllerSystem> m_characterControllers;
    void handlePlayPhysicsError(const std::exception& e);
    bool physicsActive() const { return m_physicsInitialized && !m_physicsFailedThisSession; }
    bool m_physicsInitialized = false;
    bool m_physicsFailedThisSession = false;
    float m_gizmoSize = 1.0f;
    bool m_playPhysicsEnabled = true;
    bool m_selectedCameraPreview = true;
    std::vector<Hephaestus::RendererEditorFeatures::CameraViewRequest> m_cameraPanelViews;
    bool m_gamepadBackendTried = false;
    bool m_gamepadBackendReady = false;
    std::uint64_t m_runtimeUIUpdateSerial = 0;
    GLFWwindow* m_glfwWindow = nullptr;   // borrowed from main if GLFW path exists
    bool m_editorGizmoVisibleBeforePlay = true;

    // Viewport connection
    QtViewportWindow* m_viewport = nullptr;
    QtViewportWindow* m_editorViewport = nullptr;
    QtViewportWindow* m_pendingPresentTarget = nullptr;
    bool m_presentPending = false;
    NativeSurface m_currentSurface;

    // Render loop
    QTimer m_renderTimer;
    QElapsedTimer m_frameTimer;
    float m_lastFrameTime = 0.0f;
    std::string m_previewProfile; // the quality profile previewed for this session; empty: the project's default
    bool m_renderInProgress = false;
    bool m_reportedFatalRenderError = false;
    bool m_stepping = false;

    // Swapchain state
    bool m_swapchainNeedsRecreation = false;
    uint32_t m_pendingWidth = 0;
    uint32_t m_pendingHeight = 0;

    /** Viewport LMB pick waits one frame for GPU ID readback before updating selection. */
    bool m_viewportPickWaitingReadback = false;
    bool m_viewportPickCtrlHeld = false;
    bool m_viewportPickShiftHeld = false;
    bool m_viewportPickAltHeld = false;

    /** Mouse press position saved for picking (use press, not release, to avoid jitter). */
    float m_pickPressX = 0.0f;
    float m_pickPressY = 0.0f;
    bool  m_pickPressValid = false;
    bool m_marqueeSelecting = false;
    float m_marqueeCurrentX = 0.0f;
    float m_marqueeCurrentY = 0.0f;
    float m_rmbPressX = 0.0f;
    float m_rmbPressY = 0.0f;
    bool m_rmbMoved = false;
    entt::entity m_placementPreview = entt::null;
    bool viewportRay(float x, float y, Ray& outRay) const;
    Hephaestus::Construction::ConstructionSystem m_construction;
    std::vector<EditorDebugLine> m_heatmapLines;
    std::vector<EditorDebugLine> m_motionTrailLines;
    std::vector<EditorDebugPoint> m_motionTrailPoints;
    void UpdatePilot();
    void AppendFramingGuides(std::vector<EditorDebugLine>& lines) const;
    entt::entity m_pilotCamera = entt::null;
    Hephaestus::RenderCamera m_pilotWritten; ///< the view pose last given to the camera or taken from it
    float m_pilotSavedFov = 60.0f;
    bool m_pilotFlying = false;              ///< the view is moving the camera (one undo step per flight)
    float m_pilotStill = 0.0f;               ///< seconds since the view last moved the camera
    bool m_framingGuides = true;
    float m_framingAspect = 0.0f;
    entt::entity m_viewportPickOpening = entt::null;  // the opening the last pick click passed through
    Hephaestus::Construction::ConstructionTool m_constructionTool;
    std::uint64_t m_constructionSceneIdentity = 0;
    std::string m_lastConstructionStatus;
    bool m_constructionOwnsClick = false;
    std::function<void(Scene&)> m_playAfterSnapshot;
    Vec3 m_playerSpawnEye;
    float m_playerSpawnYaw = 0.0f;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif // HEPHAESTUS_EDITOR_QT_UI

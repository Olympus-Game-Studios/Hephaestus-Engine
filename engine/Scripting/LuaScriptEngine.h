#pragma once
#include <string>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <filesystem>
#include <chrono>
#include <limits>
#include <cstdint>
#include <functional>

#ifndef LUA_AVAILABLE
    #define LUA_AVAILABLE 0
#endif

#include "../Core/Math.h"
#include "../Core/PropertyValue.h"
#include "../Physics/PhysicsContactEvents.h"

#if LUA_AVAILABLE
    #include <lua.hpp>
#else
    // Lua not available - use stubs
    typedef void lua_State;
#endif

// Forward declarations
class Entity;
class PluginScriptHost;
class Scene;
namespace Hephaestus {
struct TimelineComponent;
class InputSystem;
class Renderer;
struct GraphicsSession;
}
namespace Hephaestus::Navigation {
class NavMesh;
}
struct GLFWwindow;
struct LuaScriptComponent;
struct TransformComponent;
struct TagComponent;
struct CharacterComponent;
struct RenderMesh;
using MeshRendererComponent = RenderMesh;
class AudioEngine;

namespace Hephaestus::HephaestusUI {
    class UIElement;
    class UIScreen;
    class UISystem;
    class UIContext;
    class UIRenderer;
    struct UIStyle;
}
#include "../UI/HephaestusUI/UIStyle.h"

namespace entt {
    enum class entity : uint32_t;
}

struct CameraBinding {
    std::function<void(bool)> setActive;
    std::function<bool()> isActive;
    std::function<void(const Vec3&)> setPosition;
    std::function<Vec3()> getPosition;
    std::function<void(const Vec3&)> setRotation;
    std::function<Vec3()> getRotation;
    std::function<void(const Vec3&)> translate;
    /// The view camera's vertical field of view in degrees, when no Camera entity is active.
    std::function<void(float)> setFieldOfView;
    std::function<float()> getFieldOfView;
    /// The world ray through (u, v) of the view as it is drawn (0 at its top-left corner, 1 at its bottom-right), from
    /// whichever camera draws it; false when there is no view.
    std::function<bool(float u, float v, Ray& out)> viewRay;
};

struct PhysicsRaycastHit {
    bool hit = false;
    float distance = 0.0f;
    Vec3 point{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    uint32_t entityId = std::numeric_limits<uint32_t>::max(); // max = no entity mapping
    bool sensor = false;
};

enum class LuaScriptSlot : uint8_t {
    Gameplay = 0,
    CharacterController = 1
};

struct LuaScriptInstanceKey {
    uint32_t entityId = 0;
    LuaScriptSlot slot = LuaScriptSlot::Gameplay;

    bool operator==(const LuaScriptInstanceKey& other) const noexcept {
        return entityId == other.entityId && slot == other.slot;
    }
};

struct LuaScriptInstanceKeyHash {
    std::size_t operator()(const LuaScriptInstanceKey& key) const noexcept {
        return (static_cast<std::size_t>(key.entityId) << 1) ^ static_cast<std::size_t>(key.slot);
    }
};

struct CharacterBinding {
    std::function<bool(uint32_t entityId, float worldX, float worldZ)> move;
    std::function<bool(uint32_t entityId)> jump;
    std::function<bool(uint32_t entityId, bool crouched)> setCrouched;
    std::function<bool(uint32_t entityId, bool prone)> setProne;
    std::function<bool(uint32_t entityId)> isProne;
    std::function<bool(uint32_t entityId)> isGrounded;
    std::function<bool(uint32_t entityId, float multiplier)> setSpeedMultiplier;
    std::function<bool(uint32_t entityId, float& outMultiplier)> getSpeedMultiplier;
    std::function<bool(uint32_t entityId)> isCrouched;
    std::function<bool(uint32_t entityId)> isStandBlocked;
    std::function<bool(uint32_t entityId, Vec3& out)> getVelocity;
    std::function<bool(uint32_t entityId, Vec3& out)> getGroundNormal;
    std::function<bool(uint32_t entityId, Vec3& out)> getGroundVelocity;
    std::function<bool(uint32_t entityId, std::string& outState)> getGroundState;
    std::function<bool(uint32_t entityId, float x, float y, float z)> teleport;
    std::function<bool(uint32_t entityId, float radians)> setFacingYaw;
    std::function<bool(uint32_t entityId, const Vec3& impulse, const Vec3* impulsePoint, std::string& outError)> ragdoll;
    std::function<bool(uint32_t entityId)> isRagdoll;
};

struct PhysicsBinding {
    std::function<bool(uint32_t entityId)> hasBody;
    std::function<bool(uint32_t entityId, Vec3& outVelocity)> getLinearVelocity;
    std::function<bool(uint32_t entityId, const Vec3& velocity, bool activate)> setLinearVelocity;
    std::function<bool(uint32_t entityId, const Vec3& velocity, bool activate)> setAngularVelocity;
    std::function<bool(uint32_t entityId, const Vec3& rotationEuler, bool activate)> setRotation;
    std::function<bool(const std::vector<uint32_t>& ignoreEntityIds, const Vec3& origin, const Vec3& direction, float maxDistance, PhysicsRaycastHit& outHit, const char* layerName, std::string& outError, bool ignoreSensors)> raycast;
    std::function<bool(uint32_t entityId)> isGrounded;
    std::function<bool(uint32_t entityId, float wishX, float wishZ, float speed)> move;
    std::function<bool(uint32_t entityId, float impulse)> jump;
};

/**
 * Manages Lua scripting for the engine
 * Provides C++ bindings to engine systems
 * Handles script loading, execution, and lifecycle
 */
class LuaScriptEngine {
public:
    LuaScriptEngine();
    ~LuaScriptEngine();

    /**
     * Initialize the Lua engine with bindings
     */
    void Initialize(Scene* scene, GLFWwindow* window);

    /**
     * Load and execute a Lua script file
     * Returns true if successful
     */
    bool LoadScript(const std::string& filepath);

    /**
     * Call a global Lua function with no arguments
     */
    bool CallFunction(const std::string& functionName);

    /**
     * Call a global Lua function for an entity
     * Pushes entity as userdata argument
     */
    bool CallEntityFunction(const std::string& functionName, Entity entity);

    /**
     * Call a function on the entity's Lua script with arguments: its gameplay
     * script, or its character controller script. Returns false when that
     * script is not Lua or does not define the function.
     */
    bool CallEntityFunction(const std::string& functionName, Entity entity,
                            const std::vector<PropertyValue>& args,
                            LuaScriptSlot slot = LuaScriptSlot::Gameplay);

    /// Resolve an authored script path against the project and plugin search paths.
    std::filesystem::path ResolveScriptPath(const std::string& scriptPath) const;

    /// Plugin-language scripts that entity:Call falls back to when the target
    /// entity's script is not Lua.
    void SetPluginScriptHost(PluginScriptHost* host) { m_PluginScripts = host; }

    /**
     * Execute Lua code directly
     */
    bool ExecuteString(const std::string& luaCode);

    /// Runs console input in the global environment: an expression's values,
    /// or a statement. Returns the values or the error; ok says which.
    std::string EvaluateConsole(const std::string& code, bool& ok);

    struct ApiEntry {
        std::string name; // "print", "Input", "Input.isActionDown"
        std::string kind; // Lua type name of the value
    };

    /// Globals and the members of global tables that scripts can use.
    static std::vector<ApiEntry> DescribeApi();

    /**
     * Get the Lua state (for advanced usage)
     */
    lua_State* GetState() { return m_State; }

    /**
     * Returns true if Lua is available and initialized
     */
    bool IsLuaAvailable() const;

    /**
     * Update active Lua scripts (onUpdate)
     */
    void Update(Scene& scene, float deltaTime);

    /**
     * Force every live script instance to reload on the next Update().
     *
     * This reuses the existing mtime/embedded-source reload path rather than
     * building a parallel loader. Used by the editor automation host to
     * implement a semantic script reload request.
     */
    void RequestReloadAll();

    /**
     * Late update active Lua scripts (onLateUpdate)
     */
    void LateUpdate(Scene& scene, float deltaTime);

    /**
     * Dispatch onAnimationFinished after CharacterAnimationSystem::Tick.
     */
    void DispatchAnimationFinished(Scene& scene);

    /**
     * Dispatch onTrigger* and onCollision* after the fixed physics step.
     * Exit events pass no contact. A destroyed other entity is nil.
     */
    void DispatchContactEvents(Scene& scene, const std::vector<Physics::PhysicsContactEvent>& events);

    /**
     * Notify engine that play mode just started
     */
    void OnSimulationStarted();

    /**
     * Notify engine that play mode ended (stop button)
     */
    void OnSimulationStopped();

    /**
     * Handle entity destruction so onDestroy can be invoked immediately
     */
    void OnEntityDestroyed(Entity entity);

    /**
     * Update window pointer for input bindings
     */
    void SetWindow(GLFWwindow* window);

    /**
     * Configure where Lua should search for script files
     */
    void SetProjectRoot(const std::filesystem::path& rootPath);
    const std::filesystem::path& GetProjectRoot() const { return m_ProjectRoot; }

    /**
     * Renderer used to upload Character visuals when Scene.instantiate spawns a prefab.
     */
    void SetFrameRenderer(Hephaestus::Renderer* renderer);
    /// Graphics options for the player; borrowed, null: the Graphics quality functions have nothing to change.
    void SetGraphicsSession(Hephaestus::GraphicsSession* session) { m_Graphics = session; }

    /**
     * Shutdown and cleanup
     */
    void Shutdown();

    /**
     * Provide camera control callbacks for Lua bindings
     */
    void SetCameraBinding(CameraBinding binding);

    /**
     * Provide physics callbacks (Jolt) for Lua bindings
     */
    void SetPhysicsBinding(PhysicsBinding binding);
    void SetCharacterBinding(CharacterBinding binding);

    /// Loads and uploads the mesh of a renderer spawned by Scene.instantiate when no entity has it loaded yet.
    using SpawnedMeshLoader = std::function<void(MeshRendererComponent&)>;
    void SetSpawnedMeshLoader(SpawnedMeshLoader loader);

    /// Provide the shared input system populated by the current host.
    void SetInputSystem(Hephaestus::InputSystem* inputSystem);
    Hephaestus::InputSystem* GetInputSystem() const { return m_InputSystem; }

    using QuitRequestCallback = std::function<void()>;
    void SetQuitRequestCallback(QuitRequestCallback cb) { m_QuitRequestCallback = std::move(cb); }
    // Graphics.openSettings(): the packaged game opens its graphics settings screen.
    void SetOpenGraphicsSettingsCallback(std::function<void()> cb) { m_OpenGraphicsSettingsCallback = std::move(cb); }

    // Requests a scene change at the next safe point: the given scene (a project path), or the current one when
    // the path is empty. Returns false when the host refuses.
    using SceneReloadCallback = std::function<bool(const std::string& scenePath)>;
    void SetSceneReloadCallback(SceneReloadCallback cb) { m_SceneReloadCallback = std::move(cb); }

    // Gameplay time multiplier set by Time.setScale; the host scales each frame's dt by it. Reset to 1 when a
    // simulation starts, stops or changes scene.
    float GetTimeScale() const { return m_TimeScale; }
    // The frame's real dt, for Time.unscaledDeltaTime.
    void SetUnscaledDeltaTime(float dt) { m_UnscaledDeltaTime = dt; }
    // Folder Storage.save and Storage.load use; empty disables them.
    void SetStorageRoot(const std::filesystem::path& root) { m_StorageRoot = root; }
    // Config.save("Settings") writes <root>/<prefix>Settings.ini.
    void SetConfigRoot(const std::filesystem::path& root, const std::string& prefix = {})
    {
        m_ConfigRoot = root;
        m_ConfigPrefix = prefix;
    }

    /**
     * Provide audio backend for Lua Audio.* bindings.
     */
    void SetAudioEngine(AudioEngine* audioEngine);
    /// Whether this is Editor Play or a Development build, for Lua `Application.isDevelopment()`: developer tools
    /// such as cheat menus check it, so Release games never reach them.
    void SetDevelopment(bool development) { m_Development = development; }

    /**
     * Provide runtime UI bridge for Lua UI.* bindings.
     */
    void SetUIBindings(Hephaestus::HephaestusUI::UISystem* uiSystem,
                       Hephaestus::HephaestusUI::UIContext* uiContext,
                       Hephaestus::HephaestusUI::UIRenderer* uiRenderer);

    /// A prefab spawn request; Scene.instantiate's options.
    struct PrefabSpawn {
        std::string prefabPath;
        bool hasPosition = false;
        Vec3 position{0.0f, 0.0f, 0.0f};
        bool hasRotation = false;
        Vec3 rotationDegrees{0.0f, 0.0f, 0.0f};
        uint32_t parentId = 0;
        bool hasParent = false;
        std::unordered_map<std::string, PropertyValue> vars;
    };

    // Engine services the Lua bindings share with plugin languages (PluginScriptHost).
    const PhysicsBinding& GetPhysicsBinding() const { return m_PhysicsBinding; }
    const CharacterBinding& GetCharacterBinding() const { return m_CharacterBinding; }
    const CameraBinding& GetCameraBinding() const { return m_CameraBinding; }
    AudioEngine* GetAudioEngine() const { return m_AudioEngine; }
    int GetCursorMode() const { return m_CurrentCursorMode; }
    void ApplyCursorMode(int mode);
    void RequestQuit();
    bool RequestSceneReload();
    bool SetEntityName(uint32_t entityId, const std::string& name);
    bool SetMeshVisible(uint32_t entityId, bool visible);
    bool IsMeshVisible(uint32_t entityId) const;
    Entity SpawnPrefab(const PrefabSpawn& spawn);
    /// Destroys at the end of the current script pass, or now outside one.
    void DestroyEntity(uint32_t entityId);
    /// Scripts that run outside Lua's Update bracket their pass with these so
    /// destroys are deferred and spawned characters are bound, as in Lua.
    void BeginScriptPass();
    void EndScriptPass(Scene& scene);
    bool IsSceneReloadRequested() const { return m_SceneReloadRequested; }
    /// Asks the host to load `scenePath` at the next safe point, as Scene.load does; false when one is pending.
    bool RequestSceneLoad(const std::string& scenePath);
    Entity FindActiveCamera() const;
    bool SetCameraActive(uint32_t entityId, bool active);
    bool EvaluateSocket(uint32_t entityId, const std::string& socketName, bool sceneWorld,
                        Vec3& outPosition, Vec3& outRotation);

    // Game UI, shared by Lua's UI, display and destroy tables and plugin languages.
    // Screens and widgets are handles; 0 means none.
    enum class UIWidgetKind : uint32_t { Panel, Text, Button, Image, VerticalBox, HorizontalBox, Grid, Path };
    /// One per Lua UI.set* function. Enums are the Lua strings ("topCenter", "fit", ...).
    enum class UIWidgetProperty : uint32_t {
        Position, Size, Visible, Opacity, ZOrder, Text, Image, Spacing, GridColumns, GridSpacing,
        Enabled, Padding, Margin, MinSize, MaxSize, Anchor, HAlignment, VAlignment, BackgroundColor,
        BorderColor, BorderWidth, CornerRadius, TextColor, FontSize, FontBold, FontItalic,
        TextAlignment, TextShadow, TextShadowColor, TextShadowOffset, WordWrap, Focused,
        ChildAlignment, ImageScaleMode, ImageTint, FontFamily, LetterSpacing
    };
    bool UIIsAvailable() const;
    uint32_t UICreateSimpleMenu();
    uint32_t UICreateScreen(const std::string& name);
    uint32_t UIGetRoot(uint32_t screenHandle);
    /// text is a Text's text, a Button's label or an Image's image id.
    uint32_t UICreateWidget(uint32_t parentHandle, UIWidgetKind kind, const std::string& text);
    void UIClearScreens();
    size_t UIGetScreenCount() const;
    bool UISetScreenVisible(const std::string& name, bool visible);
    bool UISetScreenActive(const std::string& name, bool active);
    bool UISetViewportSize(float width, float height);
    /// The UI's size in layout units; false without a UI.
    bool UIGetLayoutSize(float& width, float& height) const;
    /// Viewport pixels per UI layout unit; 0 without a UI.
    float UIGetScale() const;
    size_t UIGetDrawCommandCount() const;
    /// Positions and sizes are Vec2, colours Vec4 (r, g, b, a), padding and
    /// margin a number or Vec4 (top, right, bottom, left), enums strings.
    bool UISet(uint32_t handle, UIWidgetProperty property, const PropertyValue& value);
    /// Style fields use the names of Lua's style tables (backgroundColor, fontSize, padding, ...).
    bool UISetStyle(uint32_t handle, const PropertyValue::Object& fields);
    bool UISetButtonStyle(uint32_t handle, const std::string& state, const PropertyValue::Object& fields);
    bool UIRegisterThemeStyle(const std::string& name, const PropertyValue::Object& fields);
    bool UIApplyThemeStyle(uint32_t handle, const std::string& name);
    bool UISetCursorMode(bool uiMode);
    bool UIIsCursorModeUI() const;
    bool UIIsButton(uint32_t handle) const;
    bool UISetOnClick(uint32_t handle, std::function<void()> callback);
    bool UISetOnHover(uint32_t handle, std::function<void(bool)> callback);
    /// A Path widget's outlines (points in its local layout units), triangulated now; false for another widget.
    bool UISetPathContours(uint32_t handle, std::vector<std::vector<Vec2>> contours);
    // "union" (the default: no holes), "nonzero" or "evenodd"; false for another name or a widget that isn't a path.
    bool UISetPathFillRule(uint32_t handle, const std::string& rule);
    /// UIScreen::SetRenderTarget for a screen handle; false for no screen or a size outside 1 to 4096.
    bool UISetScreenRenderTarget(uint32_t screenHandle, const std::string& imageId, uint32_t width, uint32_t height,
                                 bool everyFrame);
    uint32_t UILoadHUI(const std::string& filePath, std::string& outError);
    uint32_t UIGetWidget(uint32_t screenHandle, const std::string& widgetId) const;
    uint32_t UIDisplay(const std::string& filePath, std::string& outError);
    bool UIDestroy(uint32_t screenHandle);
    bool UIDestroyCurrent();
    void UIDestroyAll();

private:
    friend struct LuaEntityReference;

    lua_State* m_State = nullptr;
    PluginScriptHost* m_PluginScripts = nullptr;
    Scene* m_Scene = nullptr;
    std::shared_ptr<Hephaestus::Navigation::NavMesh> m_NavMesh;
    bool m_NavBuildAttempted = false;
    std::uint32_t m_NavRandomState = 0x2545F491u;
    GLFWwindow* m_Window = nullptr;
    std::filesystem::path m_ProjectRoot;
    Hephaestus::Renderer* m_FrameRenderer = nullptr;
    Hephaestus::GraphicsSession* m_Graphics = nullptr;
    CameraBinding m_CameraBinding{};
    PhysicsBinding m_PhysicsBinding{};
    CharacterBinding m_CharacterBinding{};
    SpawnedMeshLoader m_SpawnedMeshLoader;
    Hephaestus::InputSystem* m_InputSystem = nullptr;
    std::unordered_set<std::string> m_MissingInputNames;
    QuitRequestCallback m_QuitRequestCallback;
    std::function<void()> m_OpenGraphicsSettingsCallback;
    static int Lua_Graphics_openSettings(lua_State* L);
    SceneReloadCallback m_SceneReloadCallback;
    AudioEngine* m_AudioEngine = nullptr;
    bool m_Development = false;
    Hephaestus::HephaestusUI::UISystem* m_UISystem = nullptr;
    Hephaestus::HephaestusUI::UIContext* m_UIContext = nullptr;
    Hephaestus::HephaestusUI::UIRenderer* m_UIRenderer = nullptr;
    int m_CurrentCursorMode = 0; // 0=normal, 1=disabled

    static constexpr std::chrono::milliseconds kScriptRecheckInterval{500};
    struct ScriptInstance {
        uint32_t entityId = 0;
        LuaScriptSlot slot = LuaScriptSlot::Gameplay;
        std::string userPath;
        std::filesystem::path resolvedPath;
        std::filesystem::file_time_type lastWriteTime{};
        std::chrono::steady_clock::time_point lastFileCheck{};
        size_t embeddedSourceHash = 0;
        bool forceReload = false;
        int environmentRef = -1;
        int onAwakeRef = -1;
        int onEnableRef = -1;
        int onUpdateRef = -1;
        int onLateUpdateRef = -1;
        int onDisableRef = -1;
        int onDestroyRef = -1;
        int onAnimationFinishedRef = -1;
        int onTriggerEnterRef = -1;
        int onTriggerStayRef = -1;
        int onTriggerExitRef = -1;
        int onCollisionEnterRef = -1;
        int onCollisionStayRef = -1;
        int onCollisionExitRef = -1;
        bool awakeCalled = false;
        bool valid = false;
        bool errorLogged = false;
        bool functionErrorLogged = false;
        std::string lastBindingError;
    };

    std::unordered_map<LuaScriptInstanceKey, ScriptInstance, LuaScriptInstanceKeyHash> m_ScriptInstances;
    std::vector<LuaScriptInstanceKey> m_ActiveUpdateOrder;
    std::vector<std::filesystem::path> m_SearchPaths;

    using PendingSpawn = PrefabSpawn;

    struct PendingDestroy {
        uint32_t entityId = 0;
    };

    std::vector<PendingSpawn> m_PendingSpawns;
    std::vector<PendingDestroy> m_PendingDestroys;
    bool m_UpdatingScripts = false;
    bool m_SceneReloadRequested = false;

    uint32_t m_CurrentEntityId = std::numeric_limits<uint32_t>::max();
    float m_CurrentDeltaTime = 0.0f;
    float m_TimeScale = 1.0f;
    float m_UnscaledDeltaTime = 0.0f;
    std::filesystem::path m_StorageRoot;
    std::filesystem::path m_ConfigRoot;
    std::string m_ConfigPrefix;

    static LuaScriptEngine* s_Instance;
    static LuaScriptEngine* GetInstance();

    /**
     * Register all C++ bindings with Lua
     */
    void RegisterBindings();

    /**
     * Register Entity bindings
     */
    void RegisterEntityBindings();

    /**
     * Register Transform bindings
     */
    void RegisterTransformBindings();
    void RegisterMeshBindings();
    void RegisterParticleBindings();
    void RegisterTimelineBindings();
    void RegisterNavBindings();
    // Builds the navmesh from the current scene on first use after Play starts or Nav.rebuild().
    Hephaestus::Navigation::NavMesh* EnsureNavMesh();
    bool ReadNavPoint(lua_State* L, int index, Vec3& out);

    /**
     * Register Input bindings
     */
    void RegisterInputBindings();

    /**
     * Register utility functions
     */
    void RegisterUtilityBindings();

    /**
     * Register script parameter declarations
     */
    void RegisterExposeBindings();

    /**
     * Register camera bindings
     */
    void RegisterCameraBindings();
    void RegisterGraphicsBindings();

    /**
     * Register physics bindings
     */
    void RegisterPhysicsBindings();
    void RegisterCharacterBindings();

    /**
     * Register audio bindings
     */
    void RegisterAudioBindings();
    void RegisterUIBindings();

    void RebuildSearchPaths();
    void AddSearchPath(const std::filesystem::path& path);

    static LuaScriptInstanceKey MakeInstanceKey(uint32_t entityId, LuaScriptSlot slot);
    ScriptInstance* FindInstance(uint32_t entityId, LuaScriptSlot slot);
    ScriptInstance* EnsureInstance(Scene& scene,
                                   entt::entity entityHandle,
                                   LuaScriptComponent& component,
                                   LuaScriptSlot slot);
    void DestroyInstance(LuaScriptInstanceKey key, bool callOnDestroy);
    void DestroyAllSlotsForEntity(uint32_t entityId, bool callOnDestroy);
    void AwakeInstanceIfNeeded(Scene& scene, entt::entity entityHandle, ScriptInstance& instance);
    void UpdateInstance(Scene& scene, entt::entity entityHandle, ScriptInstance& instance, float deltaTime);
    bool PushSocketTable(lua_State* L, uint32_t entityId, const char* socketName, bool sceneWorld);
    void LogBindingError(ScriptInstance* instance, const std::string& message);
    void LogBindingErrorForEntity(uint32_t entityId, const std::string& message);
    CharacterComponent* CharacterFromLuaSelf(lua_State* L, const char* meta);
    void ReleaseInstanceResources(ScriptInstance& instance);
    bool LoadScriptForInstance(ScriptInstance& instance, const LuaScriptComponent& component, Entity entity);
    void ApplyVariablesToEnvironment(ScriptInstance& instance, const LuaScriptComponent& component);
    void PushPropertyValue(const PropertyValue& value);
    int FetchFunctionRef(int environmentRef, const std::string& functionName);
    bool CallInstanceFunction(ScriptInstance& instance, int functionRef, Entity entity, float deltaTime, bool includeDelta);
    bool CallInstanceFunctionByName(ScriptInstance& instance, const std::string& functionName, Entity entity, float deltaTime, bool includeDelta);
    Entity MakeEntity(uint32_t entityId) const;
    TransformComponent* GetTransform(uint32_t entityId) const;
    TagComponent* GetTag(uint32_t entityId) const;
    bool CurrentEntityValid() const;

    void LogLuaError(const std::string& context);

    // Setup the "this" global for OOP-style script access
    void SetupThisForEntity(uint32_t entityId);

    void PushEntityUserdata(lua_State* L, uint32_t entityId);
    std::filesystem::path ResolvePrefabPath(const std::string& prefabPath) const;
    Entity ExecuteSpawn(const PendingSpawn& spawn);
    void ExecuteDestroy(uint32_t entityId);
    void FlushDeferredSceneOps();
    void ClearDeferredSceneOps();
    PropertyValue ParsePropertyValueFromLua(lua_State* L, int index);

    // Lua callback helpers
    static int Lua_Transform_getPosition(lua_State* L);
    static int Lua_Transform_setPosition(lua_State* L);
    static int Lua_Transform_translate(lua_State* L);
    static int Lua_Transform_getRotation(lua_State* L);
    static int Lua_Transform_setRotation(lua_State* L);
    static int Lua_Transform_rotate(lua_State* L);
    static int Lua_Transform_getScale(lua_State* L);
    static int Lua_Transform_setScale(lua_State* L);
    static int Lua_Mesh_setVisible(lua_State* L);
    static int Lua_Mesh_isVisible(lua_State* L);
    static int Lua_Particles_play(lua_State* L);
    static int Lua_Nav_isReady(lua_State* L);
    static int Lua_Nav_rebuild(lua_State* L);
    static int Lua_Nav_findPath(lua_State* L);
    static int Lua_Nav_closestPoint(lua_State* L);
    static int Lua_Nav_randomPoint(lua_State* L);
    static int Lua_Particles_stop(lua_State* L);
    static int Lua_Particles_burst(lua_State* L);
    static int Lua_Particles_setRate(lua_State* L);
    static int Lua_Particles_isPlaying(lua_State* L);
    static int Lua_Particles_count(lua_State* L);
    /// The timeline named by a leading string argument (advancing `arg` past it), else the calling entity's.
    static Hephaestus::TimelineComponent* LuaTimelineArg(lua_State* L, int& arg);
    static int Lua_Timeline_play(lua_State* L);
    static int Lua_Timeline_stop(lua_State* L);
    static int Lua_Timeline_isPlaying(lua_State* L);
    static int Lua_Timeline_time(lua_State* L);
    static int Lua_Graphics_setUpscaling(lua_State* L);
    static int Lua_Graphics_getUpscaling(lua_State* L);
    static int Lua_Timeline_pause(lua_State* L);
    static int Lua_Timeline_resume(lua_State* L);
    static int Lua_Timeline_seek(lua_State* L);
    static int Lua_Timeline_skip(lua_State* L);
    static int Lua_Timeline_isCinematicActive(lua_State* L);

    static int Lua_Entity_isValid(lua_State* L);
    static int Lua_Entity_getName(lua_State* L);
    static int Lua_Entity_setName(lua_State* L);

    static int Lua_Input_isKeyPressed(lua_State* L);
    static int Lua_Input_isMouseButtonPressed(lua_State* L);
    static int Lua_Input_getMousePosition(lua_State* L);
    static int Lua_Input_getMouseDelta(lua_State* L);
    static int Lua_Input_getScrollDelta(lua_State* L);
    static int Lua_Input_isActionDown(lua_State* L);
    static int Lua_Input_isActionPressed(lua_State* L);
    static int Lua_Input_isActionReleased(lua_State* L);
    static int Lua_Input_getAxis(lua_State* L);
    static int Lua_Input_isGamepadConnected(lua_State* L);
    static int Lua_Input_setCursorMode(lua_State* L);
    static int Lua_Input_getBindings(lua_State* L);
    static int Lua_Input_setBindings(lua_State* L);
    static int Lua_Input_getPressedControl(lua_State* L);

    static int Lua_Time_deltaTime(lua_State* L);
    static int Lua_Time_unscaledDeltaTime(lua_State* L);
    static int Lua_Time_setScale(lua_State* L);
    static int Lua_Time_getScale(lua_State* L);
    static int Lua_Storage_save(lua_State* L);
    static int Lua_Storage_load(lua_State* L);
    static int Lua_Config_load(lua_State* L);
    static int Lua_Config_save(lua_State* L);
    static int Lua_Config_path(lua_State* L);

    static int Lua_Application_quit(lua_State* L);
    static int Lua_Application_isDevelopment(lua_State* L);
    static int Lua_Graphics_getQuality(lua_State* L);
    static int Lua_Graphics_setQuality(lua_State* L);
    static int Lua_Graphics_isRayTracingAvailable(lua_State* L);

    static int Lua_Camera_setActive(lua_State* L);
    static int Lua_Camera_isActive(lua_State* L);
    static int Lua_Camera_setPosition(lua_State* L);
    static int Lua_Camera_getPosition(lua_State* L);
    static int Lua_Camera_setRotation(lua_State* L);
    static int Lua_Camera_getRotation(lua_State* L);
    static int Lua_Camera_translate(lua_State* L);
    static int Lua_Camera_worldToScreen(lua_State* L);
    static int Lua_Graphics_setMaxTextureSize(lua_State* L);
    static int Lua_Graphics_getMaxTextureSize(lua_State* L);
    static int Lua_Graphics_setScopeLens(lua_State* L);
    static int Lua_Graphics_getRenderer(lua_State* L);
    static int Lua_Graphics_getRenderers(lua_State* L);
    static int Lua_Graphics_setRenderer(lua_State* L);
    static int Lua_Graphics_getQualityProfile(lua_State* L);
    static int Lua_Graphics_setQualityProfile(lua_State* L);
    static int Lua_Graphics_getQualitySettings(lua_State* L);
    static int Lua_Graphics_setQualitySetting(lua_State* L);
    /// Applies the session's profile live, saves the player's choices and pushes what waits for a restart.
    int applyGraphicsChoice(lua_State* L);

    static int Lua_Physics_isAvailable(lua_State* L);
    static int Lua_Physics_hasBody(lua_State* L);
    static int Lua_Physics_getLinearVelocity(lua_State* L);
    static int Lua_Physics_setLinearVelocity(lua_State* L);
    static int Lua_Physics_setAngularVelocity(lua_State* L);
    static int Lua_Physics_setRotation(lua_State* L);
    static int Lua_Physics_raycast(lua_State* L);
    static int Lua_Physics_isGrounded(lua_State* L);
    static int Lua_Physics_move(lua_State* L);
    static int Lua_Physics_jump(lua_State* L);
    static int Lua_Character_move(lua_State* L);
    static int Lua_Character_jump(lua_State* L);
    static int Lua_Character_setCrouched(lua_State* L);
    static int Lua_Character_isGrounded(lua_State* L);
    static int Lua_Character_setSpeedMultiplier(lua_State* L);
    static int Lua_Character_getSpeedMultiplier(lua_State* L);
    static int Lua_Character_isCrouched(lua_State* L);
    static int Lua_Character_isStandBlocked(lua_State* L);
    static int Lua_Character_setProne(lua_State* L);
    static int Lua_Character_isProne(lua_State* L);
    static int Lua_Character_ragdoll(lua_State* L);
    static int Lua_Character_isRagdoll(lua_State* L);
    static int Lua_Character_getVelocity(lua_State* L);
    static int Lua_Character_getGroundNormal(lua_State* L);
    static int Lua_Character_getGroundVelocity(lua_State* L);
    static int Lua_Character_getGroundState(lua_State* L);
    static int Lua_Character_teleport(lua_State* L);
    static int Lua_Character_setFacingYaw(lua_State* L);

    static int Lua_Audio_isAvailable(lua_State* L);
    static int Lua_Audio_play(lua_State* L);
    static int Lua_Audio_stop(lua_State* L);
    static int Lua_Audio_pause(lua_State* L);
    static int Lua_Audio_resume(lua_State* L);
    static int Lua_Audio_setVolume(lua_State* L);
    static int Lua_Audio_isPlaying(lua_State* L);
    static int Lua_Audio_stopAll(lua_State* L);
    static int Lua_Audio_setPitch(lua_State* L);
    static int Lua_Audio_setPosition(lua_State* L);
    static int Lua_Audio_setBusVolume(lua_State* L);
    static int Lua_Audio_getBusVolume(lua_State* L);
    static int Lua_Audio_getVoiceCount(lua_State* L);

    static int Lua_UI_isAvailable(lua_State* L);
    static int Lua_UI_createSimpleMenu(lua_State* L);
    static int Lua_UI_createScreen(lua_State* L);
    static int Lua_UI_getRoot(lua_State* L);
    static int Lua_UI_createPanel(lua_State* L);
    static int Lua_UI_createText(lua_State* L);
    static int Lua_UI_createButton(lua_State* L);
    static int Lua_UI_createImage(lua_State* L);
    static int Lua_UI_createVerticalBox(lua_State* L);
    static int Lua_UI_createHorizontalBox(lua_State* L);
    static int Lua_UI_clearScreens(lua_State* L);
    static int Lua_UI_getScreenCount(lua_State* L);
    static int Lua_UI_setScreenVisible(lua_State* L);
    static int Lua_UI_setScreenActive(lua_State* L);
    static int Lua_UI_setViewportSize(lua_State* L);
    static int Lua_UI_setScale(lua_State* L);
    static int Lua_UI_getScale(lua_State* L);
    static int Lua_UI_getDrawCommandCount(lua_State* L);
    static int Lua_UI_setPosition(lua_State* L);
    static int Lua_UI_setSize(lua_State* L);
    static int Lua_UI_setVisible(lua_State* L);
    static int Lua_UI_setOpacity(lua_State* L);
    static int Lua_UI_setZOrder(lua_State* L);
    static int Lua_UI_setText(lua_State* L);
    static int Lua_UI_setImage(lua_State* L);
    static int Lua_UI_setSpacing(lua_State* L);
    static int Lua_UI_setCursorMode(lua_State* L);
    static int Lua_UI_getCursorMode(lua_State* L);
    static int Lua_UI_setOnClick(lua_State* L);
    static int Lua_UI_setOnHover(lua_State* L);
    static int Lua_UI_createGrid(lua_State* L);
    static int Lua_UI_createPath(lua_State* L);
    static int Lua_UI_setPathContours(lua_State* L);
    static int Lua_UI_setPathFillRule(lua_State* L);
    static int Lua_UI_setScreenRenderTarget(lua_State* L);
    static int Lua_UI_setGridColumns(lua_State* L);
    static int Lua_UI_setGridSpacing(lua_State* L);
    static int Lua_UI_setEnabled(lua_State* L);
    static int Lua_UI_setPadding(lua_State* L);
    static int Lua_UI_setMargin(lua_State* L);
    static int Lua_UI_setMinSize(lua_State* L);
    static int Lua_UI_setMaxSize(lua_State* L);
    static int Lua_UI_setAnchor(lua_State* L);
    static int Lua_UI_setAlignment(lua_State* L);
    static int Lua_UI_setBackgroundColor(lua_State* L);
    static int Lua_UI_setBorderColor(lua_State* L);
    static int Lua_UI_setBorderWidth(lua_State* L);
    static int Lua_UI_setCornerRadius(lua_State* L);
    static int Lua_UI_setTextColor(lua_State* L);
    static int Lua_UI_setFontSize(lua_State* L);
    static int Lua_UI_setFontFamily(lua_State* L);
    static int Lua_UI_setLetterSpacing(lua_State* L);
    static int Lua_UI_setFontBold(lua_State* L);
    static int Lua_UI_setFontItalic(lua_State* L);
    static int Lua_UI_setTextAlignment(lua_State* L);
    static int Lua_UI_measureText(lua_State* L);
    static int Lua_UI_getLayoutSize(lua_State* L);
    static int Lua_UI_setTextShadow(lua_State* L);
    static int Lua_UI_setWordWrap(lua_State* L);
    static int Lua_UI_setStyle(lua_State* L);
    static int Lua_UI_setButtonStyle(lua_State* L);
    static int Lua_UI_setFocused(lua_State* L);
    static int Lua_UI_registerThemeStyle(lua_State* L);
    static int Lua_UI_applyThemeStyle(lua_State* L);
    static int Lua_UI_setChildAlignment(lua_State* L);
    static int Lua_UI_setImageScaleMode(lua_State* L);
    static int Lua_UI_setImageTint(lua_State* L);

    static int Lua_UI_loadHUI(lua_State* L);
    static int Lua_UI_getWidget(lua_State* L);

    // display / destroy global Lua API
    static int Lua_Display_ui(lua_State* L);
    static int Lua_Destroy_ui(lua_State* L);
    void RegisterDisplayDestroyBindings();

    PropertyValue::Object StyleFieldsFromLua(lua_State* L, int tableIndex);
    void ReleaseLuaUICallback(std::unordered_map<uint32_t, int>& callbacks, uint32_t handle);
    std::filesystem::path ResolveHUIPath(const std::string& filePath, std::string& outError) const;
    void LoadHUIController(const std::string& controller, const std::filesystem::path& huiFile, const char* context);
    static void ApplyStyleToPanel(Hephaestus::HephaestusUI::UIElement* element,
                                  const Hephaestus::HephaestusUI::UIStyle& style);

    uint32_t RegisterUIScreenHandle(const std::shared_ptr<Hephaestus::HephaestusUI::UIScreen>& screen);
    uint32_t RegisterUIElementHandle(Hephaestus::HephaestusUI::UIElement* element);
    std::shared_ptr<Hephaestus::HephaestusUI::UIScreen> ResolveUIScreen(uint32_t handle) const;
    /// The screen a Lua argument names: a handle from UI.createScreen, or a screen name.
    std::shared_ptr<Hephaestus::HephaestusUI::UIScreen> ScreenFromArgument(lua_State* L, int index) const;
    Hephaestus::HephaestusUI::UIElement* ResolveUIElement(uint32_t handle) const;
    void ResetUIHandleMaps();

    uint32_t m_NextUIScreenHandle = 1;
    uint32_t m_NextUIElementHandle = 1;
    std::unordered_map<uint32_t, std::shared_ptr<Hephaestus::HephaestusUI::UIScreen>> m_UIScreenHandles;
    std::unordered_map<uint32_t, Hephaestus::HephaestusUI::UIElement*> m_UIElementHandles;
    std::unordered_map<const Hephaestus::HephaestusUI::UIElement*, uint32_t> m_UIElementReverseHandles;
    std::unordered_map<uint32_t, int> m_UIButtonClickCallbacks;
    std::unordered_map<uint32_t, int> m_UIHoverCallbacks;

    // HUI asset widget maps: screen handle -> (widget id -> element handle)
    std::unordered_map<uint32_t, std::unordered_map<std::string, uint32_t>> m_HUIWidgetMaps;

    // Managed HUI instance lifecycle tracking
    struct HUIInstance {
        uint32_t screenHandle = 0;
        std::string sourcePath;
        bool alive = false;
    };
    std::unordered_map<uint32_t, HUIInstance> m_ActiveHUIInstances;
    std::unordered_map<std::string, uint32_t> m_HUIPathToHandle;
    std::vector<uint32_t> m_HUIStack; // most-recent-last; back() = current

    uint32_t displayHUI(const std::string& filePath, std::string& outError);
    bool destroyHUI(uint32_t screenHandle);
    void destroyAllHUIInstances();
    std::string normalizeHUIPath(const std::string& rawPath) const;

    // 'this' entity binding methods (OOP-style API)
    static int Lua_This_GetTransform(lua_State* L);
    static int Lua_This_GetName(lua_State* L);
    static int Lua_This_SetName(lua_State* L);
    static int Lua_This_IsValid(lua_State* L);
    static int Lua_This_GetParent(lua_State* L);
    static int Lua_This_GetId(lua_State* L);
    static int Lua_This_GetCamera(lua_State* L);
    
    // Transform object methods (returned by this:GetTransform())
    static int Lua_TransformObj_GetPosition(lua_State* L);
    static int Lua_TransformObj_GetWorldPosition(lua_State* L);
    static int Lua_TransformObj_SetPosition(lua_State* L);
    static int Lua_TransformObj_GetRotation(lua_State* L);
    static int Lua_TransformObj_SetRotation(lua_State* L);
    static int Lua_TransformObj_GetScale(lua_State* L);
    static int Lua_TransformObj_SetScale(lua_State* L);
    static int Lua_TransformObj_Translate(lua_State* L);
    static int Lua_TransformObj_Rotate(lua_State* L);

    // Camera object methods (returned by this:GetCamera())
    static int Lua_CameraObj_GetFov(lua_State* L);
    static int Lua_CameraObj_SetFov(lua_State* L);
    static int Lua_CameraObj_GetNear(lua_State* L);
    static int Lua_CameraObj_SetNear(lua_State* L);
    static int Lua_CameraObj_GetFar(lua_State* L);
    static int Lua_CameraObj_SetFar(lua_State* L);
    static int Lua_CameraObj_IsActive(lua_State* L);
    static int Lua_CameraObj_SetActive(lua_State* L);

    // Scene camera queries + spawn/destroy
    static int Lua_Scene_FindFirstCamera(lua_State* L);
    static int Lua_Scene_FindCameras(lua_State* L);
    static int Lua_Scene_SetActiveCamera(lua_State* L);
    static int Lua_Scene_GetActiveCamera(lua_State* L);
    static int Lua_Scene_Instantiate(lua_State* L);
    static int Lua_Scene_Destroy(lua_State* L);
    static int Lua_Scene_FindAllWithPrefix(lua_State* L);
    static int Lua_Scene_Reload(lua_State* L);
    static int Lua_Scene_Load(lua_State* L);

    static int Lua_This_Call(lua_State* L);
    static int Lua_This_CallController(lua_State* L);
    static int CallNamedOnSlot(lua_State* L, LuaScriptSlot slot);
    static int Lua_This_GetAnimator(lua_State* L);
    static int Lua_This_GetCharacter(lua_State* L);

    static int Lua_Animator_Play(lua_State* L);
    static int Lua_Animator_CrossFade(lua_State* L);
    static int Lua_Animator_Pause(lua_State* L);
    static int Lua_Animator_Resume(lua_State* L);
    static int Lua_Animator_Stop(lua_State* L);
    static int Lua_Animator_SetSpeed(lua_State* L);
    static int Lua_Animator_IsPlaying(lua_State* L);
    static int Lua_Animator_GetCurrentAnimation(lua_State* L);
    static int Lua_Animator_GetTime(lua_State* L);
    static int Lua_Animator_SetTime(lua_State* L);
    static int Lua_Animator_SetLayer(lua_State* L);
    static int Lua_Animator_ClearLayer(lua_State* L);
    static int Lua_Animator_GetDuration(lua_State* L);

    static int Lua_Character_GetSocket(lua_State* L);
    static int Lua_Character_GetSocketLocal(lua_State* L);

    void RegisterApplicationBindings();
    void RegisterThisBindings();
    void RegisterSceneBindings();
};

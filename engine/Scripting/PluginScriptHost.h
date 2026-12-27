#pragma once

#include "../Assets/ArchiveFileSystem.h"
#include "../Audio/VideoPlayer.h"
#include "../Core/PropertyValue.h"
#include "../PluginAPI/GameModuleAPI.h"
#include "../PluginAPI/ScriptLanguageAPI.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

class LuaScriptEngine;
class Scene;
struct MeshData;
enum class LuaScriptSlot : uint8_t;

namespace Hephaestus {
class InputSystem;
}
namespace Physics {
struct PhysicsContactEvent;
}

/**
 * Runs scripts written in plugin languages (see ScriptLanguageAPI.h) next to
 * the built-in Lua engine, and the play sessions of game modules (see
 * GameModuleAPI.h). A script component whose file extension a plugin
 * language claims is run here; every other script stays with Lua.
 *
 * Game modules and scripts start on the first Update of a play session,
 * scripts reload when their file changes, and OnSimulationStopped tears both
 * down along with the session's archive mounts.
 */
class PluginScriptHost {
public:
    PluginScriptHost();
    ~PluginScriptHost();
    PluginScriptHost(const PluginScriptHost&) = delete;
    PluginScriptHost& operator=(const PluginScriptHost&) = delete;

    /// Lua resolves script paths and receives cross-language calls.
    void SetLuaEngine(LuaScriptEngine* lua) { m_Lua = lua; }
    void SetInputSystem(Hephaestus::InputSystem* input) { m_Input = input; }
    /// What graphicsOpenSettings does: the packaged game opens its graphics settings screen.
    void SetOpenGraphicsSettingsCallback(std::function<void()> callback) { m_OpenGraphicsSettings = std::move(callback); }

    /// GPU upload for meshes game modules create (the renderer's dynamic mesh slots).
    struct MeshSink {
        /// Uploads into `handle`'s slot, or a new slot for MeshRendererComponent::InvalidMesh.
        std::function<size_t(size_t handle, const std::string& name, const MeshData& mesh)> upload;
        std::function<void(size_t handle)> release;
    };
    void SetMeshSink(MeshSink sink) { m_MeshSink = std::move(sink); }

    void Update(Scene& scene, float deltaTime);
    void LateUpdate(Scene& scene, float deltaTime);
    void DispatchContactEvents(Scene& scene, const std::vector<Physics::PhysicsContactEvent>& events);
    /// onAnimationFinished for characters whose clip ended this frame. Run before Lua's dispatch, which clears the flag.
    void DispatchAnimationFinished(Scene& scene);

    /// Destroys every script and language runtime. The next Update starts fresh.
    void OnSimulationStopped();
    void RequestReloadAll();

    /// Calls a function on the plugin-language script in an entity's slot
    /// (its Script component, or its character controller). Returns true when a script handled it.
    bool CallEntityFunction(uint32_t entityId, const std::string& functionName,
                            const std::vector<PropertyValue>& args, LuaScriptSlot slot);

    std::size_t InstanceCount() const { return m_Instances.size(); }
    /// Game modules whose beginPlay succeeded this session.
    std::size_t GameSessionCount() const { return m_GameSessions.size(); }
    const Hephaestus::ArchiveFileSystem& Archives() const { return m_Archives; }

private:
    struct HostApi;
    struct PickMesh; // a runtime mesh's triangles, kept for meshRaycast

    struct Runtime {
        const HPScriptLanguage* language = nullptr;
        void* handle = nullptr;
    };
    struct Instance {
        const HPScriptLanguage* language = nullptr;
        void* runtime = nullptr;
        void* handle = nullptr;
        std::string scriptPath;
        std::filesystem::file_time_type writeTime{};
        bool awake = false;
    };
    struct GameSession {
        const HPGameModule* module = nullptr;
        void* handle = nullptr;
    };
    struct FailedScript {
        std::string scriptPath;
        std::filesystem::file_time_type writeTime{};
    };

    void* RuntimeFor(const HPScriptLanguage* language);
    void UpdateGameModules(float deltaTime);
    void StopGameModules();
    static uint64_t Key(uint32_t entityId, LuaScriptSlot slot);
    static uint32_t EntityOf(uint64_t key);
    static LuaScriptSlot SlotOf(uint64_t key);
    void DestroyInstance(uint64_t key);
    /// Tears down scripts whose entity is gone, before any further callback reaches them.
    void PruneDestroyed();
    bool EntityAlive(uint32_t entityId) const;
    /// A script asked for a scene reload this pass, so no further script may run in the outgoing scene.
    bool ReloadPending() const;
    void Log(HPLogLevel level, const std::string& message) const;
    bool ForwardCall(uint32_t entityId, const char* functionName, const HPValue* args, uint32_t argCount,
                     LuaScriptSlot slot);

    static void HostLog(void* host, uint32_t level, const char* message);
    static int32_t HostIsEntityValid(void* host, HPEntityId entity);
    static HPEntityId HostFindEntity(void* host, const char* name);
    static size_t HostGetEntityName(void* host, HPEntityId entity, char* buffer, size_t bufferSize);
    static int32_t HostGetPosition(void* host, HPEntityId entity, HPVec3* out);
    static int32_t HostSetPosition(void* host, HPEntityId entity, HPVec3 value);
    static int32_t HostGetRotation(void* host, HPEntityId entity, HPVec3* out);
    static int32_t HostSetRotation(void* host, HPEntityId entity, HPVec3 value);
    static int32_t HostGetScale(void* host, HPEntityId entity, HPVec3* out);
    static int32_t HostSetScale(void* host, HPEntityId entity, HPVec3 value);
    static int32_t HostIsActionDown(void* host, const char* action);
    static int32_t HostIsActionPressed(void* host, const char* action);
    static int32_t HostIsActionReleased(void* host, const char* action);
    static float HostGetAxis(void* host, const char* axis);
    static int32_t HostCallEntityFunction(void* host, HPEntityId entity, const char* function,
                                          const HPValue* args, uint32_t argCount);
    static size_t HostGetProjectRoot(void* host, char* buffer, size_t bufferSize);

    HPScriptHostAPI m_Api{};
    LuaScriptEngine* m_Lua = nullptr;
    Hephaestus::InputSystem* m_Input = nullptr;
    std::function<void()> m_OpenGraphicsSettings;
    Scene* m_Scene = nullptr;
    float m_DeltaTime = 0.0f;
    std::shared_ptr<bool> m_Alive = std::make_shared<bool>(true);
    std::vector<Runtime> m_Runtimes;
    std::unordered_map<uint64_t, Instance> m_Instances;
    std::unordered_map<uint64_t, FailedScript> m_Failed;
    std::vector<uint64_t> m_UpdateOrder;
    std::vector<GameSession> m_GameSessions;
    bool m_GameModulesStarted = false;
    MeshSink m_MeshSink;
    std::vector<size_t> m_SessionMeshes;
    std::unordered_map<size_t, std::unique_ptr<PickMesh>> m_PickMeshes; // by mesh handle, one per session mesh
    std::set<std::string> m_SessionRenderTargets; // renderTargetSet's, dropped when the modules stop
    std::vector<std::pair<std::string, std::string>> m_SessionAnimProperties; // animationRegisterProperty's
    std::unordered_map<uint32_t, std::vector<uint32_t>> m_SessionColliders; // owner entity -> its hull colliders
    Hephaestus::ArchiveFileSystem m_Archives;
    std::unordered_map<uint32_t, std::unique_ptr<Hephaestus::VideoPlayer>> m_Videos; // videoPlay handles
    uint32_t m_NextVideo = 1;
};

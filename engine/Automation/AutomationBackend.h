#pragma once

#include "AssetImportService.h"
#include "AutomationTypes.h"
#include "Core/EditorDebugDraw.h"
#include "Core/PlayModeManager.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <entt/entt.hpp>

class AssetDatabase;
class AudioEngine;
class Scene;

namespace Hephaestus {
class AssetManager;
class AssetOperationService;
class AssetReferenceIndex;
namespace Construction {
class ConstructionSystem;
}
}

namespace Hephaestus::Automation {

struct SceneAccess {
    Scene* scene = nullptr;
};

class AutomationBackend {
public:
    virtual ~AutomationBackend() = default;

    [[nodiscard]] virtual HostMask Host() const noexcept = 0;
    [[nodiscard]] virtual SceneAccess ActiveScene() noexcept = 0;
    [[nodiscard]] virtual PlayState GetPlayState() const noexcept = 0;
    [[nodiscard]] virtual bool IsRealtime() const noexcept { return true; }

    [[nodiscard]] virtual Json GetProjectInfo() const { return Json::object(); }
    [[nodiscard]] virtual std::string ActiveScenePath() const { return {}; }
    virtual bool SaveActiveScene(std::string& outError)
    {
        outError = "Saving is unavailable for this host";
        return false;
    }
    virtual bool SaveActiveSceneAs(std::string_view, std::string& outPath, std::string& outError)
    {
        outError = "Saving as a new scene is unavailable for this host";
        return false;
    }
    virtual bool NewScene(std::string_view, std::string& outError)
    {
        outError = "Creating a scene is unavailable for this host";
        return false;
    }
    virtual bool OpenScene(std::string_view, std::string& outPath, std::string& outError)
    {
        outError = "Opening a scene is unavailable for this host";
        return false;
    }
    [[nodiscard]] virtual Json GetEditorState() const { return Json::object(); }
    [[nodiscard]] virtual std::vector<entt::entity> GetSelection() const { return {}; }
    virtual bool SetSelection(const std::vector<entt::entity>&, std::string& outError)
    {
        outError = "Selection is unavailable for this host";
        return false;
    }
    [[nodiscard]] virtual Json GetViewportState() const { return {{"available", false}}; }
    // The renderer's last-frame statistics (Gfx/FrameStatsJson.h); empty when the host has no renderer.
    [[nodiscard]] virtual Json GetRenderStats() const { return Json::object(); }
    [[nodiscard]] virtual Json GetViewportCamera() const { return Json::object(); }
    virtual bool SetViewportCamera(const Json&, std::string& outError)
    {
        outError = "Viewport camera is unavailable";
        return false;
    }
    /// Pilot a camera with the viewport (null stops).
    virtual bool PilotCamera(entt::entity, std::string& outError)
    {
        outError = "Piloting a camera is unavailable";
        return false;
    }
    virtual bool FocusEntities(const std::vector<entt::entity>&, std::string& outError)
    {
        outError = "Viewport framing is unavailable";
        return false;
    }
    struct ViewportPixels {
        std::uint32_t width = 0, height = 0;
        std::uint64_t frame = 0;
        std::vector<std::uint8_t> rgba;
    };
    virtual bool RequestViewportCapture(std::string& outError)
    {
        outError = "Viewport capture is unavailable";
        return false;
    }
    // True means finished (either pixels or error); false means still pending.
    virtual bool PollViewportCapture(ViewportPixels&, std::string&) { return false; }
    virtual void CancelViewportCapture() {}
    // Renderer device capabilities, memory and frame statistics; {"available": false} without a renderer.
    [[nodiscard]] virtual Json GetRendererDiagnostics(bool /*detailed*/) const { return {{"available", false}}; }
    [[nodiscard]] virtual std::uint64_t RenderedFrameCount() const { return 0; }
    // Percentiles over rendered frames [firstFrame, firstFrame + frameCount).
    [[nodiscard]] virtual Json GetRendererProfile(std::uint64_t /*firstFrame*/, std::uint64_t /*frameCount*/) const
    {
        return {{"available", false}};
    }
    // Main-view camera culling: "off", "linear" or "spatial".
    virtual bool SetRendererVisibilityMode(std::string_view /*mode*/, std::string& outError)
    {
        outError = "RendererUnavailable: no initialized renderer";
        return false;
    }
    // Automatic instancing of compatible draws (off: one draw per instance, for comparisons).
    virtual bool SetRendererInstancing(bool /*enabled*/, std::string& outError)
    {
        outError = "RendererUnavailable: no initialized renderer";
        return false;
    }
    // Persistent resolved materials (off: every record's materials resolved and built every frame, for comparisons).
    virtual bool SetRendererMaterialCache(bool /*enabled*/, std::string& outError)
    {
        outError = "RendererUnavailable: no initialized renderer";
        return false;
    }
    // Per-view shadow caster culling: "off", "linear" or "spatial".
    virtual bool SetRendererShadowCulling(std::string_view /*mode*/, std::string& outError)
    {
        outError = "RendererUnavailable: no initialized renderer";
        return false;
    }
    virtual bool PrepareEditorMutation(std::string_view, std::string& outError)
    {
        outError = "Editor mutation is unavailable for this host";
        return false;
    }
    virtual void CompleteEditorMutation(bool) {}
    virtual void AbortEditorMutation() {}

    // ── Play Mode control (editor host) ────────────────────────────────────

    virtual bool StartPlayMode(std::string& outError)
    {
        outError = "Play Mode control is unavailable for this host";
        return false;
    }
    virtual bool StartPlayModeFromHere(std::string& outError)
    {
        outError = "Play From Here is unavailable for this host";
        return false;
    }
    virtual bool StopPlayMode(std::string& outError)
    {
        outError = "Play Mode control is unavailable for this host";
        return false;
    }
    virtual bool TogglePause(std::string& outError)
    {
        outError = "Play Mode control is unavailable for this host";
        return false;
    }
    virtual bool StepFrames(std::uint32_t count, float fixedDt, std::string& outError)
    {
        outError = "Deterministic frame stepping is unavailable for this host";
        return false;
    }
    virtual bool SetRealtime(bool, std::string& outError)
    {
        outError = "Realtime control is unavailable for this host";
        return false;
    }

    // ── Input injection (play mode) ────────────────────────────────────────

    virtual bool SetActionOverride(std::string_view action, float value,
                                   std::string& outError)
    {
        outError = "Input injection is unavailable for this host";
        return false;
    }
    virtual bool SetAxisOverride(std::string_view axis, float value,
                                 std::string& outError)
    {
        outError = "Input injection is unavailable for this host";
        return false;
    }
    virtual bool AddMouseDelta(double x, double y, std::string& outError)
    {
        outError = "Input injection is unavailable for this host";
        return false;
    }
    virtual bool ClearInputOverrides(std::string& outError)
    {
        outError = "Input injection is unavailable for this host";
        return false;
    }

    // ── Content-authoring services (editor host) ──────────────────────────
    //
    // Narrow accessors around existing engine/editor content subsystems. They
    // default to nullptr so runtime hosts and test backends compile unchanged;
    // content-authoring tools that require a missing service return a
    // structured ToolUnavailable error rather than duplicating the subsystem.

    virtual Hephaestus::AssetManager* Assets() noexcept { return nullptr; }
    virtual Hephaestus::AssetReferenceIndex* AssetReferences() noexcept { return nullptr; }
    virtual Hephaestus::AssetOperationService* AssetOperations() noexcept { return nullptr; }
    virtual IAssetImportService* AssetImport() noexcept { return nullptr; }
    virtual AssetDatabase* ImportDatabase() noexcept { return nullptr; }
    virtual AudioEngine* Audio() noexcept { return nullptr; }
    /** Construction shapes of the active scene; evaluated on demand by construction tools. */
    virtual Hephaestus::Construction::ConstructionSystem* Construction() noexcept { return nullptr; }
    /** Lines drawn over the level in the editor, such as a playtest heatmap; empty clears them. */
    virtual bool SetLevelOverlay(std::vector<EditorDebugLine>) { return false; }

    /** Refresh editor views after an asset file operation. */
    virtual void NotifyAssetChanged() {}

    /** After a pack was reimported in place: rebuild placed copies of its prefabs and reload its models. */
    virtual void ApplyReimportedPack(const std::vector<std::string>& prefabs, const std::vector<std::string>& models)
    {
        (void)prefabs;
        (void)models;
        NotifyAssetChanged();
    }

    /**
     * @brief Ask the host script runtime to force-reload scripts.
     *
     * Returns false (with a message) when the host has no live script runtime,
     * for example while the editor is not in Play Mode.
     */
    virtual bool RequestScriptReload(std::string& outError)
    {
        outError = "Script reload is unavailable for this host";
        return false;
    }

    // ── Runtime UI observation (play / packaged runtime) ──────────────────
    //
    // Hosts fill these from the live UISystem. Automation code does not see
    // UISystem. outError uses a stable reason token: unavailable, not_found,
    // ambiguous, not_hittable, no_bounds.

    struct UIBounds {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
    };

    struct UINode {
        std::string id;
        std::string type;
        std::string text;
        std::string screen;
        bool visible = false;
        bool enabled = false;
        bool interactable = false;
        UIBounds bounds;
        std::vector<UINode> children;
    };

    struct UIScreenNode {
        std::string name;
        bool active = false;
        bool visible = false;
        std::vector<UINode> children;
    };

    struct UISelector {
        std::string id;
        std::string type;
        std::string text;
        std::string screen;
    };

    virtual bool CopyRuntimeUI(std::vector<UIScreenNode>& out, std::string& outError)
    {
        out.clear();
        outError = "unavailable";
        return false;
    }

    virtual bool ResolveRuntimeUI(const UISelector&, UINode& out, std::string& outError)
    {
        out = {};
        outError = "unavailable";
        return false;
    }

    /**
     * Queue one synthetic press+release into the live UIContext.
     * outClickToken identifies only those events so a timeout can drop them
     * without touching player input (tag 0).
     */
    virtual bool QueueRuntimeUIClick(const UISelector&, UIBounds& outBounds, float& outX, float& outY,
                                    std::uint64_t& outSerial, std::uint64_t& outClickToken,
                                    std::string& outId, std::string& outScreen, std::string& outError)
    {
        outBounds = {};
        outX = 0.0f;
        outY = 0.0f;
        outSerial = 0;
        outClickToken = 0;
        outId.clear();
        outScreen.clear();
        outError = "unavailable";
        return false;
    }

    /** Drop queued synthetic events for this click token. Token 0 is a no-op. */
    virtual void CancelRuntimeUIClick(std::uint64_t) {}

    [[nodiscard]] virtual std::uint64_t RuntimeUIUpdateSerial() const { return 0; }

    // ── Runtime physics observation (read-only) ────────────────────────────
    //
    // Snapshots are published only after every field was read from a live body.
    // Hosts skip unreadable bodies in lists and return "no_body" or "unreadable"
    // from the single-body queries. They do not fill defaults for a failed read.

    struct PhysicsVec3 {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    struct PhysicsQuat {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        float w = 1.0f;
    };

    struct PhysicsBodySnapshot {
        entt::entity entity = entt::null;
        bool entityValid = false;
        std::string motionType;
        bool active = false;
        bool sleeping = false;
        bool sensor = false;
        PhysicsVec3 position;
        PhysicsQuat rotation;
        PhysicsVec3 linearVelocity;
        PhysicsVec3 angularVelocity;
        std::uint32_t debugBodyIndex = 0;
        bool hasCharacterController = false;
        std::string groundState;
        PhysicsVec3 groundNormal{0.0f, 1.0f, 0.0f};
        PhysicsVec3 groundVelocity{};
        entt::entity supportingEntity = entt::null;
        bool supportingEntityValid = false;
        float planarSpeed = 0.0f;
        float verticalSpeed = 0.0f;
        bool crouched = false;
        bool standBlocked = false;
        bool onSteepSlope = false;
    };

    struct PhysicsRaycastResult {
        bool hit = false;
        entt::entity entity = entt::null;
        bool entityValid = false;
        PhysicsVec3 point;
        PhysicsVec3 normal;
        float distance = 0.0f;
    };

    virtual bool PhysicsRaycast(const PhysicsVec3&, const PhysicsVec3&, float, entt::entity,
                                PhysicsRaycastResult& out, std::string& outError,
                                const std::string* layerName = nullptr)
    {
        (void)layerName;
        out = {};
        outError = "unavailable";
        return false;
    }

    virtual bool ListPhysicsBodies(std::vector<PhysicsBodySnapshot>& out, std::string& outError)
    {
        out.clear();
        outError = "unavailable";
        return false;
    }

    virtual bool GetPhysicsBody(entt::entity, PhysicsBodySnapshot& out, std::string& outError)
    {
        out = {};
        outError = "unavailable";
        return false;
    }

    virtual bool GetCharacterState(entt::entity, PhysicsBodySnapshot& pose, bool& grounded,
                                   std::string& outError)
    {
        pose = {};
        grounded = false;
        outError = "unavailable";
        return false;
    }

    // ── Editor build and CTest (editor host) ──────────────────────────────
    //
    // Automation code does not link the build system or spawn processes.
    // The editor host runs BuildService and ctest. outError tokens:
    // unavailable, no_project, dirty, busy, not_found.

    struct BuildProblem {
        std::string severity;
        std::string code;
        std::string message;
        std::string detail;
        std::string assetPath;
    };

    struct BuildRequestSpec {
        std::string action;
        std::string configuration;
        std::string startupScene;
        std::string outputRoot;
        bool enableRuntimeAutomation = false;
    };

    struct BuildStatus {
        std::string state = "idle";
        std::string action;
        std::string configuration;
        std::string outputPath;
        std::string executablePath;
        std::uint64_t packageBytes = 0;
        std::vector<BuildProblem> problems;
        std::vector<std::string> logSummary;
    };

    struct TestRunStatus {
        std::string state = "idle";
        std::string name;
        std::string configuration;
        int exitCode = 0;
        std::string output;
    };

    virtual bool StartBuild(const BuildRequestSpec&, std::string& outError)
    {
        outError = "unavailable";
        return false;
    }
    virtual BuildStatus GetBuildStatus() { return {}; }

    virtual bool ListTests(const std::string&, std::vector<std::string>& out, std::string& outError)
    {
        out.clear();
        outError = "unavailable";
        return false;
    }
    virtual bool StartTest(const std::string&, const std::string&, std::string& outError)
    {
        outError = "unavailable";
        return false;
    }
    virtual TestRunStatus GetTestStatus() { return {}; }
};

} // namespace Hephaestus::Automation

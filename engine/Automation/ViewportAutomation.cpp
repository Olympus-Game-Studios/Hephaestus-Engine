#include "ViewportAutomation.h"
#include "AutomationService.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../extern/glfw/deps/stb_image_write.h"

#include <cmath>
#include <filesystem>
#include <limits>
#include <stdexcept>

namespace Hephaestus::Automation {
namespace {
void Add(AutomationService& service, std::string name, Json schema, ToolHandler handler)
{
    ToolDefinition tool;
    tool.name = std::move(name);
    tool.description = "Inspect or control the editor viewport.";
    tool.inputSchema = std::move(schema);
    tool.hostMask = HostMask::Editor;
    // Play Mode may drive its own runtime camera. Do not advertise editor-camera
    // controls as control of the rendered camera during that mode.
    if (tool.name == "viewport.set_camera" || tool.name == "viewport.focus_entity" ||
        tool.name == "viewport.focus_selection" || tool.name == "viewport.get_camera" ||
        tool.name == "viewport.pilot")
        tool.playRequirement = PlayRequirement::EditorOnly;
    tool.handler = std::move(handler);
    std::string error;
    if (!service.Registry().Register(std::move(tool), error)) throw std::runtime_error(error);
}
bool Available(ToolContext& context) { return context.Backend().GetViewportState().value("available", false); }
ToolResult Unavailable() { return ToolResult::Failure(ErrorCode::ToolUnavailable, "ViewportUnavailable: viewport is not ready"); }
class CaptureOperation final : public DeferredOperation {
public:
    explicit CaptureOperation(std::string prefix) : m_Prefix(std::move(prefix)) {}

    std::optional<ToolResult> Poll(ToolContext& ctx) override
    {
        if (firstFrame == 0) firstFrame = ctx.FrameIndex();
        AutomationBackend::ViewportPixels pixels;
        std::string error;
        if (!ctx.Backend().PollViewportCapture(pixels, error)) {
            if (ctx.FrameIndex() - firstFrame <= 300) return std::nullopt;
            ctx.Backend().CancelViewportCapture();
            return ToolResult::Failure(ErrorCode::ToolUnavailable,
                                       "NoRenderedFrame: capture did not complete within 300 editor ticks");
        }
        if (!error.empty()) return ToolResult::Failure(ErrorCode::ToolUnavailable, std::move(error));
        if (!pixels.width || !pixels.height ||
            pixels.rgba.size() != static_cast<size_t>(pixels.width) * pixels.height * 4)
            return ToolResult::Failure(ErrorCode::InternalError, "Invalid completed framebuffer dimensions");
        const Json project = ctx.Backend().GetProjectInfo();
        if (!project.contains("rootDir") || !project["rootDir"].is_string() ||
            project["rootDir"].get<std::string>().empty())
            return ToolResult::Failure(ErrorCode::ToolUnavailable, "An open project is required for captures");
        namespace fs = std::filesystem;
        const fs::path root = fs::u8path(project["rootDir"].get<std::string>());
        const fs::path relative = fs::path(".hephaestus") / "automation" / "captures" /
            (m_Prefix + "-" + std::to_string(pixels.frame) + "-" + std::to_string(ctx.FrameIndex()) + ".png");
        std::error_code ec;
        fs::create_directories(root / relative.parent_path(), ec);
        if (ec) return ToolResult::Failure(ErrorCode::ToolUnavailable, "Cannot create capture directory: " + ec.message());
        const fs::path absolute = root / relative;
        if (!stbi_write_png(absolute.string().c_str(), static_cast<int>(pixels.width),
                            static_cast<int>(pixels.height), 4, pixels.rgba.data(),
                            static_cast<int>(pixels.width * 4)))
            return ToolResult::Failure(ErrorCode::ToolUnavailable, "Failed to encode viewport PNG");
        return ToolResult::Success({{"width", pixels.width}, {"height", pixels.height},
                                    {"format", "png"}, {"path", relative.generic_string()},
                                    {"frame", pixels.frame}});
    }
private:
    std::string m_Prefix;
    std::uint64_t firstFrame = 0;
};
}
void RegisterViewportAutomation(AutomationService& service)
{
    const Json empty = {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}};
    Add(service, "viewport.get_state", empty, [](ToolContext& ctx, const Json&) -> ToolOutcome {
        Json state = ctx.Backend().GetViewportState();
        state["selectedEntityCount"] = ctx.Backend().GetSelection().size();
        if (state.value("available", false) && ctx.Backend().GetPlayState() == PlayState::Editor)
            state["camera"] = ctx.Backend().GetViewportCamera();
        return ToolResult::Success(std::move(state));
    });
    Add(service, "viewport.get_camera", empty, [](ToolContext& ctx, const Json&) -> ToolOutcome {
        if (!Available(ctx)) return Unavailable();
        return ToolResult::Success(ctx.Backend().GetViewportCamera());
    });
    Add(service, "viewport.set_camera", {{"type", "object"}, {"properties", {
        {"position", {{"type", "array"}, {"minItems", 3}, {"maxItems", 3}}},
        {"yawDeg", {{"type", "number"}}}, {"pitchDeg", {{"type", "number"}}},
        {"fovDeg", {{"type", "number"}}},
        {"projection", {{"type", "string"}, {"enum", Json::array({"perspective", "orthographic"})}}},
        {"orthoHalfExtent", {{"type", "number"}}}}}, {"additionalProperties", false}},
        [](ToolContext& ctx, const Json& args) -> ToolOutcome {
            if (!Available(ctx)) return Unavailable();
            if (args.contains("position")) {
                const Json& pos = args["position"];
                if (!pos.is_array() || pos.size() != 3) return ToolResult::Failure(ErrorCode::InvalidArguments, "position must be three finite numbers");
                for (const auto& coordinate : pos)
                    if (!coordinate.is_number() || !std::isfinite(coordinate.get<double>()) ||
                        std::abs(coordinate.get<double>()) > std::numeric_limits<float>::max())
                        return ToolResult::Failure(ErrorCode::InvalidArguments, "position must be finite");
            }
            for (const char* key : {"yawDeg", "pitchDeg", "fovDeg"})
                if (args.contains(key) && (!args[key].is_number() || !std::isfinite(args[key].get<double>())))
                    return ToolResult::Failure(ErrorCode::InvalidArguments, std::string(key) + " must be finite");
            if ((args.contains("fovDeg") && (args["fovDeg"].get<double>() <= 1 || args["fovDeg"].get<double>() >= 179)) ||
                (args.contains("pitchDeg") && std::abs(args["pitchDeg"].get<double>()) > 89) ||
                (args.contains("yawDeg") && std::abs(args["yawDeg"].get<double>()) > 360))
                return ToolResult::Failure(ErrorCode::InvalidArguments, "FOV or orientation is outside the camera range");
            if (args.contains("projection") && (!args["projection"].is_string() ||
                (args["projection"] != "perspective" && args["projection"] != "orthographic")))
                return ToolResult::Failure(ErrorCode::InvalidArguments, "projection must be perspective or orthographic");
            if (args.contains("orthoHalfExtent") && (!args["orthoHalfExtent"].is_number() ||
                !(args["orthoHalfExtent"].get<double>() >= 0.05 && args["orthoHalfExtent"].get<double>() <= 5000.0)))
                return ToolResult::Failure(ErrorCode::InvalidArguments, "orthoHalfExtent must be between 0.05 and 5000");
            std::string error;
            if (!ctx.Backend().SetViewportCamera(args, error)) return ToolResult::Failure(ErrorCode::ToolUnavailable, std::move(error));
            return ToolResult::Success(ctx.Backend().GetViewportCamera());
        });
    Add(service, "viewport.focus_entity", {{"type", "object"}, {"properties", {{"entity", {{"type", "string"}}}}},
        {"required", Json::array({"entity"})}, {"additionalProperties", false}},
        [](ToolContext& ctx, const Json& args) -> ToolOutcome {
            if (!Available(ctx)) return Unavailable();
            Scene* scene = ctx.Backend().ActiveScene().scene;
            if (!scene) return ToolResult::Failure(ErrorCode::NoActiveScene, "No active scene");
            if (!args.contains("entity") || !args["entity"].is_string()) return ToolResult::Failure(ErrorCode::InvalidArguments, "entity must be an EntityRef");
            const auto entity = ctx.Entities().Resolve(EntityRef{args["entity"].get<std::string>()}, scene);
            if (!entity.IsResolved()) return ToolResult::Failure(ErrorCode::EntityRefExpired, "Entity reference is unknown, stale, or destroyed");
            std::string error;
            if (!ctx.Backend().FocusEntities({entity.handle}, error)) return ToolResult::Failure(ErrorCode::ToolUnavailable, std::move(error));
            return ToolResult::Success(ctx.Backend().GetViewportCamera());
        });
    Add(service, "viewport.pilot", {{"type", "object"}, {"properties", {{"entity", {{"type", "string"}}}}},
        {"additionalProperties", false}},
        [](ToolContext& ctx, const Json& args) -> ToolOutcome {
            if (!Available(ctx)) return Unavailable();
            Scene* scene = ctx.Backend().ActiveScene().scene;
            if (!scene) return ToolResult::Failure(ErrorCode::NoActiveScene, "No active scene");
            entt::entity camera = entt::null;
            if (args.contains("entity")) {
                if (!args["entity"].is_string()) return ToolResult::Failure(ErrorCode::InvalidArguments, "entity must be an EntityRef");
                const auto entity = ctx.Entities().Resolve(EntityRef{args["entity"].get<std::string>()}, scene);
                if (!entity.IsResolved()) return ToolResult::Failure(ErrorCode::EntityRefExpired, "Entity reference is unknown, stale, or destroyed");
                camera = entity.handle;
            }
            std::string error;
            if (!ctx.Backend().PilotCamera(camera, error)) return ToolResult::Failure(ErrorCode::ToolUnavailable, std::move(error));
            return ToolResult::Success(ctx.Backend().GetViewportCamera());
        });
    Add(service, "viewport.focus_selection", empty, [](ToolContext& ctx, const Json&) -> ToolOutcome {
        if (!Available(ctx)) return Unavailable();
        const auto selected = ctx.Backend().GetSelection();
        if (selected.empty()) return ToolResult::Failure(ErrorCode::InvalidArguments, "Select at least one entity before framing the selection");
        std::string error;
        if (!ctx.Backend().FocusEntities(selected, error)) return ToolResult::Failure(ErrorCode::ToolUnavailable, std::move(error));
        return ToolResult::Success(ctx.Backend().GetViewportCamera());
    });
    Add(service, "viewport.capture", empty, [](ToolContext& ctx, const Json&) -> ToolOutcome {
        if (!Available(ctx)) return Unavailable();
        std::string error;
        if (!ctx.Backend().RequestViewportCapture(error))
            return ToolResult::Failure(ErrorCode::ToolUnavailable, std::move(error));
        return std::make_unique<CaptureOperation>("viewport");
    });
}

void RegisterRuntimeCapture(AutomationService& service)
{
    const Json empty = {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}};
    ToolDefinition tool;
    tool.name = "runtime.capture";
    tool.description = "Capture the current rendered frame as a PNG during Play Mode or in the packaged runtime.";
    tool.inputSchema = empty;
    tool.hostMask = HostMask::Editor | HostMask::Runtime;
    tool.playRequirement = PlayRequirement::PlayModeActive;
    tool.mutatesProject = false;
    tool.handler = [](ToolContext& context, const Json&) -> ToolOutcome {
        std::string error;
        if (!context.Backend().RequestViewportCapture(error)) {
            return ToolResult::Failure(ErrorCode::ToolUnavailable, std::move(error));
        }
        return std::make_unique<CaptureOperation>("runtime");
    };
    std::string error;
    if (!service.Registry().Register(std::move(tool), error)) throw std::runtime_error(error);
}

namespace {
// GPU timestamps for a frame are read when its swapchain image is reused, a few frames after it renders.
constexpr std::uint64_t kGpuResultLatencyFrames = 4;
// The MCP request deadline is 30 seconds; keep a profile well inside it at 60 frames per second.
constexpr std::uint64_t kMaxProfileFrames = 1200;
constexpr std::uint64_t kProfileHistoryFrames = 4096; // FrameSampleHistory::kCapacity
constexpr std::uint64_t kMaxWarmupFrames = 600;

class ProfileOperation final : public DeferredOperation {
public:
    /// first: summarize from that already-rendered frame (still in the frame history) instead of after warmup, so a
    /// change made between two calls is inside the summary.
    ProfileOperation(std::uint64_t warmup, std::uint64_t frames, std::uint64_t first = 0)
        : m_Warmup(warmup), m_Frames(frames), m_First(first) {}

    std::optional<ToolResult> Poll(ToolContext& ctx) override
    {
        const std::uint64_t rendered = ctx.Backend().RenderedFrameCount();
        if (!m_Started) {
            if (m_First == 0) m_First = rendered + m_Warmup + 1;
            m_Started = true;
            m_LastProgress = rendered;
            m_StalledTicks = 0;
        }
        if (rendered >= m_First + m_Frames - 1 + kGpuResultLatencyFrames) {
            Json summary = ctx.Backend().GetRendererProfile(m_First, m_Frames);
            summary["warmupFrames"] = m_Warmup;
            return ToolResult::Success(std::move(summary));
        }
        if (rendered != m_LastProgress) {
            m_LastProgress = rendered;
            m_StalledTicks = 0;
        } else if (++m_StalledTicks > 300) {
            return ToolResult::Failure(ErrorCode::ToolUnavailable,
                                       "NoRenderedFrame: no frame rendered within 300 ticks");
        }
        return std::nullopt;
    }

private:
    std::uint64_t m_Warmup;
    std::uint64_t m_Frames;
    std::uint64_t m_First = 0;
    bool m_Started = false;
    std::uint64_t m_LastProgress = 0;
    std::uint64_t m_StalledTicks = 0;
};

bool ReadFrameCount(const Json& args, const char* key, std::uint64_t fallback, std::uint64_t min,
                    std::uint64_t max, std::uint64_t& out)
{
    if (!args.contains(key)) {
        out = fallback;
        return true;
    }
    if (!args[key].is_number_integer() || args[key].get<std::int64_t>() < static_cast<std::int64_t>(min) ||
        args[key].get<std::int64_t>() > static_cast<std::int64_t>(max))
        return false;
    out = args[key].get<std::uint64_t>();
    return true;
}
} // namespace

void RegisterRendererDiagnostics(AutomationService& service)
{
    auto add = [&](std::string name, std::string description, Json schema, ToolHandler handler) {
        ToolDefinition tool;
        tool.name = std::move(name);
        tool.description = std::move(description);
        tool.inputSchema = std::move(schema);
        tool.hostMask = HostMask::Editor | HostMask::Runtime;
        tool.mutatesProject = false;
        tool.handler = std::move(handler);
        std::string error;
        if (!service.Registry().Register(std::move(tool), error)) throw std::runtime_error(error);
    };
    add("renderer.get_stats",
        "Report the GPU, its supported and enabled Vulkan capabilities, renderer memory, the latest frame's CPU and "
        "GPU timings and cumulative pipeline, texture and mesh costs. detailed also lists every extension and splits "
        "allocations into textures and buffers.",
        {{"type", "object"},
         {"properties", {{"detailed", {{"type", "boolean"}}}}},
         {"additionalProperties", false}},
        [](ToolContext& ctx, const Json& args) -> ToolOutcome {
            if (args.contains("detailed") && !args["detailed"].is_boolean())
                return ToolResult::Failure(ErrorCode::InvalidArguments, "detailed must be a boolean");
            Json state = ctx.Backend().GetRendererDiagnostics(args.value("detailed", false));
            if (!state.value("available", false))
                return ToolResult::Failure(ErrorCode::ToolUnavailable, "RendererUnavailable: no initialized renderer");
            return ToolResult::Success(std::move(state));
        });
    add("renderer.profile",
        "Wait for warmupFrames, then summarize the next frames rendered: CPU phase and GPU pass time percentiles, "
        "draw and dispatch counts and peak VMA memory. firstFrame (a renderer.state renderedFrames value + 1, still "
        "in the frame history) summarizes from that frame instead, to include frames since an earlier call.",
        {{"type", "object"},
         {"properties",
          {{"frames", {{"type", "integer"}, {"minimum", 1}, {"maximum", kMaxProfileFrames}}},
           {"warmupFrames", {{"type", "integer"}, {"minimum", 0}, {"maximum", kMaxWarmupFrames}}},
           {"firstFrame", {{"type", "integer"}, {"minimum", 1}}}}},
         {"additionalProperties", false}},
        [](ToolContext& ctx, const Json& args) -> ToolOutcome {
            std::uint64_t frames = 0;
            std::uint64_t warmup = 0;
            if (!ReadFrameCount(args, "frames", 300, 1, kMaxProfileFrames, frames) ||
                !ReadFrameCount(args, "warmupFrames", 0, 0, kMaxWarmupFrames, warmup))
                return ToolResult::Failure(ErrorCode::InvalidArguments,
                                           "frames must be 1-1200 and warmupFrames 0-600");
            if (!ctx.Backend().GetRendererDiagnostics(false).value("available", false))
                return ToolResult::Failure(ErrorCode::ToolUnavailable, "RendererUnavailable: no initialized renderer");
            std::uint64_t first = 0;
            if (args.contains("firstFrame")) {
                const std::uint64_t rendered = ctx.Backend().RenderedFrameCount();
                const Json& value = args["firstFrame"];
                if (!value.is_number_integer() || value.get<std::int64_t>() < 1 ||
                    std::uint64_t(value.get<std::int64_t>()) > rendered + 1 ||
                    std::uint64_t(value.get<std::int64_t>()) + kProfileHistoryFrames <= rendered + frames)
                    return ToolResult::Failure(ErrorCode::InvalidArguments,
                                               "firstFrame must be a rendered frame still in the frame history");
                first = std::uint64_t(value.get<std::int64_t>());
            }
            return std::make_unique<ProfileOperation>(warmup, frames, first);
        });
    add("renderer.set_visibility",
        "Set main-view camera culling: spatial (default), linear (every record's bounds tested, the reference) or off "
        "(every eligible object drawn), to compare the same scene and camera. Shadows, probes, reflections and ray "
        "tracing never use camera culling.",
        {{"type", "object"},
         {"properties", {{"mode", {{"type", "string"}, {"enum", {"off", "linear", "spatial"}}}}}},
         {"required", {"mode"}},
         {"additionalProperties", false}},
        [](ToolContext& ctx, const Json& args) -> ToolOutcome {
            if (!args.contains("mode") || !args["mode"].is_string())
                return ToolResult::Failure(ErrorCode::InvalidArguments, "mode must be off, linear or spatial");
            const std::string mode = args["mode"].get<std::string>();
            std::string error;
            if (!ctx.Backend().SetRendererVisibilityMode(mode, error))
                return ToolResult::Failure(error.rfind("RendererUnavailable", 0) == 0 ? ErrorCode::ToolUnavailable
                                                                                   : ErrorCode::InvalidArguments,
                                           error);
            return ToolResult::Success({{"mode", mode}});
        });
    add("renderer.set_instancing",
        "Turn automatic instancing on (default) or off. Off issues one draw per instance from the same instance rows, "
        "order and shaders, so images must match exactly; use it to compare draw counts and CPU cost.",
        {{"type", "object"},
         {"properties", {{"enabled", {{"type", "boolean"}}}}},
         {"required", {"enabled"}},
         {"additionalProperties", false}},
        [](ToolContext& ctx, const Json& args) -> ToolOutcome {
            if (!args.contains("enabled") || !args["enabled"].is_boolean())
                return ToolResult::Failure(ErrorCode::InvalidArguments, "enabled must be true or false");
            const bool enabled = args["enabled"].get<bool>();
            std::string error;
            if (!ctx.Backend().SetRendererInstancing(enabled, error))
                return ToolResult::Failure(ErrorCode::ToolUnavailable, error);
            return ToolResult::Success({{"enabled", enabled}});
        });
    add("renderer.set_material_cache",
        "Turn the persistent material cache on (default) or off. Off resolves every object's materials and rebuilds "
        "their data every frame, as before the material registry; images must match exactly. Use it to compare "
        "material resolution cost.",
        {{"type", "object"},
         {"properties", {{"enabled", {{"type", "boolean"}}}}},
         {"required", {"enabled"}},
         {"additionalProperties", false}},
        [](ToolContext& ctx, const Json& args) -> ToolOutcome {
            if (!args.contains("enabled") || !args["enabled"].is_boolean())
                return ToolResult::Failure(ErrorCode::InvalidArguments, "enabled must be true or false");
            const bool enabled = args["enabled"].get<bool>();
            std::string error;
            if (!ctx.Backend().SetRendererMaterialCache(enabled, error))
                return ToolResult::Failure(ErrorCode::ToolUnavailable, error);
            return ToolResult::Success({{"enabled", enabled}});
        });
    add("renderer.set_shadow_culling",
        "Set per-view shadow caster culling: spatial (default), linear (every record's bounds tested, the reference) "
        "or off (every caster in every cascade, every caster within a local light's range, as before culling). "
        "Independent of renderer.set_visibility and renderer.set_instancing; shadow maps must match exactly.",
        {{"type", "object"},
         {"properties", {{"mode", {{"type", "string"}, {"enum", {"off", "linear", "spatial"}}}}}},
         {"required", {"mode"}},
         {"additionalProperties", false}},
        [](ToolContext& ctx, const Json& args) -> ToolOutcome {
            if (!args.contains("mode") || !args["mode"].is_string())
                return ToolResult::Failure(ErrorCode::InvalidArguments, "mode must be off, linear or spatial");
            const std::string mode = args["mode"].get<std::string>();
            std::string error;
            if (!ctx.Backend().SetRendererShadowCulling(mode, error))
                return ToolResult::Failure(error.rfind("RendererUnavailable", 0) == 0 ? ErrorCode::ToolUnavailable
                                                                                   : ErrorCode::InvalidArguments,
                                           error);
            return ToolResult::Success({{"mode", mode}});
        });
}

void RegisterRenderStats(AutomationService& service)
{
    ToolDefinition tool;
    tool.name = "render.stats";
    tool.description = "Last rendered frame's statistics: frame interval, CPU wait and render time, GPU time per stage, "
                       "draw calls, triangles, culled meshes, meshes drawn at automatic levels and the triangles they "
                       "saved, lights, shadow tiles, GPU memory, quality tier and upscaler.";
    tool.inputSchema = {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}};
    tool.hostMask = HostMask::Editor | HostMask::Runtime;
    tool.mutatesProject = false;
    tool.handler = [](ToolContext& context, const Json&) -> ToolOutcome {
        Json stats = context.Backend().GetRenderStats();
        if (stats.empty()) return ToolResult::Failure(ErrorCode::ToolUnavailable, "No renderer is running");
        return ToolResult::Success(std::move(stats));
    };
    std::string error;
    if (!service.Registry().Register(std::move(tool), error)) throw std::runtime_error(error);
}
} // namespace Hephaestus::Automation

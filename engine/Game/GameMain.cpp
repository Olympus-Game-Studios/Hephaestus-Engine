/**
 * GameMain.cpp
 * 
 * Standalone game runtime entrypoint for Hephaestus Engine.
 * This is a minimal, editor-free runtime that only initializes what's needed
 * to run a packaged game:
 * - Window and platform
 * - Vulkan renderer
 * - Input handling
 * - Asset loading
 * - Lua scripting (if enabled)
 * - Physics
 * - Scene loading and game loop
 * 
 * This does NOT include:
 * - ImGui/Editor UI
 * - Ultralight HTML UI (editor-only by default)
 * - Asset browser, inspector, outliner
 * - Material editor
 * - Project manager
 * 
 * Build target: HephaestusGame.exe
 */

#include <GLFW/glfw3.h>
#include "../Assets/NativeAssets.h"
#include "../Assets/AssetTypes.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <entt/entt.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <vulkan/vulkan.h>

#include "Gfx/Screenshots.h"
#include "AppConfig.h"
#include "Core/RuntimeBootstrap.h"
#include "../Input/GlfwGamepad.h"
#include "../Input/InputSystem.h"

#if HEPHAESTUS_RUNTIME_AUTOMATION
#include "PackagedAutomation.h"
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// Engine core
#include "../Gfx/VulkanBuffer.h"
#include "../Gfx/VulkanDevice.h"
#include "../Gfx/GpuMeshLibrary.h"
#include "../Render/Renderer.h"
#include "../Scene/SceneSync.h"
#include "../UI/HephaestusUI/Rendering/HUIOverlay.h"
#include <map>
#include "../Gfx/VulkanSwapchain.h"

// Physics
#include "../Physics/JoltPhysicsEngine.h"
#include "../Physics/PhysicsLayerConfig.h"
#include "../Physics/JoltPhysicsSystem.h"
#include "../Physics/CharacterMotor.h"
#include "../Physics/CharacterControllerSystem.h"
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>

// Windows headers can define macros that collide with Jolt symbols.
#ifdef RayCastResult
#undef RayCastResult
#endif

// Scene
#include "../Construction/ConstructionSystem.h"
#include "../Scene/Components.h"
#include "../Scene/Entity.h"
#include "../Scene/ActiveCameraSync.h"
#include "../Scene/Scene.h"
#include "../Scene/SceneLifecycleTrace.h"
#include "../Scene/SceneSerializer.h"
#include "../Scene/ScenePreparation.h"
#include "../Scene/PrefabOverrideSystem.h"
#include "../Animation/AnimationLibrary.h"
#include "../Scene/Transform.h"

// Scripting
#include "../Audio/AudioEngine.h"
#include "../Core/AppPaths.h"
#include "../Core/SimulationStep.h"
#if HEPHAESTUS_GAME_SCRIPTING
#include "../Scripting/LuaScriptEngine.h"
#include "../Scripting/PluginScriptHost.h"
#include "../Scripting/ScriptLanguageRegistry.h"
#include "../Scripting/ScriptPhysicsBindings.h"
#endif
#include "../Scripting/ScriptEngine.h"

// Runtime UI
#include "../Animation/Timeline.h"
#include "../UI/HephaestusUI/CinematicOverlay.h"
#include "../UI/HephaestusUI/GraphicsSettingsMenu.h"
#include "../UI/HephaestusUI/UIContext.h"
#include "../UI/HephaestusUI/UIRenderer.h"
#include "../UI/HephaestusUI/UISystem.h"

// Assets
#include "../Assets/AssetPathPolicy.h"
#include "../Assets/MeshAsset.h"
#include "../Plugins/PluginContent.h"
#include "../Assets/ModelImporter.h"
#include "../Assets/MeshLod.h"
#include "../Assets/MeshSettings.h"
#include "../Assets/DerivedDataCache.h"
#include "../Assets/DetailBake.h"
#include "../Assets/SkeletalModelImporter.h"
#include "../Gfx/BuiltinMeshes.h"
#include "../Gfx/FrameBenchmark.h"
#include "../Assets/CharacterRuntime.h"
#include "../Animation/CharacterPlayback.h"
#include "../Gfx/Vertex.h"

// stb_image is already included via ModelImporter or elsewhere
// Do not re-define STB_IMAGE_IMPLEMENTATION here

namespace fs = std::filesystem;
using namespace Hephaestus::Runtime;
namespace HUI = Hephaestus::HephaestusUI;

// Camera for Game Runtime
// ──────────────────────────────────────────────────────────────────────────────

struct GameCamera {
    Vec3 position = Vec3(0.0f, 2.0f, 5.0f);
    float yawDeg = -90.0f;
    float pitchDeg = 0.0f;
    float rollDeg = 0.0f;
    float fovDeg = 60.0f;
    float nearPlane = 0.1f;
    float farPlane = 1000.0f;

    Hephaestus::RenderCamera ToRenderCamera() const {
        Hephaestus::RenderCamera camera{};
        camera.positionX = position.x;
        camera.positionY = position.y;
        camera.positionZ = position.z;
        camera.yawDeg = yawDeg;
        camera.pitchDeg = pitchDeg;
        camera.rollDeg = rollDeg;
        camera.fovDeg = fovDeg;
        camera.nearPlane = nearPlane;
        camera.farPlane = farPlane;
        camera.projectionMode = Hephaestus::ProjectionMode::Perspective;
        return camera;
    }
};

// ──────────────────────────────────────────────────────────────────────────────
// Configuration
// ──────────────────────────────────────────────────────────────────────────────

struct GameConfig {
    std::string windowTitle = "Hephaestus Game";
    int windowWidth = 1280;
    int windowHeight = 720;
    bool fullscreen = false;
    bool vsync = true;
    std::string scenePath;
    std::string projectName;
    std::string inputProfile = "assets/input/Default.heinput";
    bool physicsEnabled = true;
    std::string renderer; // --renderer and --quality: this run only
    std::string quality;
    std::string upscaling;      // --upscaling: this run only (benchmarks), over the player's saved choice
    std::string upscaler;       // --upscaler: Engine, FSR1 or FSR3, this run only
    float lodError = -1.0f;     // --lod-error: the meshDetailError setting this run (0 = original geometry)
    bool noBatching = false;    // --no-batching: draw every mesh on its own (comparisons)
    // --capture <seconds> <png>, any number of times: a picture of the frame at that game time (comparisons)
    std::vector<std::pair<float, std::string>> captures;
    std::string exportDir;      // --export <dir>: every frame as a numbered PNG at a fixed frame rate (offline export)
    float exportFps = 30.0f;    // --export-fps
    float exportFrom = 0.0f;    // --export-from: frames before this game time are played but not written
    int exportSupersample = 1;  // --export-supersample: draw this many times larger and filter down
    bool cookMeshLods = false;  // --cook-mesh-lods [<shared cache>]: prepare every model's automatic levels, then quit
    std::string cookSharedCache;
    Hephaestus::FrameBenchmark::Options benchmark;  // csvPath set by --benchmark
#if HEPHAESTUS_RUNTIME_AUTOMATION
    bool automationEnabled = false;
    int automationPort = 0;
#endif
};

// ──────────────────────────────────────────────────────────────────────────────
// Globals
// ──────────────────────────────────────────────────────────────────────────────

static bool g_FramebufferResized = false;
static fs::path g_RuntimeRoot;
static fs::path g_ProjectRoot;   // Detected from scene file / .heproject
static fs::path g_ProjectAssets; // g_ProjectRoot / "assets"
static GameConfig g_Config;
static GameCamera* g_GameCameraPtr = nullptr; // For Lua camera binding
static Scene* g_GameScenePtr = nullptr;

static void ApplyActiveCameraView(const Hephaestus::ActiveCameraView& view, GameCamera& camera)
{
    constexpr float kRadToDeg = 180.0f / 3.14159265f;
    camera.position = view.position;
    camera.yawDeg = view.yawRadians * kRadToDeg;
    camera.pitchDeg = view.pitchRadians * kRadToDeg;
    camera.rollDeg = view.rollRadians * kRadToDeg;
    camera.fovDeg = view.fovDegrees;
    camera.nearPlane = view.nearPlane;
    camera.farPlane = view.farPlane;
}

static bool SyncGameCameraFromActiveComponent(GameCamera& camera)
{
    if (!g_GameScenePtr) {
        return false;
    }
    const std::optional<Hephaestus::ActiveCameraView> view =
        Hephaestus::TryReadActiveCameraView(*g_GameScenePtr);
    if (!view) {
        return false;
    }
    ApplyActiveCameraView(*view, camera);
    return true;
}
static double g_ScrollDeltaX = 0.0;
static double g_ScrollDeltaY = 0.0;

// ──────────────────────────────────────────────────────────────────────────────
// Callbacks
// ──────────────────────────────────────────────────────────────────────────────

static void FramebufferResizeCallback(GLFWwindow* /*window*/, int /*width*/, int /*height*/) {
    g_FramebufferResized = true;
}

static std::vector<uint32_t> g_TypedCodepoints;

static void CharCallback(GLFWwindow* /*window*/, unsigned int codepoint) {
    g_TypedCodepoints.push_back(codepoint);
}

static void ScrollCallback(GLFWwindow* /*window*/, double xoffset, double yoffset) {
    g_ScrollDeltaX += xoffset;
    g_ScrollDeltaY += yoffset;
}

static fs::path DetectProjectRoot(const fs::path& startPath) {
    std::error_code ec;

    // In an exported game the runtime root IS the project root.
    // Detect this by the presence of export_manifest.txt or game.ini next to
    // the executable and stop immediately — never walk outside the dist folder.
    if (fs::exists(g_RuntimeRoot / "export_manifest.txt", ec) ||
        fs::exists(g_RuntimeRoot / "game.ini", ec)) {
        return g_RuntimeRoot;
    }

    fs::path dir = startPath;
    if (fs::is_regular_file(dir, ec)) {
        dir = dir.parent_path();
    }
    for (int depth = 0; depth < 15 && !dir.empty(); ++depth) {
        for (const auto& entry : fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            if (entry.is_regular_file() && entry.path().extension() == ".heproject") {
                return dir;
            }
        }
        fs::path parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return {};
}

static void SetProjectRootFromScene(const fs::path& scenePath) {
    g_ProjectRoot = DetectProjectRoot(scenePath);
    if (!g_ProjectRoot.empty()) {
        g_ProjectAssets = (g_ProjectRoot / "assets").lexically_normal();
        HP_LOG(Info, "Detected project root: " + g_ProjectRoot.string());
        HP_LOG(Info, "Project assets dir: " + g_ProjectAssets.string());
    } else {
        HP_LOG(Warning, "Could not detect project root from scene path: " + scenePath.string());
    }
}

static std::string DiscoverDefaultScene() {
    fs::path scenesDir = g_RuntimeRoot / "assets" / "scenes";
    
    if (!fs::exists(scenesDir)) {
        HP_LOG(Warning, "No assets/scenes directory found");
        return "";
    }

    // Look for scene files
    for (const auto& entry : fs::directory_iterator(scenesDir)) {
        if (HasNativeExtension(entry.path(), ".hescene")) {
            HP_LOG(Info, "Auto-discovered scene: " + entry.path().string());
            return entry.path().string();
        }
    }

    HP_LOG(Warning, "No scene files found in assets/scenes/");
    return "";
}

static fs::path GameUserData() {
    return Hephaestus::UserDataFor(g_Config.projectName.empty() ? std::string("HephaestusGame") : g_Config.projectName);
}

// Test runs keep saves, settings, caches and logs out of the player's real folder. A shipped game never reads the
// variable; tests of one pass --user-data.
static const char* TestUserDataRoot() {
#if !HEPHAESTUS_RUNTIME_AUTOMATION
    std::error_code ec;
    if (fs::exists(Hephaestus::ResourceRootFor(Hephaestus::ExecutableDirectory()) / "game.ini", ec)) return nullptr;
#endif
    const char* root = std::getenv("HEPHAESTUS_USER_DATA_ROOT");
    return root && *root ? root : nullptr;
}

// Where an older engine kept the player's quality choice, imported once (ImportLegacyUserGraphics).
static fs::path LegacyUserGraphicsPath() {
    if (TestUserDataRoot()) {
        return GameUserData() / "graphics.ini"; // tests never read the player's own
    }
    std::string name = g_Config.projectName.empty() ? "HephaestusGame" : g_Config.projectName;
    for (char& c : name) {
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' ||
            c == '*') {
            c = '_';
        }
    }
#ifdef _WIN32
    const char* base = std::getenv("APPDATA");
    const fs::path dir = base ? fs::path(base) : g_RuntimeRoot;
#else
    const char* home = std::getenv("HOME");
    const fs::path dir = home ? fs::path(home) / ".config" : g_RuntimeRoot;
#endif
    return dir / name / "graphics.ini";
}

// Which renderer and quality this run uses (GraphicsSettings.h has the precedence). `session` outlives the selection
// and serves scripts. No renderer: selection.error is for the player.
static Hephaestus::GraphicsSelection SelectGraphics(const VulkanDevice& device, Hephaestus::GraphicsSession& session) {
    std::error_code ec;
    Hephaestus::GraphicsRequest& request = session.request;
    request.packaged = fs::exists(g_RuntimeRoot / "export_manifest.txt", ec) || fs::exists(g_RuntimeRoot / "game.ini", ec);
    const fs::path scenePath = g_RuntimeRoot / g_Config.scenePath; // an absolute scene path replaces the root
    const fs::path projectRoot = DetectProjectRoot(scenePath);
    Hephaestus::GraphicsSelection selection;
    if (!Hephaestus::LoadGraphicsConfig((projectRoot.empty() ? g_RuntimeRoot : projectRoot).string(), request.config,
                                        selection.error)) {
        return selection;
    }
    if (const fs::path userData = GameUserData(); !userData.empty()) {
        session.userPath = (userData / "Saved" / "Config" / "graphics.json").string();
        std::string damage;
        request.user = Hephaestus::LoadUserGraphicsSettings(session.userPath, damage);
        if (Hephaestus::ImportLegacyUserGraphics(session.userPath, LegacyUserGraphicsPath().string(), request.user, damage)) {
            HP_LOG(Info, "Graphics quality " + request.user.profile + " imported from the older graphics.ini");
        }
        if (!damage.empty()) HP_LOG(Warning, damage);
    }
    request.rendererOverride = g_Config.renderer;
    request.profileOverride = g_Config.quality;
    if (!g_Config.upscaling.empty()) {
        if (const auto* mode = Hephaestus::FindUpscalingMode(g_Config.upscaling)) {
            Hephaestus::SetUpscalingMode(request.settingOverrides, *mode);
        } else {
            HP_LOG(Warning, "--upscaling: unknown mode " + g_Config.upscaling);
        }
    }
    if (!g_Config.upscaler.empty()) {
        Hephaestus::Upscaler upscaler;
        if (Hephaestus::ParseUpscaler(g_Config.upscaler, upscaler)) {
            request.settingOverrides["upscaler"] = static_cast<uint32_t>(upscaler);
        } else {
            HP_LOG(Warning, "--upscaler: unknown upscaler " + g_Config.upscaler);
        }
    }
    if (g_Config.lodError >= 0.0f) request.settingOverrides["meshDetailError"] = g_Config.lodError;
    Hephaestus::AddEnvironmentOverrides(request);
    session.device = Hephaestus::DescribeDevice(device);
    request.device = &session.device;
    selection = Hephaestus::ResolveGraphics(request);
    session.profile = selection.profile;
    for (const std::string& message : selection.messages) HP_LOG(Warning, message);
    if (selection.renderer) {
        HP_LOG(Info, "Renderer: " + selection.renderer->name + " (" + selection.renderer->id + ", " +
                         Hephaestus::RendererChoiceName(selection.choice) + "), quality " + selection.profile + " on " +
                         session.device.name);
    }
    return selection;
}

// ──────────────────────────────────────────────────────────────────────────────
// Vulkan Debug Callback
// ──────────────────────────────────────────────────────────────────────────────

#ifdef _DEBUG
static VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT /*type*/,
    const VkDebugUtilsMessengerCallbackDataEXT* pData,
    void* /*userData*/) {
    
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        HP_LOG(Warning, std::string("[Vulkan] ") + (pData ? pData->pMessage : ""));
    }
    return VK_FALSE;
}
#endif

// ──────────────────────────────────────────────────────────────────────────────
// Command Line Parsing
// ──────────────────────────────────────────────────────────────────────────────

static bool ParseCommandLine(int argc, char* argv[], GameConfig& config) {
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        
        if (arg == "--scene" || arg == "-s") {
            if (i + 1 < argc) {
                config.scenePath = argv[++i];
            }
        } else if (arg == "--width" || arg == "-w") {
            if (i + 1 < argc) {
                config.windowWidth = std::stoi(argv[++i]);
            }
        } else if (arg == "--height" || arg == "-h") {
            if (i + 1 < argc) {
                config.windowHeight = std::stoi(argv[++i]);
            }
        } else if (arg == "--fullscreen" || arg == "-f") {
            config.fullscreen = true;
        } else if (arg == "--windowed") {
            config.fullscreen = false;
        } else if (arg == "--no-vsync") {
            config.vsync = false;
        } else if (arg == "--benchmark" && i + 1 < argc) {
            config.benchmark.csvPath = argv[++i];
        } else if (arg == "--benchmark-seconds" && i + 1 < argc) {
            config.benchmark.seconds = std::stod(argv[++i]);
        } else if (arg == "--benchmark-fixed-step" && i + 1 < argc) {
            config.benchmark.fixedStep = std::stof(argv[++i]);
        } else if (arg == "--upscaling" && i + 1 < argc) {
            config.upscaling = argv[++i];
        } else if (arg == "--upscaler" && i + 1 < argc) {
            config.upscaler = argv[++i];
        } else if (arg == "--lod-error" && i + 1 < argc) {
            config.lodError = std::stof(argv[++i]);
        } else if (arg == "--no-batching") {
            config.noBatching = true;
        } else if (arg == "--export" && i + 1 < argc) {
            config.exportDir = argv[++i];
        } else if (arg == "--export-fps" && i + 1 < argc) {
            config.exportFps = std::clamp(std::stof(argv[++i]), 1.0f, 240.0f);
        } else if (arg == "--export-from" && i + 1 < argc) {
            config.exportFrom = std::max(0.0f, std::stof(argv[++i]));
        } else if (arg == "--export-supersample" && i + 1 < argc) {
            config.exportSupersample = std::clamp(std::stoi(argv[++i]), 1, 4);
        } else if (arg == "--capture" && i + 2 < argc) {
            const float at = std::stof(argv[++i]);
            config.captures.emplace_back(at, argv[++i]);
        } else if (arg == "--cook-mesh-lods") {
            config.cookMeshLods = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') config.cookSharedCache = argv[++i];
        } else if (arg == "--title" || arg == "-t") {
            if (i + 1 < argc) {
                config.windowTitle = argv[++i];
            }
        } else if (arg == "--renderer") {
            if (i + 1 < argc) {
                config.renderer = argv[++i];
            }
        } else if (arg == "--quality") {
            if (i + 1 < argc) {
                config.quality = argv[++i];
            }
        } else if (arg == "--user-data") {
            ++i; // applied at the start of main
        } else if (arg == "--help") {
            std::cout << "Hephaestus Game Runtime\n";
            std::cout << "Usage: " << argv[0] << " [options]\n";
            std::cout << "Options:\n";
            std::cout << "  --scene, -s <path>     Scene file to load\n";
            std::cout << "  --width, -w <pixels>   Window width (default: 1280)\n";
            std::cout << "  --height, -h <pixels>  Window height (default: 720)\n";
            std::cout << "  --fullscreen, -f       Start in fullscreen mode\n";
            std::cout << "  --windowed             Start in windowed mode\n";
            std::cout << "  --title, -t <title>    Window title\n";
            std::cout << "  --renderer <id>        Renderer for this run (standard.fidelity, standard.performance)\n";
            std::cout << "  --quality <profile>    Quality profile for this run (low, medium, high, ultra, custom)\n";
            std::cout << "  --user-data <dir>      Keep saves, settings, caches and logs in <dir> instead of the player's folder\n";
            std::cout << "  --no-vsync             Present as fast as possible\n";
            std::cout << "  --benchmark <csv>      Record every frame to <csv>, then quit and write <csv>.summary.txt\n";
            std::cout << "  --benchmark-seconds <s>      Game time to record (default 30)\n";
            std::cout << "  --benchmark-fixed-step <s>   Advance the game <s> per frame instead of in real time\n";
            std::cout << "  --upscaling <mode>     Native, NativeAA, Quality, Balanced, Performance or Dynamic (this run only)\n";
            std::cout << "  --upscaler <name>      Engine, FSR1 or FSR3 (this run only; FSR3 falls back to Engine without its DLL)\n";
            std::cout << "  --lod-error <pixels>   Automatic decimation: largest error a coarser level may show (0 = original geometry)\n";
            std::cout << "  --capture <s> <png>    Save the frame shown at <s> seconds of game time as a PNG; may be repeated\n";
            std::cout << "  --export <dir>         Offline export: every frame as <dir>/frame_00000.png at --export-fps (default 30)\n";
            std::cout << "                         for --benchmark-seconds of game time; --export-supersample <n> draws n times\n";
            std::cout << "                         larger and filters each frame down to --width; --export-from <s> writes only the\n";
            std::cout << "                         frames from <s> seconds on, numbered as in the whole export\n";
            std::cout << "  --cook-mesh-lods [<dir>]  Build step: prepare every packaged model's automatic levels and quit;\n";
            std::cout << "                         <dir> is a project whose derived-data cache is reused and filled\n";
            std::cout << "  --help                 Show this help message\n";
            return false;
        }
    }
    return true;
}

// ──────────────────────────────────────────────────────────────────────────────
// Configuration File Loading
// ──────────────────────────────────────────────────────────────────────────────

static void LoadConfigFile(GameConfig& config) {
    fs::path configPath = g_RuntimeRoot / "game.ini";
    
    if (!fs::exists(configPath)) {
        HP_LOG(Debug, "No game.ini found, using defaults");
        return;
    }

    std::ifstream file(configPath);
    if (!file.is_open()) {
        HP_LOG(Warning, "Could not open game.ini");
        return;
    }

    std::string line;
    while (std::getline(file, line)) {
        // Skip comments and empty lines
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }

        auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }

        std::string key = line.substr(0, eq);
        std::string value = line.substr(eq + 1);

        // Trim whitespace
        auto trim = [](std::string& s) {
            s.erase(0, s.find_first_not_of(" \t\r\n"));
            s.erase(s.find_last_not_of(" \t\r\n") + 1);
        };
        trim(key);
        trim(value);

        if (key == "window_title") {
            config.windowTitle = value;
        } else if (key == "window_width") {
            config.windowWidth = std::stoi(value);
        } else if (key == "window_height") {
            config.windowHeight = std::stoi(value);
        } else if (key == "fullscreen") {
            config.fullscreen = (value == "true" || value == "1");
        } else if (key == "vsync") {
            config.vsync = (value == "true" || value == "1");
        } else if (key == "scene") {
            config.scenePath = value;
        } else if (key == "project_name") {
            config.projectName = value;
        } else if (key == "input_profile") {
            config.inputProfile = value;
        } else if (key == "physics_enabled") {
            config.physicsEnabled = (value == "true" || value == "1");
        }
#if HEPHAESTUS_RUNTIME_AUTOMATION
        else if (key == "enabled" && value == "true" || key == "enabled" && value == "1") {
            config.automationEnabled = true;
        } else if (key == "port") {
            config.automationPort = std::stoi(value);
        }
#endif
    }

    HP_LOG(Info, "Loaded configuration from game.ini");
}

// ──────────────────────────────────────────────────────────────────────────────
// Main Entry Point
// ──────────────────────────────────────────────────────────────────────────────

// The build's cook step: every model in the package gets its automatic levels (MeshLod) in the package's derived
// data, so players never build them. Levels already in the project's cache are reused, and new ones go back there.
static int CookMeshLods(const fs::path& contentRoot, const fs::path& sharedProject)
{
    DerivedDataCache package;
    std::error_code ec;
    fs::remove_all(contentRoot / ".hephaestus" / "ddc" / "meshlod", ec); // no levels of models that left the project
    fs::remove_all(contentRoot / ".hephaestus" / "ddc" / "detail", ec);
    package.SetRoot(contentRoot);
    DerivedDataCache shared;
    if (!sharedProject.empty()) shared.SetRoot(sharedProject);
    struct Model { std::string name; fs::path file; };
    std::vector<Model> models = {{"builtin://cube", {}}, {"builtin://plane", {}}, {"builtin://sphere", {}}};
    for (auto it = fs::recursive_directory_iterator(contentRoot, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory(ec) && (name == ".hephaestus" || name == "shaders")) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec) && ModelImporter::IsSupportedExtension(it->path()) &&
            (HasNativeExtension(it->path(), Hephaestus::NativeAssets::kMeshExtension) ||
             Hephaestus::NativeAssets::FindNativeAssetForSource(it->path()).empty())) { // a source's asset is cooked instead
            models.push_back({fs::relative(it->path(), contentRoot, ec).generic_string(), it->path()});
        }
    }
    int prepared = 0, reused = 0, failed = 0, detailed = 0;
    // Surface detail goes through the project's cache when there is one, then into the package.
    DerivedDataCache& detailCache = shared.HasRoot() ? shared : package;
    const fs::path detailRoot = detailCache.GetPathForKey("detail").parent_path();
    for (const Model& model : models) {
        MeshData data;
        std::string error;
        const bool loaded = model.file.empty() ? Hephaestus::BuildBuiltinMesh(model.name, data)
                                               : ModelImporter::LoadModel(model.file, data, error);
        if (!loaded || data.vertices.empty() || data.indices.empty()) {
            // Animation-only files (clips for characters) have no mesh to prepare: not a failure.
            if (!model.file.empty() && error.find("no mesh") == std::string::npos) {
                std::cout << "[Cook] " << model.name << ": could not load (" << error << ")\n";
                ++failed;
            }
            continue;
        }
        Hephaestus::MeshLodSettings settings =
            model.file.empty() ? Hephaestus::MeshLodSettings{} : Hephaestus::MeshSettings::LoadLodSettings(model.file);
        Hephaestus::SurfaceDetailFiles detail;
        std::string detailError;
        const bool measure = !model.file.empty(); // builtin meshes are drawn as built
        const bool baked = measure && Hephaestus::PrepareSurfaceDetail(data, settings, &detailCache, true, detail, detailError);
        // The package gets the decision (so the game knows), and the unwrap and maps when it baked.
        if (&detailCache != &package) {
            for (const fs::path& from : {detail.choice, detail.unwrap, detail.normals}) {
                if (from.empty() || !fs::exists(from, ec)) continue;
                const fs::path to = package.GetPathForKey(from.lexically_relative(detailRoot).generic_string());
                fs::create_directories(to.parent_path(), ec);
                fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
                if (ec) {
                    std::cout << "[Cook] " << model.name << ": could not copy its surface detail (" << ec.message() << ")\n";
                    return 1;
                }
            }
        }
        if (baked) {
            ++detailed;
            std::cout << "[Cook] " << model.name << ": surface detail at " << settings.detailResolution << "\n";
        } else if (!detailError.empty()) {
            std::cout << "[Cook] " << model.name << ": no surface detail (" << detailError << ")\n";
        }
        std::vector<uint32_t> indices = data.indices;
        Hephaestus::MeshLodSource source = Hephaestus::MeshLodSource::None;
        const auto lods = Hephaestus::GetMeshLods(data, indices, settings, shared.HasRoot() ? &shared : nullptr, true, &source);
        if (source == Hephaestus::MeshLodSource::None) continue; // too small, or levels turned off
        if (!package.Store(Hephaestus::MeshLodCacheKey(data, settings), Hephaestus::EncodeMeshLods(lods, indices, data.indices.size()))) {
            std::cout << "[Cook] " << model.name << ": could not write its levels\n";
            return 1;
        }
        ++prepared;
        reused += source == Hephaestus::MeshLodSource::Cache;
        std::cout << "[Cook] " << model.name << ": " << data.indices.size() / 3 << " triangles, " << lods.size() << " levels"
                  << (source == Hephaestus::MeshLodSource::Cache ? " (cached)" : "") << "\n";
    }
    // Characters: their skinned parts get levels too, from the same vertices UploadVisual gives the renderer.
    for (auto it = fs::recursive_directory_iterator(contentRoot, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec) || !HasNativeExtension(it->path(), ".hecharacter")) continue;
        const std::string portable = fs::relative(it->path(), contentRoot, ec).generic_string();
        Hephaestus::CharacterRuntimeData character;
        std::string error;
        if (!Hephaestus::CharacterRuntime::Load(contentRoot, portable, character, error)) {
            std::cout << "[Cook] " << portable << ": could not load (" << error << ")\n";
            ++failed;
            continue;
        }
        int slotBase = 0;
        for (const Hephaestus::SkinnedMeshPart& part : character.imported.meshes) {
            const auto vertices = Hephaestus::CharacterRuntime::GpuVertices(part);
            const auto submeshes = Hephaestus::CharacterRuntime::GpuSubmeshes(part, slotBase);
            slotBase += static_cast<int>(part.submeshes.empty() ? 1 : part.submeshes.size());
            if (vertices.empty() || part.indices.empty()) continue;
            const MeshData input = Hephaestus::SkinnedLodInput(vertices, part.indices, submeshes);
            Hephaestus::MeshLodSettings settings;
            settings.skinned = true;
            std::vector<uint32_t> indices = input.indices;
            Hephaestus::MeshLodSource source = Hephaestus::MeshLodSource::None;
            const auto lods = Hephaestus::GetMeshLods(input, indices, settings, shared.HasRoot() ? &shared : nullptr, true, &source);
            if (source == Hephaestus::MeshLodSource::None) continue;
            if (!package.Store(Hephaestus::MeshLodCacheKey(input, settings), Hephaestus::EncodeMeshLods(lods, indices, input.indices.size()))) {
                std::cout << "[Cook] " << portable << ": could not write its levels\n";
                return 1;
            }
            ++prepared;
            reused += source == Hephaestus::MeshLodSource::Cache;
            std::cout << "[Cook] " << portable << " (skinned): " << input.indices.size() / 3 << " triangles, " << lods.size()
                      << " levels\n";
        }
    }
    std::cout << "[Cook] Automatic levels for " << prepared << " models (" << reused << " from the project's cache, "
              << prepared - reused << " built), surface detail for " << detailed << "; " << failed
              << " models could not be loaded\n";
    return 0;
}

int main(int argc, char* argv[]) {
    if (const char* testRoot = TestUserDataRoot()) {
        Hephaestus::SetUserDataRootOverride(testRoot);
    }
    // Before the log is opened, so not with the other arguments.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--user-data") != 0) continue;
        std::error_code failed;
        const fs::path root = i + 1 < argc ? fs::absolute(argv[i + 1], failed) : fs::path();
        if (!failed && !root.empty()) fs::create_directories(root, failed);
        if (failed || root.empty()) {
            std::cerr << "--user-data needs a folder that can be written to\n";
            return 77; // never the player's own folder instead
        }
        Hephaestus::SetUserDataRootOverride(root);
    }
    // ── Bootstrap ─────────────────────────────────
    BootstrapConfig bootstrapConfig;
    bootstrapConfig.applicationName = "HephaestusGame";
    bootstrapConfig.enableCrashHandler = true;
    bootstrapConfig.enableFileLogging = true;
    bootstrapConfig.validateDependencies = true;

    if (!Bootstrap::Initialize(bootstrapConfig)) {
        Bootstrap::ShowFatalError("Startup Error", 
            "Failed to initialize runtime bootstrap.\n"
            "The game cannot start.");
        return -1;
    }

    g_RuntimeRoot = Bootstrap::GetRuntimeRoot();
    HP_LOG(Info, "Runtime root: " + g_RuntimeRoot.string());

    // Relative asset and script paths resolve against the runtime root.
    std::error_code ec;
    fs::current_path(g_RuntimeRoot, ec);
    if (ec) {
        HP_LOG(Warning, "Failed to change working directory to runtime root: " + ec.message());
    } else {
        HP_LOG(Info, "Working directory set to: " + fs::current_path().string());
    }

    // ── Validate Dependencies ─────────────────────
    Bootstrap::BeginStage(InitStage::Bootstrap);
    
#if HEPHAESTUS_GAME_SCRIPTING
    std::vector<std::string> requiredDlls = {
        fs::exists(g_RuntimeRoot / "lua54.dll") ? "lua54.dll" : "lua.dll"
    };
#else
    std::vector<std::string> requiredDlls = {};
#endif
    // Note: Vulkan loader is typically system-installed
    std::vector<std::string> optionalDlls = {"vulkan-1.dll"};

    auto depCheck = Bootstrap::ValidateDependencies(requiredDlls, optionalDlls);
    if (!depCheck.success) {
        Bootstrap::ShowFatalError("Missing Dependencies", depCheck.errorMessage);
        Bootstrap::Shutdown();
        return -1;
    }
    
    Bootstrap::EndStage(InitStage::Bootstrap, true);

    // ── Load Configuration ────────────────────────
    LoadConfigFile(g_Config);
    
    // Command line overrides config file
    if (!ParseCommandLine(argc, argv, g_Config)) {
        Bootstrap::Shutdown();
        return 0; // --help was shown
    }
    if (g_Config.cookMeshLods) {
        const int status = CookMeshLods(g_RuntimeRoot, g_Config.cookSharedCache);
        Bootstrap::Shutdown();
        return status;
    }

    // Auto-discover scene if not specified
    if (g_Config.scenePath.empty()) {
        g_Config.scenePath = DiscoverDefaultScene();
    }

    if (g_Config.scenePath.empty()) {
        Bootstrap::ShowFatalError("No Scene", 
            "No scene file was specified and no scenes were found.\n"
            "Please ensure your game package contains a scene file in assets/scenes/");
        Bootstrap::Shutdown();
        return -1;
    }

    // ── Platform/Window ───────────────────────────
    Bootstrap::BeginStage(InitStage::Platform);
    
    if (!glfwInit()) {
        Bootstrap::ShowFatalError("Platform Error", "Failed to initialize GLFW");
        Bootstrap::Shutdown();
        return -1;
    }
    
    Bootstrap::EndStage(InitStage::Platform, true);

    Bootstrap::BeginStage(InitStage::Window);
    
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    
    // Offline export runs as a fixed-step benchmark (its frame rate, no vsync) that saves every frame; supersampling
    // draws a larger window and filters each saved frame down to the asked width.
    uint32_t exportWidth = 0;
    if (!g_Config.exportDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(g_Config.exportDir, ec);
        exportWidth = static_cast<uint32_t>(g_Config.windowWidth);
        g_Config.windowWidth *= g_Config.exportSupersample;
        g_Config.windowHeight *= g_Config.exportSupersample;
        g_Config.fullscreen = false;
        g_Config.vsync = false;
        g_Config.benchmark.fixedStep = 1.0f / g_Config.exportFps;
        if (g_Config.benchmark.csvPath.empty()) {
            g_Config.benchmark.csvPath = std::filesystem::path(g_Config.exportDir) / "export.csv";
        }
    }

    GLFWmonitor* monitor = nullptr;
    if (g_Config.fullscreen) {
        monitor = glfwGetPrimaryMonitor();
        const GLFWvidmode* mode = glfwGetVideoMode(monitor);
        g_Config.windowWidth = mode->width;
        g_Config.windowHeight = mode->height;
    }

    GLFWwindow* window = glfwCreateWindow(
        g_Config.windowWidth, g_Config.windowHeight,
        g_Config.windowTitle.c_str(), monitor, nullptr);
    
    if (!window) {
        Bootstrap::ShowFatalError("Window Error", "Failed to create game window");
        glfwTerminate();
        Bootstrap::Shutdown();
        return -1;
    }

    glfwSetFramebufferSizeCallback(window, FramebufferResizeCallback);
    glfwSetScrollCallback(window, ScrollCallback);
    glfwSetCharCallback(window, CharCallback);
    
    Bootstrap::EndStage(InitStage::Window, true);

    // ── Vulkan Instance ───────────────────────────
    Bootstrap::BeginStage(InitStage::Renderer);
    
    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = g_Config.windowTitle.c_str();
    appInfo.applicationVersion = VK_MAKE_VERSION(HEPHAESTUS_VERSION_MAJOR, HEPHAESTUS_VERSION_MINOR, HEPHAESTUS_VERSION_PATCH);
    appInfo.pEngineName = HEPHAESTUS_APP_NAME;
    appInfo.engineVersion = VK_MAKE_VERSION(HEPHAESTUS_VERSION_MAJOR, HEPHAESTUS_VERSION_MINOR, HEPHAESTUS_VERSION_PATCH);
    appInfo.apiVersion = VK_API_VERSION_1_3;

    uint32_t extCount = 0;
    const char** glfwExts = glfwGetRequiredInstanceExtensions(&extCount);
    std::vector<const char*> extensions(glfwExts, glfwExts + extCount);

#ifdef _DEBUG
    extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
#endif

#ifdef __APPLE__
    extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
#endif

    VkInstanceCreateInfo instanceCI{};
    instanceCI.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceCI.pApplicationInfo = &appInfo;
    instanceCI.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    instanceCI.ppEnabledExtensionNames = extensions.data();

#ifdef __APPLE__
    instanceCI.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif

#ifdef _DEBUG
    const std::vector<const char*> validationLayers = {"VK_LAYER_KHRONOS_validation"};
    instanceCI.enabledLayerCount = static_cast<uint32_t>(validationLayers.size());
    instanceCI.ppEnabledLayerNames = validationLayers.data();
#endif

    VkInstance instance{};
    VkResult result = vkCreateInstance(&instanceCI, nullptr, &instance);
    if (result != VK_SUCCESS) {
        Bootstrap::ShowFatalError("Renderer Error", 
            "Failed to create Vulkan instance.\n"
            "Please ensure your graphics drivers support Vulkan.");
        glfwDestroyWindow(window);
        glfwTerminate();
        Bootstrap::Shutdown();
        return -1;
    }

    // Vulkan device
    VulkanDevice vkdev;
    try {
        vkdev.Init(window, instance);
    } catch (const std::exception& e) {
        Bootstrap::ShowFatalError("Renderer Error", 
            std::string("Failed to initialize Vulkan device:\n") + e.what());
        vkDestroyInstance(instance, nullptr);
        glfwDestroyWindow(window);
        glfwTerminate();
        Bootstrap::Shutdown();
        return -1;
    }

    // Renderer selection: before the swapchain, whose scene colour format the renderer chooses.
    Hephaestus::GraphicsSession graphics;
    const Hephaestus::GraphicsSelection selection = SelectGraphics(vkdev, graphics);
    if (!selection.renderer) {
        Bootstrap::ShowFatalError("Graphics Error", selection.error);
        vkdev.Cleanup();
        vkDestroyInstance(instance, nullptr);
        glfwDestroyWindow(window);
        glfwTerminate();
        Bootstrap::Shutdown();
        return -1;
    }

    // Swapchain
    VulkanSwapchain swap;
    Hephaestus::PrepareRendererTarget(selection.renderer->id, vkdev, swap);
    try {
        swap.Init(vkdev.physicalDevice, vkdev.device, vkdev.surface, window, vkdev.allocator,
                  g_Config.vsync);
    } catch (const std::exception& e) {
        Bootstrap::ShowFatalError("Renderer Error",
            std::string("Failed to create swapchain:\n") + e.what());
        vkdev.Cleanup();
        vkDestroyInstance(instance, nullptr);
        glfwDestroyWindow(window);
        glfwTerminate();
        Bootstrap::Shutdown();
        return -1;
    }

    // The renderer outlives nothing it borrows: it is shut down before the swapchain and the device below.
    const std::unique_ptr<Hephaestus::Renderer> rendererInstance = Hephaestus::CreateRenderer(selection.renderer->id);
    Hephaestus::Renderer& frameRenderer = *rendererInstance;
    Hephaestus::HephaestusUI::AttachHUIOverlay(frameRenderer);
    if (!frameRenderer.Init({&vkdev, &swap, /*editorOverlays=*/false, /*assetChangeChecks=*/false, selection.settings})) {
        Bootstrap::ShowFatalError("Renderer Error", "Failed to initialize the frame renderer.");
        frameRenderer.Shutdown();
        swap.Cleanup();
        vkdev.Cleanup();
        vkDestroyInstance(instance, nullptr);
        glfwDestroyWindow(window);
        glfwTerminate();
        Bootstrap::Shutdown();
        return -1;
    }
    HP_LOG(Info, "Swapchain extent: " + std::to_string(swap.extent.width) + "x" + std::to_string(swap.extent.height));
    if (g_Config.noBatching) {
        Hephaestus::RendererOptimizations optimizations = frameRenderer.GetOptimizations();
        optimizations.instancing = false;
        frameRenderer.SetOptimizations(optimizations);
    }

    Bootstrap::EndStage(InitStage::Renderer, true);

    // ── Scene Loading (early - needed by physics and scripting) ──────
    Bootstrap::BeginStage(InitStage::SceneLoad);
    
    Scene scene;
    // Render-relevant state extracted from the scene once per frame, just before RenderFrame.
    Hephaestus::SceneSync renderScene;
    
    // Resolve scene path (relative to runtime root if not absolute)
    fs::path scenePath = g_Config.scenePath;
    if (scenePath.is_relative()) {
        scenePath = g_RuntimeRoot / scenePath;
    }

    HP_LOG(Info, "Loading scene: " + scenePath.string());
    // Ends when the runtime is ready; logs one [SceneLifecycle] line with the stage breakdown.
    const std::u8string sceneFileName = scenePath.filename().u8string();
    std::optional<Hephaestus::SceneLifecycleTrace> openTrace(std::in_place, "open",
                                                             std::string(sceneFileName.begin(), sceneFileName.end()));

    // Resolve portable prefab paths (assets/prefabs/...) against the project root
    // before scene deserialize, otherwise instances become Missing Prefab stubs.
    SetProjectRootFromScene(scenePath);
    Hephaestus::Plugins::MountStagedPluginContent(g_RuntimeRoot);
    PrefabOverrideSystem::SetProjectRoot(!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot);
    Hephaestus::AnimationLibrary::SetProjectRoot(!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot);
    frameRenderer.SetProjectRoot((!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot).string());

    std::string loadError;
    if (!SceneSerializer::Deserialize(scene, scenePath.string(), loadError)) {
        Bootstrap::ShowFatalError("Scene Load Error",
            "Failed to load scene:\n" + scenePath.string() + "\n\nError: " + loadError);
        // Cleanup and exit
        frameRenderer.Shutdown();
        swap.Cleanup();
        vkdev.Cleanup();
        vkDestroyInstance(instance, nullptr);
        glfwDestroyWindow(window);
        glfwTerminate();
        Bootstrap::Shutdown();
        return -1;
    }

    HP_LOG(Info, "Scene loaded successfully: " + scene.GetName());

    // Construction shapes are saved as sizes; build their meshes and collision before anything uses the scene.
    Hephaestus::Construction::ConstructionSystem construction;
    {
        Hephaestus::Construction::MeshSink sink;
        sink.upload = [&frameRenderer](size_t existing, const std::string& name, const MeshData& mesh) {
            return frameRenderer.Meshes().UploadDynamicMesh(existing, name, mesh);
        };
        sink.release = [&frameRenderer](size_t handle) { frameRenderer.Meshes().ReleaseDynamicMesh(handle); };
        construction.SetMeshSink(std::move(sink));
    }
    if (const int built = [&] {
            Hephaestus::SceneLifecycleStage stage("construction");
            return construction.Update(scene);
        }(); built > 0) {
        HP_LOG(Info, "Built " + std::to_string(built) + " construction shapes");
    }
    
    // Detect project root from the scene file so mesh/asset paths resolve
    // correctly even when the game runs from a different directory.
    if (g_ProjectRoot.empty()) {
        SetProjectRootFromScene(scenePath);
        frameRenderer.SetProjectRoot((!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot).string());
    }
    
    Bootstrap::EndStage(InitStage::SceneLoad, true);

    Hephaestus::InputSystem inputSystem;
    if (g_Config.inputProfile.empty() || g_Config.inputProfile == "Default") {
        g_Config.inputProfile = "assets/input/Default.heinput";
    }
    fs::path inputProfilePath = g_Config.inputProfile;
    if (inputProfilePath.is_relative()) {
        inputProfilePath = (!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot) /
                           inputProfilePath;
    }
    std::string inputError;
    if (inputSystem.LoadMap(inputProfilePath, inputError)) {
        HP_LOG(Info, "Loaded input profile: " + inputProfilePath.string());
    } else {
        inputSystem.SetMap(Hephaestus::InputMap::CreateDefault());
        HP_LOG(Warning, inputError + "; using built-in default input map");
    }

    // ── Physics ───────────────────────────────────
    Bootstrap::BeginStage(InitStage::Physics);
    std::optional<Hephaestus::SceneLifecycleStage> physicsStage(std::in_place, "physics");
    
    Physics::JoltPhysicsEngine joltPhysicsEngine;
    joltPhysicsEngine.Initialize();
    {
        Physics::PhysicsLayerConfig layerConfig;
        const fs::path layerRoot = !g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot;
        Physics::PhysicsLayerConfig::LoadFromFile(
            Physics::PhysicsLayerConfig::ProjectFile(layerRoot), layerConfig);
        joltPhysicsEngine.BeginPlayWorld(layerConfig);
    }
    
    Physics::JoltPhysicsSystem physicsSystem(joltPhysicsEngine);
    Physics::CharacterControllerSystem characterControllers(joltPhysicsEngine, physicsSystem);
    physicsSystem.SetCharacterController(&characterControllers);
    physicsSystem.SetProjectRoot(!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot);
    
    physicsStage.reset();
    Bootstrap::EndStage(InitStage::Physics, true);

    AudioEngine audioEngine;
    audioEngine.Initialize();
    audioEngine.SetProjectRoot(!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot);

    // ── Runtime UI ────────────────────────────────
    HUI::UISystem uiSystem;
    HUI::UIContext uiContext;
    uiContext.SetReferenceHeight(HUI::kGameUIReferenceHeight);
    HUI::UIRenderer uiRenderer;
    uiContext.SetViewportSize({static_cast<float>(swap.extent.width), static_cast<float>(swap.extent.height)});
    bool sceneReloadFailed = false;
    bool physicsFailed = false;
    bool sceneReloadProcessing = false;

    // ── Scripting ─────────────────────────────────
#if HEPHAESTUS_GAME_SCRIPTING
    Bootstrap::BeginStage(InitStage::Scripting);
    
    LuaScriptEngine luaEngine;
#ifndef NDEBUG
    luaEngine.SetDevelopment(true); // Development packages run the Debug player
#endif
    PluginScriptHost pluginScripts;
    pluginScripts.SetLuaEngine(&luaEngine);
    pluginScripts.SetInputSystem(&inputSystem);
    pluginScripts.SetMeshSink(PluginScriptHost::MeshSink{
        [&frameRenderer](size_t handle, const std::string& name, const MeshData& mesh) {
            return frameRenderer.Meshes().UploadDynamicMesh(handle, name, mesh);
        },
        [&frameRenderer](size_t handle) { frameRenderer.Meshes().ReleaseDynamicMesh(handle); }});
    for (const fs::path& module : Hephaestus::Plugins::StagedRuntimeModules(g_RuntimeRoot)) {
        std::string moduleError;
        if (ScriptLanguageRegistry::Instance().LoadModule(module, moduleError)) {
            HP_LOG(Info, "Loaded runtime module: " + module.filename().string());
        } else {
            HP_LOG(Error, "Runtime module failed to load: " + moduleError);
        }
    }
    bool sceneReloadRequested = false;
    std::string pendingScenePath;
    // A scene's meshes, textures and sky load on worker threads; its simulation (and so a cinematic's clock and
    // music) waits behind a black frame until they are ready, so nothing starts before it can be shown.
    bool scenePreparing = true;
    int scenePreparingFrames = 0;
    auto scenePreparingSince = std::chrono::steady_clock::now();
    std::string preloadedScene; // a cinematic's next scene, prepared while it plays
    Hephaestus::ScenePreparation scenePreparation; // scenes read ahead, activated without reading them again
    bool holdPicture = false;      // a scene change keeps the last picture on screen while the new scene prepares
    fs::path upcomingPrepared; // the scene read ahead whose materials are being prepared a little each frame
    size_t upcomingNext = 0;
    bool sceneWarmup = false;   // the scene's first frame: scripts and game modules start, timelines wait
    bool sceneWarmedUp = false;
    bool sceneComplete = false; // prepared again with its loaded meshes' own material slots
    Hephaestus::SceneSync upcomingRecords; // the scene read ahead, while its materials are prepared
    try {
        luaEngine.Initialize(&scene, window);
        // Set project root so script search paths resolve correctly on any device
        luaEngine.SetProjectRoot(!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot);
        {
            const fs::path userData = GameUserData();
            luaEngine.SetStorageRoot(userData.empty() ? fs::path{} : userData / "Saves");
            luaEngine.SetConfigRoot(userData.empty() ? fs::path{} : userData / "Saved" / "Config");
        }
        luaEngine.SetFrameRenderer(&frameRenderer);
        luaEngine.SetGraphicsSession(&graphics);
        luaEngine.SetInputSystem(&inputSystem);
        luaEngine.SetAudioEngine(&audioEngine);
        luaEngine.SetUIBindings(&uiSystem, &uiContext, &uiRenderer);
        luaEngine.SetPluginScriptHost(&pluginScripts);
        luaEngine.SetSceneReloadCallback(
            [&scene, &sceneReloadRequested, &sceneReloadProcessing, &pendingScenePath](const std::string& scenePath) {
                if ((scenePath.empty() && !scene.IsReloadable()) || sceneReloadRequested || sceneReloadProcessing) {
                    return false;
                }
                pendingScenePath = scenePath;
                sceneReloadRequested = true;
                return true;
            });
        HP_LOG(Info, "Lua scripting engine initialized");
    } catch (const std::exception& e) {
        HP_LOG(Error, std::string("Failed to initialize Lua: ") + e.what());
        // Continue without scripting
    }

    const ScriptPhysicsAccessor physicsAccess = [&scene, &joltPhysicsEngine, &physicsSystem, &characterControllers]() {
        return ScriptPhysicsAccess{&scene, &joltPhysicsEngine, &physicsSystem, &characterControllers};
    };
    luaEngine.SetPhysicsBinding(MakeScriptPhysicsBinding(physicsAccess));
    luaEngine.SetCharacterBinding(MakeScriptCharacterBinding(physicsAccess));
    
    Bootstrap::EndStage(InitStage::Scripting, true);
#endif

    // ── Initialize Scene Systems ──────────────────
    // GameCamera will be set up later, but we need the pointer for binding
    GameCamera gameCamera;
    g_GameCameraPtr = &gameCamera;
    g_GameScenePtr = &scene;

#if HEPHAESTUS_GAME_SCRIPTING
    // Set up camera binding so Lua scripts can control the camera
    CameraBinding cameraBinding{};
    cameraBinding.setActive = [](bool /*active*/) {
        // In game runtime, camera is always active
    };
    cameraBinding.isActive = []() {
        return true;
    };
    cameraBinding.setPosition = [](const Vec3& pos) {
        if (g_GameScenePtr &&
            Hephaestus::WriteActiveCameraLocalPosition(*g_GameScenePtr, pos) &&
            g_GameCameraPtr &&
            SyncGameCameraFromActiveComponent(*g_GameCameraPtr)) {
            return;
        }
        if (g_GameCameraPtr) {
            g_GameCameraPtr->position = pos;
        }
    };
    cameraBinding.getPosition = []() {
        if (g_GameCameraPtr) {
            return g_GameCameraPtr->position;
        }
        return Vec3(0.0f, 0.0f, 0.0f);
    };
    cameraBinding.setRotation = [](const Vec3& rot) {
        if (g_GameScenePtr &&
            Hephaestus::WriteActiveCameraLocalRotation(*g_GameScenePtr, rot) &&
            g_GameCameraPtr &&
            SyncGameCameraFromActiveComponent(*g_GameCameraPtr)) {
            return;
        }
        if (g_GameCameraPtr) {
            // rot.x = pitch (radians), rot.y = yaw (radians)
            g_GameCameraPtr->pitchDeg = rot.x * 180.0f / 3.14159265f;
            g_GameCameraPtr->yawDeg = rot.y * 180.0f / 3.14159265f;
        }
    };
    cameraBinding.getRotation = []() {
        if (g_GameCameraPtr) {
            return Vec3(
                g_GameCameraPtr->pitchDeg * 3.14159265f / 180.0f,
                g_GameCameraPtr->yawDeg * 3.14159265f / 180.0f,
                0.0f
            );
        }
        return Vec3(0.0f, 0.0f, 0.0f);
    };
    cameraBinding.translate = [](const Vec3& delta) {
        if (g_GameScenePtr &&
            Hephaestus::TranslateActiveCameraLocal(*g_GameScenePtr, delta) &&
            g_GameCameraPtr &&
            SyncGameCameraFromActiveComponent(*g_GameCameraPtr)) {
            return;
        }
        if (g_GameCameraPtr) {
            g_GameCameraPtr->position = vadd(g_GameCameraPtr->position, delta);
        }
    };
    cameraBinding.setFieldOfView = [](float degrees) {
        if (g_GameCameraPtr) g_GameCameraPtr->fovDeg = degrees;
    };
    cameraBinding.getFieldOfView = []() { return g_GameCameraPtr ? g_GameCameraPtr->fovDeg : 0.0f; };
    cameraBinding.viewRay = [window](float u, float v, Ray& out) {
        int width = 0, height = 0;
        glfwGetFramebufferSize(window, &width, &height);
        if (!g_GameCameraPtr || width <= 0 || height <= 0) return false;
        out = g_GameCameraPtr->ToRenderCamera().ViewRay(static_cast<float>(width) / static_cast<float>(height), u, v);
        return true;
    };
    luaEngine.SetCameraBinding(std::move(cameraBinding));
    
    // Hydrate script components
    std::optional<Hephaestus::SceneLifecycleStage> scriptsStartStage(std::in_place, "scriptsStart");
    luaEngine.OnSimulationStarted();
#else
    std::optional<Hephaestus::SceneLifecycleStage> scriptsStartStage(std::in_place, "scriptsStart");
#endif
    ScriptEngine cppScripts;
    cppScripts.Initialize(&scene);
    cppScripts.AwakeScripts();
    scriptsStartStage.reset();

    // ── Generate Builtin Primitive Meshes ─────────────────────────
    // Automatic levels come prepared from the build (--cook-mesh-lods) in the package's derived data.
    frameRenderer.SetDerivedDataRoot(g_RuntimeRoot, false);
    frameRenderer.SetAsyncResources(true);
    // Skies derived for this machine's quality tier are kept with the player's saved data (the package is read only).
    if (const fs::path userData = Hephaestus::UserDataFor(g_Config.projectName.empty() ? std::string("HephaestusGame") : g_Config.projectName);
        !userData.empty()) {
        frameRenderer.SetEnvironmentCacheRoot(userData / "Saved");
    }
    Hephaestus::AddBuiltinMeshes(frameRenderer.Meshes());
    HP_LOG(Info, "Generated builtin primitive meshes");

    // ── Load Scene Meshes ─────────────────────────
    HP_LOG(Info, "Loading scene meshes...");
    {
        const fs::path characterRoot = !g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot;
        Hephaestus::SceneLifecycleStage stage("characterBind");
        Hephaestus::CharacterRuntime::BindScene(scene, characterRoot, &frameRenderer.Meshes());
    }
    
    bool quietMeshLog = false; // preparing a scene ahead: no line per mesh
    // Where a scene's mesh key is on disk (empty when nowhere): file lookups only, so a worker can run it too.
    auto resolveMeshFile = [](const std::string& meshAssetPath, bool quiet) -> fs::path {
        // Load mesh from file – try multiple resolution strategies
        // so that scenes created on another device still work.
        fs::path meshPath;
        fs::path assetP(meshAssetPath);
        if (Hephaestus::AssetPathPolicy::IsPluginContentKey(meshAssetPath)) {
            meshPath = Hephaestus::AssetPathPolicy::ResolvePortableKey(
                !g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot,
                meshAssetPath);
            if (meshPath.empty()) {
                HP_LOG(Error, Hephaestus::AssetPathPolicy::UnresolvedPluginContentMessage(
                                  meshAssetPath) +
                                  " (" + meshAssetPath + ")");
                return {};
            }
        }

        // 1. runtimeRoot / key  (standard relative path)
        if (assetP.is_relative() && !g_RuntimeRoot.empty()) {
            fs::path candidate = g_RuntimeRoot / assetP;
            if (fs::exists(candidate)) meshPath = candidate;
        }

        // 1b. projectRoot / key  (project detected from .heproject)
        if (meshPath.empty() && assetP.is_relative() && !g_ProjectRoot.empty()) {
            fs::path candidate = (g_ProjectRoot / assetP).lexically_normal();
            if (fs::exists(candidate)) meshPath = candidate;
        }

        // 2. Backward compat: "assets/meshes/X" → ".engine/meshes/X"
        if (meshPath.empty() && assetP.is_relative() && !g_RuntimeRoot.empty()) {
            std::string rel = assetP.generic_string();
            if (rel.rfind("assets/meshes/", 0) == 0) {
                std::string filename = rel.substr(std::string("assets/meshes/").size());
                fs::path candidate = g_RuntimeRoot / ".engine" / "meshes" / filename;
                if (fs::exists(candidate)) meshPath = candidate;
            }
        }
        // 2b. Same backward compat under project root
        if (meshPath.empty() && assetP.is_relative() && !g_ProjectRoot.empty()) {
            std::string rel = assetP.generic_string();
            if (rel.rfind("assets/meshes/", 0) == 0) {
                std::string filename = rel.substr(std::string("assets/meshes/").size());
                fs::path candidate = (g_ProjectRoot / ".engine" / "meshes" / filename).lexically_normal();
                if (fs::exists(candidate)) meshPath = candidate;
            }
        }

        // 3. Strip "assets/" prefix, try under runtimeRoot/assets/
        if (meshPath.empty() && assetP.is_relative() && !g_RuntimeRoot.empty()) {
            std::string rel = assetP.generic_string();
            fs::path assetsDir = g_RuntimeRoot / "assets";
            if (rel.rfind("assets/", 0) == 0) {
                std::string stripped = rel.substr(std::string("assets/").size());
                fs::path candidate = assetsDir / stripped;
                if (fs::exists(candidate)) meshPath = candidate;
            } else {
                fs::path candidate = assetsDir / assetP;
                if (fs::exists(candidate)) meshPath = candidate;
            }
        }
        // 3b. Strip "assets/" prefix, try under projectRoot/assets/
        if (meshPath.empty() && assetP.is_relative() && !g_ProjectAssets.empty()) {
            std::string rel = assetP.generic_string();
            if (rel.rfind("assets/", 0) == 0) {
                std::string stripped = rel.substr(std::string("assets/").size());
                fs::path candidate = (g_ProjectAssets / stripped).lexically_normal();
                if (fs::exists(candidate)) meshPath = candidate;
            } else {
                fs::path candidate = (g_ProjectAssets / assetP).lexically_normal();
                if (fs::exists(candidate)) meshPath = candidate;
            }
        }

        // 4. Filename search in known mesh directories
        if (meshPath.empty()) {
            fs::path filename = assetP.filename();
            if (!filename.empty()) {
                std::vector<fs::path> searchDirs;
                // Project directories first (most likely to have custom meshes)
                if (!g_ProjectAssets.empty()) {
                    searchDirs.push_back(g_ProjectAssets / "meshes");
                    searchDirs.push_back(g_ProjectAssets);
                }
                if (!g_ProjectRoot.empty()) {
                    searchDirs.push_back(g_ProjectRoot / ".engine" / "meshes");
                }
                // Runtime directories as fallback
                if (!g_RuntimeRoot.empty()) {
                    searchDirs.push_back(g_RuntimeRoot / "assets" / "meshes");
                    searchDirs.push_back(g_RuntimeRoot / "assets");
                    searchDirs.push_back(g_RuntimeRoot / ".engine" / "meshes");
                }
                for (const auto& dir : searchDirs) {
                    std::error_code ec;
                    if (!fs::is_directory(dir, ec)) continue;
                    fs::path candidate = dir / filename;
                    if (fs::exists(candidate, ec)) {
                        if (!quiet) HP_LOG(Info, "    Fallback found '" + meshAssetPath + "' at " + candidate.string());
                        meshPath = candidate;
                        break;
                    }
                }
            }
        }

        // 5. Try as absolute (legacy scenes from the original device)
        if (meshPath.empty() && assetP.is_absolute() && fs::exists(assetP)) {
            meshPath = assetP;
        }

        return meshPath;
    };
    // Resolves, loads and uploads one renderer's mesh; used for the scene and for prefabs spawned by scripts.
    auto loadRendererMesh = [&frameRenderer, &quietMeshLog, resolveMeshFile](MeshRendererComponent& renderer, const std::string& entityName) -> bool {
        auto info = [&](const std::string& message) { if (!quietMeshLog) HP_LOG(Info, message); };
        bool loaded = false;
        if (IsRuntimeGeneratedVisual(renderer)) {
            loaded = true;
            return loaded;
        }

        // Skip entities without mesh asset paths
        if (renderer.meshAssetPath.empty()) {
            info("  Skipping " + entityName + " (no mesh path)");
            return loaded;
        }

        // Handle builtin:// meshes by assigning pre-generated handles
        if (renderer.meshAssetPath.rfind("builtin://", 0) == 0) {
            std::string builtinKey = renderer.meshAssetPath;
            // Normalize to lowercase for comparison
            std::transform(builtinKey.begin(), builtinKey.end(), builtinKey.begin(), ::tolower);

            size_t builtinHandle = frameRenderer.Meshes().GetMeshHandle(builtinKey);
            if (builtinHandle != SIZE_MAX) {
                renderer.meshHandle = builtinHandle;
                info("  " + entityName + " using builtin mesh: " + renderer.meshAssetPath + " (handle " + std::to_string(renderer.meshHandle) + ")");
                loaded = true;
            } else {
                HP_LOG(Warning, "  " + entityName + " references unknown builtin mesh: " + renderer.meshAssetPath);
            }
            return loaded;
        }

        // Skip scene files (scene references, not meshes)
        if (HasNativeExtension(renderer.meshAssetPath, ".hescene")) {
            info("  Skipping " + entityName + " (scene reference, not a mesh)");
            return loaded;
        }

        std::string meshKey = renderer.meshAssetPath;
        info("  Processing " + entityName + " -> " + meshKey);

        // Check if already loaded
        size_t cachedIdx = frameRenderer.Meshes().GetMeshHandle(meshKey);
        if (cachedIdx != SIZE_MAX) {
            renderer.meshHandle = cachedIdx;

            // Sync submesh count from cached mesh
            const MeshGPU& cachedMesh = *frameRenderer.Meshes().GetMesh(cachedIdx);
            int cachedSubmeshCount = cachedMesh.submeshes.empty() ? 1 : static_cast<int>(cachedMesh.submeshes.size());
            if (cachedMesh.indexCount == 0) return true; // still loading: synced when it is (TakeLoadedMeshes)
            if (renderer.submeshCount != cachedSubmeshCount) {
                info("    Syncing submeshCount from cached mesh: " + std::to_string(renderer.submeshCount) + " -> " + std::to_string(cachedSubmeshCount));
                renderer.submeshCount = cachedSubmeshCount;
            }

            info("    Reusing cached mesh (submeshes=" + std::to_string(cachedMesh.submeshes.size()) +
                ", materialSlots=" + std::to_string(renderer.appliedMaterialPaths.size()) + ")");
            loaded = true;
            return loaded;
        }

        fs::path meshPath = resolveMeshFile(renderer.meshAssetPath, quietMeshLog);
        fs::path assetP(renderer.meshAssetPath);

        // 6. Fallback: map engine mesh paths to builtin:// equivalents.
        //    Handles .engine/meshes/X.glb or bare filenames like Cube.glb
        //    when the .engine/ directory wasn't deployed and the
        //    procedural builtin equivalent exists.
        if (!fs::exists(meshPath)) {
            std::string rel = assetP.generic_string();
            std::string stem;
            const std::string engineMeshPrefix = ".engine/meshes/";
            if (rel.rfind(engineMeshPrefix, 0) == 0) {
                stem = rel.substr(engineMeshPrefix.size());
            } else {
                // Bare filename (e.g. "Cube.glb") — try as builtin
                stem = assetP.filename().string();
            }
            // Strip extension to get base name
            auto dotPos = stem.rfind('.');
            if (dotPos != std::string::npos)
                stem = stem.substr(0, dotPos);
            if (!stem.empty()) {
                // Lowercase for builtin:// key matching
                std::transform(stem.begin(), stem.end(), stem.begin(), ::tolower);
                std::string builtinKey = "builtin://" + stem;
                size_t builtinHandle = frameRenderer.Meshes().GetMeshHandle(builtinKey);
                if (builtinHandle != SIZE_MAX) {
                    renderer.meshHandle = builtinHandle;
                    HP_LOG(Warning, "  " + entityName + ": mesh file " + renderer.meshAssetPath + " is missing; using " + builtinKey + " instead, which may differ in size");
                    loaded = true;
                    return loaded;
                }
            }
        }

        if (!fs::exists(meshPath)) {
            HP_LOG(Warning, "    Mesh not found: " + renderer.meshAssetPath
                + " (tried project root, .engine/meshes, assets/meshes, filename search)");
            return loaded;
        }

        // Imported and prepared on the renderer's workers; drawn once uploaded (its submesh count is synced then).
        const size_t idx = frameRenderer.Meshes().RequestStaticMesh(meshKey, meshPath);
        if (idx != MeshRendererComponent::InvalidMesh) {
            renderer.meshHandle = idx;
            loaded = true;
        } else {
            HP_LOG(Warning, "    Could not request mesh: " + meshKey);
        }
        return loaded;
    };
    luaEngine.SetSpawnedMeshLoader([loadRendererMesh](MeshRendererComponent& renderer) {
        loadRendererMesh(renderer, "Spawned prefab");
    });

    auto loadSceneMeshes = [&]() {
        Hephaestus::SceneLifecycleStage stage("meshRegister");
        const auto meshLoadStart = std::chrono::steady_clock::now();
        try {
            auto meshView = scene.GetEntitiesWith<MeshRendererComponent>();
            int meshEntityCount = 0;
            int loadedCount = 0;
            
            for (auto entityHandle : meshView) {
                meshEntityCount++;
                
                try {
                    Entity entity(entityHandle, &scene);
                    
                    // Get entity name for better logging
                    std::string entityName = "Entity_" + std::to_string(meshEntityCount);
                    if (entity.HasComponent<TagComponent>()) {
                        entityName = entity.GetComponent<TagComponent>().tag;
                    }
                    
                    auto& renderer = entity.GetComponent<MeshRendererComponent>();
                    if (loadRendererMesh(renderer, entityName)) {
                        loadedCount++;
                    }
                } catch (const std::exception& e) {
                    HP_LOG(Error, "  Exception processing entity " + std::to_string(meshEntityCount) + ": " + std::string(e.what()));
                } catch (...) {
                    HP_LOG(Error, "  Unknown exception processing entity " + std::to_string(meshEntityCount));
                }
            }
            
            HP_LOG(Info, "Mesh loading complete. Processed " + std::to_string(meshEntityCount) + " entities, loaded " + std::to_string(loadedCount) + " meshes in " +
                std::to_string(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - meshLoadStart).count()) + " ms");
        } catch (const std::exception& e) {
            HP_LOG(Error, "Exception during mesh loading: " + std::string(e.what()));
        } catch (...) {
            HP_LOG(Error, "Unknown exception during mesh loading");
        }
        
    };
    loadSceneMeshes();
    
    HP_LOG(Info, "Requested " + std::to_string(frameRenderer.Meshes().GetMeshCount()) + " unique meshes");

    // Materials, compiled programs and their pipelines while the scene loads (A5.1), not on the frames that first draw
    // them, and its textures and sky asked for. Done again once its meshes have arrived with their own material slots.
    // The frame loop's synchronization then finds nothing new; what appears later is prepared before the frame that
    // draws it.
    auto prepareSceneRendering = [&]() {
        Hephaestus::SceneLifecycleStage stage("renderPrepare");
        renderScene.Synchronize(scene, frameRenderer.SceneSyncOptions(/*editorData=*/false));
        frameRenderer.PrepareScene(renderScene);
    };
    prepareSceneRendering();
    
    // ── Find Active Camera ────────────────────────
    HP_LOG(Info, "Finding active camera...");
    // gameCamera already declared earlier for Lua binding
    try {
        if (const std::optional<Hephaestus::ActiveCameraView> view =
                Hephaestus::TryReadActiveCameraView(scene)) {
            ApplyActiveCameraView(*view, gameCamera);
            std::string entityName = "Unknown";
            Entity entity(view->entity, &scene);
            if (entity && entity.HasComponent<TagComponent>()) {
                entityName = entity.GetComponent<TagComponent>().tag;
            }
            HP_LOG(Info, "Using camera from entity: " + entityName);
        } else {
            HP_LOG(Warning, "No active camera found, using defaults");
        }
    } catch (const std::exception& e) {
        HP_LOG(Error, "Exception finding camera: " + std::string(e.what()));
    } catch (...) {
        HP_LOG(Error, "Unknown exception finding camera");
    }

    openTrace.reset();
    Bootstrap::BeginStage(InitStage::Ready);
    HP_LOG(Info, "Game runtime ready!");
    Bootstrap::EndStage(InitStage::Ready, true);

    // ── Debug: Multi-Material Mesh Validation ─────
#ifdef _DEBUG
    HP_LOG(Info, "=== Multi-Material Mesh Debug Info ===");
    {
        auto debugMeshView = scene.GetEntitiesWith<MeshRendererComponent>();
        for (auto entityHandle : debugMeshView) {
            Entity entity(entityHandle, &scene);
            auto& renderer = entity.GetComponent<MeshRendererComponent>();
            
            if (!renderer.HasValidMesh() || renderer.meshHandle >= frameRenderer.Meshes().GetMeshCount()) {
                continue;
            }
            
            std::string entityName = "Entity";
            if (entity.HasComponent<TagComponent>()) {
                entityName = entity.GetComponent<TagComponent>().tag;
            }
            
            const MeshGPU& mesh = *frameRenderer.Meshes().GetMesh(renderer.meshHandle);
            size_t submeshCount = mesh.submeshes.empty() ? 1 : mesh.submeshes.size();
            size_t materialSlotCount = renderer.appliedMaterialPaths.size();
            
            HP_LOG(Info, "Entity: " + entityName);
            HP_LOG(Info, "  Mesh: " + mesh.name + " (handle=" + std::to_string(renderer.meshHandle) + ")");
            HP_LOG(Info, "  Submeshes: " + std::to_string(submeshCount) + ", Material slots: " + std::to_string(materialSlotCount));
            
            // Log each submesh and its material binding
            if (mesh.submeshes.empty()) {
                std::string matPath = materialSlotCount > 0 ? renderer.appliedMaterialPaths[0] : "";
                HP_LOG(Info, "  [Single mesh] Material: " + (matPath.empty() ? "(default)" : matPath));
            } else {
                for (size_t i = 0; i < mesh.submeshes.size(); ++i) {
                    const auto& sub = mesh.submeshes[i];
                    std::string matPath = "";
                    std::string matStatus = "default";
                    
                    if (static_cast<size_t>(sub.materialSlot) < materialSlotCount) {
                        matPath = renderer.appliedMaterialPaths[sub.materialSlot];
                        matStatus = matPath.empty() ? "default" : "resolved by frame renderer";
                    } else {
                        matStatus = "slot missing";
                    }
                    
                    HP_LOG(Info, "  Submesh[" + std::to_string(i) + "] slot=" + std::to_string(sub.materialSlot) + 
                        ", indices=" + std::to_string(sub.indexOffset) + "-" + std::to_string(sub.indexOffset + sub.indexCount) +
                        ", material=" + (matPath.empty() ? "(default)" : matPath) + " [" + matStatus + "]");
                }
            }
            
            // Warn about mismatches
            if (submeshCount > materialSlotCount && materialSlotCount > 0) {
                HP_LOG(Warning, "  WARNING: More submeshes (" + std::to_string(submeshCount) + 
                    ") than material slots (" + std::to_string(materialSlotCount) + 
                    "). Some sections will use fallback material.");
            }
        }
    }
    HP_LOG(Info, "=== End Multi-Material Debug Info ===");
#endif

    auto lastTime = std::chrono::high_resolution_clock::now();
    std::array<bool, 3> uiMousePressed = {false, false, false};

    // The engine's graphics settings screen: opened by a "GraphicsSettings" input action when the project maps
    // one, by Lua Graphics.openSettings() or by a game module (graphicsOpenSettings).
    HUI::GraphicsSettingsMenu graphicsMenu;
    HUI::CursorMode cursorBeforeMenu = HUI::CursorMode::Game;
    std::array<bool, 7> menuKeysDown{};
    const auto applyGraphics = [&] {
        std::vector<std::string> messages;
        graphics.request.settingOverrides.clear(); // the player's choice replaces the command line's
        const std::vector<std::string> restart = Hephaestus::ApplyGraphicsChoice(graphics, frameRenderer, messages);
        for (const std::string& setting : restart) messages.push_back("Graphics setting " + setting + " changes when the game restarts");
        for (const std::string& message : messages) HP_LOG(Warning, message);
    };
    const auto openGraphicsMenu = [&] {
        using namespace Hephaestus;
        const RendererQualitySettings now = frameRenderer.GetQuality();
        nlohmann::json& always = graphics.request.user.always; // holds in every visual quality
        std::vector<HUI::GraphicsSettingsRow> rows;
        std::vector<std::string> profiles = {"Low", "Medium", "High", "Ultra"};
        if (graphics.profile == kCustomQualityProfile) profiles.push_back("Custom");
        int profile = 0;
        while (profile + 1 < static_cast<int>(profiles.size()) && graphics.profile != kQualityProfiles[profile]) ++profile;
        rows.push_back({"Visual quality", profiles, profile, [&](int i) {
                            graphics.profile = graphics.request.user.profile = kQualityProfiles[i];
                            applyGraphics();
                        }});
        // As UpscalingModes(); a scale no mode has shows as the last entry and stays until another is chosen.
        std::vector<std::string> modes = {"Native", "Native + anti-aliasing", "Quality (67%)", "Balanced (58%)", "Performance (50%)", "Dynamic"};
        const UpscalingMode* currentMode = UpscalingModeOf(now);
        const int mode = currentMode ? static_cast<int>(currentMode - UpscalingModes().data()) : static_cast<int>(modes.size());
        if (!currentMode) modes.push_back(std::to_string(std::lround(now.renderScale * 100.0)) + "%");
        rows.push_back({"Resolution", modes, mode, [&](int i) {
                            if (i >= static_cast<int>(UpscalingModes().size())) return;
                            SetUpscalingMode(always, UpscalingModes()[static_cast<size_t>(i)]);
                            applyGraphics();
                        }});
        // Only upscalers that can run here are offered.
        std::vector<Upscaler> upscalers = {Upscaler::Engine, Upscaler::Fsr1};
        std::vector<std::string> names = {"Hephaestus", "AMD FSR 1"};
        if (frameRenderer.GetUpscalingStatus().fsr3Available) {
            upscalers.push_back(Upscaler::Fsr3);
            names.push_back("AMD FSR 3.1");
        }
        const auto current = std::find(upscalers.begin(), upscalers.end(), now.upscaler);
        rows.push_back({"Upscaler", names, current == upscalers.end() ? 0 : static_cast<int>(current - upscalers.begin()),
                        [&, upscalers](int i) {
                            always["upscaler"] = static_cast<uint32_t>(upscalers[static_cast<size_t>(i)]);
                            applyGraphics();
                        }});
        static const uint32_t kRates[] = {30, 40, 60, 90, 120, 144};
        int rate = 2;
        for (int i = 0; i < 6; ++i) {
            if (now.targetFps == kRates[i]) rate = i;
        }
        rows.push_back({"Dynamic target", {"30 fps", "40 fps", "60 fps", "90 fps", "120 fps", "144 fps"}, rate, [&](int i) {
                            always["targetFps"] = kRates[i];
                            applyGraphics();
                        }});
        static const int kShares[] = {33, 50, 58, 67, 75, 85};
        int share = 1;
        for (int i = 0; i < 6; ++i) {
            if (std::lround(now.minimumRenderScale * 100.0) == kShares[i]) share = i;
        }
        rows.push_back({"Dynamic minimum", {"33%", "50%", "58%", "67%", "75%", "85%"}, share, [&](int i) {
                            always["minimumRenderScale"] = kShares[i] / 100.0;
                            applyGraphics();
                        }});
        cursorBeforeMenu = uiSystem.GetCursorMode();
        graphicsMenu.Open(uiSystem, uiContext.GetLayoutSize(), std::move(rows));
        HP_LOG(Info, "Graphics settings opened");
        uiSystem.SetCursorMode(HUI::CursorMode::UI);
    };
    const auto closeGraphicsMenu = [&] {
        graphicsMenu.Close(uiSystem);
        uiSystem.SetCursorMode(cursorBeforeMenu);
    };
    bool graphicsMenuRequested = false;
#if HEPHAESTUS_GAME_SCRIPTING
    luaEngine.SetOpenGraphicsSettingsCallback([&graphicsMenuRequested] { graphicsMenuRequested = true; });
    pluginScripts.SetOpenGraphicsSettingsCallback([&graphicsMenuRequested] { graphicsMenuRequested = true; });
#endif
    double lastCursorX = 0.0;
    double lastCursorY = 0.0;
    bool hasLastCursorPosition = false;
    bool recreateSwapchain = false;

    Hephaestus::FrameRenderConfig renderConfig{};
    renderConfig.isEditorMode = false;
    renderConfig.isPlaying = true;
    renderConfig.shadingMode = Hephaestus::ViewShadingMode::Lit;
    renderConfig.renderSkybox = true;
    renderConfig.renderShadows = true;
    renderConfig.renderGizmo = false;
    renderConfig.renderBillboards = false;
    renderConfig.renderOutlines = false;
    renderConfig.renderGrid = false;

#if HEPHAESTUS_RUNTIME_AUTOMATION
    std::unique_ptr<Hephaestus::Runtime::PackagedAutomation> packagedAutomation;
#endif

    auto reportPhysicsError = [&](const std::exception& e) {
        physicsFailed = true;
        Bootstrap::ShowFatalError("Physics Error",
            std::string("The physics simulation failed and the game must close:\n") + e.what());
        glfwSetWindowShouldClose(window, GLFW_TRUE);
    };

#if HEPHAESTUS_GAME_SCRIPTING
    auto reloadSceneAtSafePoint = [&]() {
        if (!sceneReloadRequested) return false;
        sceneReloadRequested = false;
        sceneReloadProcessing = true;
        Hephaestus::SceneLifecycleTrace trace("reload", scene.GetName());
        // Scene.load names a project path; Scene.reload rebuilds the current scene from its file.
        fs::path sourcePath = fs::u8path(scene.GetSourceAssetPath());
        if (!pendingScenePath.empty()) {
            sourcePath = fs::u8path(pendingScenePath);
            if (sourcePath.is_relative()) {
                sourcePath = (!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot) / sourcePath;
            }
            pendingScenePath.clear();
        }
        // A scene read ahead (a cinematic's next scene) is activated as it is; any other is read now. Either way it
        // is read into a separate scene first, so a file that fails leaves the running scene untouched.
        std::shared_ptr<Scene> staged = scenePreparation.Take(sourcePath);
        const bool prepared = staged != nullptr;
        if (!staged) staged = std::make_shared<Scene>();
        std::string reloadError;
        scenePreparation.CancelAll(); // what was read ahead for the scene being left is not needed now
        if (!prepared && (sourcePath.empty() || !SceneSerializer::Deserialize(*staged, sourcePath, reloadError))) {
            if (reloadError.empty()) reloadError = "current scene has no authored source asset";
            sceneReloadFailed = true;
            HP_LOG(Error, "Cannot load scene from '" + sourcePath.string() + "': " + reloadError);
            Bootstrap::ShowFatalError("Scene Restart Error",
                "Cannot reload the current authored scene:\n" + reloadError);
            sceneReloadProcessing = false;
            return true;
        }

        luaEngine.OnSimulationStopped();
        pluginScripts.OnSimulationStopped();
        cppScripts.DestroyScripts();
        characterControllers.Clear();
        physicsSystem.ClearAllBodies();
        physicsSystem.ClearAccumulator();
        audioEngine.StopAll();
        uiSystem.ClearScreens();
        uiSystem.SetCursorMode(HUI::CursorMode::Game);
        uiContext.ClearQueuedMouseEvents();
        uiRenderer.Reset();
        inputSystem.ResetTransientState();
        renderScene.Reset(); // the scene is rebuilt below: render records and their history start over

        scene.TakeContents(*staged);
        HP_LOG(Info, std::string(prepared ? "Activated the scene read ahead: " : "Loaded scene: ") + sourcePath.string());

        construction.Update(scene);
        quietMeshLog = true; // a line per mesh cost 50 ms of a scene change; failures are still logged
        loadSceneMeshes();
        quietMeshLog = false;
        scenePreparing = true;
        holdPicture = true;
        scenePreparingFrames = 0;
        sceneWarmedUp = false;
        sceneComplete = false;
        scenePreparingSince = std::chrono::steady_clock::now();
        preloadedScene.clear();
        upcomingPrepared.clear();
        const fs::path characterRoot = !g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot;
        Hephaestus::CharacterRuntime::BindScene(scene, characterRoot, &frameRenderer.Meshes());
        prepareSceneRendering();
        upcomingRecords.Reset(); // kept until here, so the materials it prepared stay for the scene now active
        luaEngine.OnSimulationStarted();
        cppScripts.AwakeScripts();
        if (!physicsFailed && g_Config.physicsEnabled) {
            try {
                physicsSystem.PrepareSceneBodies(scene);
            } catch (const std::exception& e) {
                sceneReloadProcessing = false;
                reportPhysicsError(e);
                return true;
            }
        }
        HP_LOG(Info, "Gameplay scene restarted: " + scene.GetSourceAssetPath());
        sceneReloadProcessing = false;
        return true;
    };
#endif

    auto simulateGameplayFrame = [&](float simulationDeltaTime) {
        if (sceneReloadFailed) return;
        inputSystem.BeginFrame();
        for (int key = GLFW_KEY_SPACE; key <= GLFW_KEY_LAST; ++key) {
            const int state = glfwGetKey(window, key);
            inputSystem.SetKeyState(key, state == GLFW_PRESS || state == GLFW_REPEAT);
        }
        for (int button = 0; button <= GLFW_MOUSE_BUTTON_LAST; ++button) {
            inputSystem.SetMouseButtonState(
                button, glfwGetMouseButton(window, button) == GLFW_PRESS);
        }

        double cursorX = 0.0;
        double cursorY = 0.0;
        glfwGetCursorPos(window, &cursorX, &cursorY);
        inputSystem.SetMousePosition(cursorX, cursorY);
        inputSystem.AddMouseDelta(
            hasLastCursorPosition ? cursorX - lastCursorX : 0.0,
            hasLastCursorPosition ? cursorY - lastCursorY : 0.0);
        lastCursorX = cursorX;
        lastCursorY = cursorY;
        hasLastCursorPosition = true;
        inputSystem.AddScrollDelta(g_ScrollDeltaX, g_ScrollDeltaY);
        for (const uint32_t codepoint : g_TypedCodepoints) inputSystem.AddTypedCodepoint(codepoint);
        g_TypedCodepoints.clear();
        g_ScrollDeltaX = 0.0;
        g_ScrollDeltaY = 0.0;

        Hephaestus::PollGlfwGamepad(inputSystem);

        uiContext.SetDeltaTimeSeconds(simulationDeltaTime);

        Hephaestus::SimulationStepContext step;
        step.scene = &scene;
        step.audio = &audioEngine;
        step.input = &inputSystem;
        step.menuOpen = graphicsMenu.IsOpen();
        step.fixedStep = !g_Config.benchmark.csvPath.empty() && g_Config.benchmark.fixedStep > 0.0f;
        step.holdTimelines = sceneWarmup;
        step.physics = physicsFailed || !g_Config.physicsEnabled ? nullptr : &physicsSystem;
        step.cppScripts = &cppScripts;
        step.onPhysicsError = reportPhysicsError;
#if HEPHAESTUS_GAME_SCRIPTING
        step.lua = &luaEngine;
        step.pluginScripts = &pluginScripts;
        step.reloadAtSafePoint = reloadSceneAtSafePoint;
#endif
        if (!Hephaestus::RunSimulationStep(step, simulationDeltaTime)) return;

        uiSystem.Update(uiContext);
#if HEPHAESTUS_RUNTIME_AUTOMATION
        if (packagedAutomation) packagedAutomation->NoteUIUpdated();
#endif
    };

#if HEPHAESTUS_RUNTIME_AUTOMATION
    if (g_Config.automationEnabled) {
        const fs::path captureRoot = !g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot;
        packagedAutomation = std::make_unique<Hephaestus::Runtime::PackagedAutomation>(
            scene, inputSystem, uiSystem, uiContext, joltPhysicsEngine, physicsSystem, characterControllers,
            frameRenderer, captureRoot.generic_string(), g_Config.projectName,
            [&simulateGameplayFrame](float fixedDt) { simulateGameplayFrame(fixedDt); });
        if (!packagedAutomation->Start(g_Config.automationPort)) {
            HP_LOG(Warning, "Runtime automation was enabled but the MCP endpoint failed to start");
        }
    }
#endif

    Hephaestus::FrameBenchmark benchmark;
    if (!g_Config.benchmark.csvPath.empty()) {
        std::string error;
        if (benchmark.Begin(g_Config.benchmark, error)) {
            HP_LOG(Info, "Benchmark recording to " + g_Config.benchmark.csvPath.string());
        } else {
            HP_LOG(Error, "Benchmark not started: " + error);
        }
    }

    // ── Main Loop ─────────────────────────────────
    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();

        if (g_FramebufferResized || recreateSwapchain) {
            g_FramebufferResized = false;
            recreateSwapchain = false;
            try {
                vkDeviceWaitIdle(vkdev.device);
                swap.Recreate(window);
                frameRenderer.OnResize(swap.extent.width, swap.extent.height);
            } catch (const std::exception& e) {
                HP_LOG(Error, std::string("Failed to recreate swapchain: ") + e.what());
                Bootstrap::ShowFatalError("Renderer Error",
                    std::string("Failed to recreate the swapchain:\n") + e.what());
                break;
            }
        }

        // Calculate wall-clock delta for realtime gameplay and host rendering.
        auto currentTime = std::chrono::high_resolution_clock::now();
        float deltaTime = std::chrono::duration<float>(currentTime - lastTime).count();
        lastTime = currentTime;
        // The renderer's paced interval is when frames are shown; this clock also counts the last frame's CPU work.
        if (frameRenderer.PacedFrameSeconds() > 0.0) {
            deltaTime = static_cast<float>(frameRenderer.PacedFrameSeconds());
        }
        if (scenePreparing) {
            deltaTime = 0.0f; // nothing runs, and no benchmark frame or capture time counts, until the scene is ready
        } else if (benchmark.Active()) {
            deltaTime = benchmark.GameDelta(deltaTime);
        }
        // Offline export: until the last frame's picture is written, frames are drawn again with no time passing.
        static bool benchmarkDone = false;  // the benchmark or export recorded its last frame
        const bool exportWaiting = !g_Config.exportDir.empty() && frameRenderer.HasPendingScreenshots();
        if (exportWaiting) deltaTime = 0.0f;
        if (!g_Config.exportDir.empty() && benchmark.Active() && !exportWaiting && !benchmarkDone) {
            // Frames keep their number in the whole export (frame N is N / fps seconds in), so a part re-exported
            // with --export-from drops in among the others.
            static uint32_t exportFrame = 0;
            const uint32_t frame = exportFrame++;
            if (frame >= static_cast<uint32_t>(std::lround(g_Config.exportFrom * g_Config.exportFps))) {
                char name[32];
                std::snprintf(name, sizeof name, "frame_%05u.png", frame);
                Hephaestus::ScreenshotRequests::Instance().Request(
                    {(std::filesystem::path(g_Config.exportDir) / name).string(), exportWidth});
            }
        }
        static double captureClock = 0.0;
        captureClock += deltaTime;
        std::erase_if(g_Config.captures, [](const auto& capture) {
            if (captureClock < capture.first) return false;
            Hephaestus::ScreenshotRequests::Instance().Request({capture.second, 0});
            return true;
        });
        uiContext.SetViewportSize({static_cast<float>(swap.extent.width), static_cast<float>(swap.extent.height)});

#if HEPHAESTUS_RUNTIME_AUTOMATION
        if (packagedAutomation) {
            packagedAutomation->Tick();
        }
#endif

        double cursorX = 0.0;
        double cursorY = 0.0;
        glfwGetCursorPos(window, &cursorX, &cursorY);
        const HUI::UIVec2 mousePos{static_cast<float>(cursorX), static_cast<float>(cursorY)};
        uiContext.QueueMouseMove(mousePos);

        const int mouseButtons[3] = {GLFW_MOUSE_BUTTON_LEFT, GLFW_MOUSE_BUTTON_RIGHT, GLFW_MOUSE_BUTTON_MIDDLE};
        for (int i = 0; i < 3; ++i) {
            const bool pressed = glfwGetMouseButton(window, mouseButtons[i]) == GLFW_PRESS;
            if (pressed && !uiMousePressed[static_cast<size_t>(i)]) {
                uiContext.QueueMousePress(mousePos, mouseButtons[i]);
            } else if (!pressed && uiMousePressed[static_cast<size_t>(i)]) {
                uiContext.QueueMouseRelease(mousePos, mouseButtons[i]);
            }
            uiMousePressed[static_cast<size_t>(i)] = pressed;
        }

        // The graphics settings screen: its action toggles it; arrows, Enter and Escape (or a pad's d-pad, A and B)
        // move through it while it is open.
        {
            constexpr int kKeys[7] = {GLFW_KEY_UP, GLFW_KEY_DOWN, GLFW_KEY_LEFT, GLFW_KEY_RIGHT, GLFW_KEY_ENTER, GLFW_KEY_ESCAPE, 0};
            constexpr int kPad[7] = {GLFW_GAMEPAD_BUTTON_DPAD_UP, GLFW_GAMEPAD_BUTTON_DPAD_DOWN, GLFW_GAMEPAD_BUTTON_DPAD_LEFT,
                                     GLFW_GAMEPAD_BUTTON_DPAD_RIGHT, GLFW_GAMEPAD_BUTTON_A, GLFW_GAMEPAD_BUTTON_B, -1};
            std::array<bool, 7> pressed{};
            for (size_t k = 0; k < 6; ++k) {
                const bool down = inputSystem.IsKeyDownRaw(kKeys[k]) || inputSystem.IsGamepadButtonDownRaw(kPad[k]);
                pressed[k] = down && !menuKeysDown[k];
                menuKeysDown[k] = down;
            }
            const bool toggle = graphicsMenuRequested ||
                                (inputSystem.HasAction("GraphicsSettings") && inputSystem.IsActionPressed("GraphicsSettings"));
            graphicsMenuRequested = false;
            // A scene change clears the UI screens, the menu's too.
            if (graphicsMenu.IsOpen() && !uiSystem.FindScreenByName("EngineGraphicsSettings")) closeGraphicsMenu();
            if (graphicsMenu.IsOpen()) {
                const bool close = toggle || pressed[5] ||
                                   graphicsMenu.Navigate(pressed[1] - pressed[0], pressed[3] - pressed[2], pressed[4]);
                if (close) closeGraphicsMenu();
            } else if (toggle) {
                openGraphicsMenu();
            }
        }

        bool realtimeSimulation = true;
#if HEPHAESTUS_RUNTIME_AUTOMATION
        realtimeSimulation = !packagedAutomation || packagedAutomation->IsRealtime();
#endif
        if (scenePreparing) {
            frameRenderer.SetUploadBudgetMs(1.0e9); // behind a black frame: upload as fast as it can
        } else if (realtimeSimulation) {
            simulateGameplayFrame(deltaTime);
        } else {
            // Keep host-side UI clock frozen too; gameplay/HUI updates are
            // delivered by explicit step_frames calls while in manual mode.
            uiContext.SetDeltaTimeSeconds(0.0f);
        }

        uiRenderer.Reset();
        uiSystem.Render(uiRenderer);
        if (const auto* cinematic = Hephaestus::GetCinematicState(scene)) {
            HUI::DrawCinematicOverlay(*cinematic, uiRenderer, uiContext.GetLayoutSize());
        }
        if (scenePreparing && !holdPicture) {
            HUI::UIDrawRectCommand black;
            black.rect = {0.0f, 0.0f, uiContext.GetLayoutSize().x, uiContext.GetLayoutSize().y};
            black.fillColor = HUI::UIColor::Black();
            black.zOrder = 1 << 30;
            uiRenderer.DrawRect(black);
        }

        if (realtimeSimulation) {
            physicsSystem.ApplyRenderInterpolation(scene);
        }

        // Follow the active CameraComponent after LateUpdate and before render.
        // Camera.setPosition / setRotation write that entity when one exists.
        SyncGameCameraFromActiveComponent(gameCamera);

        // Submit the renderer-independent HUI command list to the Vulkan overlay
        // backend; the frame renderer consumes it during RenderFrame().
        Hephaestus::HephaestusUI::SubmitHUICommands(frameRenderer, uiRenderer.GetDrawCommands());

        // Synchronization point: gameplay, animation and render interpolation are done for this frame.
        renderScene.Synchronize(scene, frameRenderer.SceneSyncOptions(/*editorData=*/false));
        // A scene change keeps the last picture while the next scene prepares: its resources are loaded and its scripts
        // start without a frame being drawn (no black flash between a cinematic's scenes, no half-loaded frame).
        bool rendered = true;
        if (scenePreparing && holdPicture) {
            frameRenderer.PumpResources(&renderScene, renderConfig);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } else {
            rendered = frameRenderer.RenderFrame(&renderScene, gameCamera.ToRenderCamera(), renderConfig, deltaTime);
        }
        physicsSystem.RestoreSimulationPoses(scene);
        // Meshes that finished loading: the scene's renderers learn their submesh counts.
        for (const size_t handle : frameRenderer.Meshes().TakeLoaded()) {
            const MeshGPU* mesh = frameRenderer.Meshes().GetMesh(handle);
            const int submeshes = mesh && !mesh->submeshes.empty() ? static_cast<int>(mesh->submeshes.size()) : 1;
            for (auto entity : scene.GetEntitiesWith<MeshRendererComponent>()) {
                auto& renderer = scene.GetRegistry().get<MeshRendererComponent>(entity);
                if (renderer.meshHandle == handle) renderer.submeshCount = submeshes;
            }
        }
        if (scenePreparing && rendered && ++scenePreparingFrames >= 2) {
            const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - scenePreparingSince).count();
            if (sceneWarmedUp) {
                // One more black frame after the warm-up, so the first frame shown starts from a normal frame time.
                scenePreparing = false;
                sceneWarmedUp = false;
                holdPicture = false;
            } else if (frameRenderer.PendingResources() == 0 && !sceneComplete) {
                prepareSceneRendering();
                sceneComplete = true;
            } else if (frameRenderer.PendingResources() == 0 || waited > 60.0) {
                // Scripts and game modules start now (their first-use work stays behind the black frame); timelines,
                // and with them a cinematic's clock and music, start on the first frame shown.
                sceneWarmup = true;
                simulateGameplayFrame(0.0f);
                sceneWarmup = false;
                sceneWarmedUp = scenePreparingFrames > 0; // not when a script changed scenes meanwhile
                frameRenderer.SetUploadBudgetMs(4.0);
                const std::string note = "Scene ready after " + std::to_string(waited) + " s (" +
                                         std::to_string(frameRenderer.PendingResources()) + " resources still loading)";
                if (waited > 60.0) HP_LOG(Warning, note);
                else HP_LOG(Info, note);
            }
        }
        // A cinematic's next scene is prepared while it plays, so the change to it does not wait for loading.
        if (!scenePreparing) {
            if (const auto* cinematic = Hephaestus::GetCinematicState(scene);
                cinematic && !cinematic->upcomingScene.empty() && cinematic->upcomingScene != preloadedScene) {
                preloadedScene = cinematic->upcomingScene;
                fs::path nextPath = fs::u8path(preloadedScene);
                if (nextPath.is_relative()) nextPath = (!g_ProjectRoot.empty() ? g_ProjectRoot : g_RuntimeRoot) / nextPath;
                // Read on a worker (a scene file can take 100 ms), its models' files found there too; its models are
                // requested when it is read, and its materials prepared a little each frame (below).
                const std::string name = preloadedScene;
                scenePreparation.Prepare(nextPath, [&, name, nextPath, resolveMeshFile](Scene& upcoming) -> std::function<void(Scene&)> {
                    auto meshFiles = std::make_shared<std::vector<std::pair<std::string, fs::path>>>();
                    std::unordered_set<std::string> seen;
                    for (auto entity : upcoming.GetEntitiesWith<MeshRendererComponent>()) {
                        const auto& renderer = upcoming.GetRegistry().get<MeshRendererComponent>(entity);
                        const std::string& key = renderer.meshAssetPath;
                        if (key.empty() || IsRuntimeGeneratedVisual(renderer) || key.rfind("builtin://", 0) == 0 ||
                            HasNativeExtension(key, ".hescene") || !seen.insert(key).second) {
                            continue;
                        }
                        fs::path file = resolveMeshFile(key, true);
                        if (!file.empty()) meshFiles->emplace_back(key, std::move(file));
                    }
                    return [&, name, meshFiles, nextPath](Scene& upcoming) {
                        for (const auto& [key, file] : *meshFiles) frameRenderer.Meshes().RequestStaticMesh(key, file);
                        for (auto entity : upcoming.GetEntitiesWith<MeshRendererComponent>()) {
                            auto& renderer = upcoming.GetRegistry().get<MeshRendererComponent>(entity);
                            const size_t handle = frameRenderer.Meshes().GetMeshHandle(renderer.meshAssetPath);
                            if (handle != SIZE_MAX) renderer.meshHandle = handle; // records without a mesh have no materials
                        }
                        upcomingRecords.Synchronize(upcoming, frameRenderer.SceneSyncOptions(/*editorData=*/false));
                        upcomingPrepared = nextPath;
                        upcomingNext = 0;
                        HP_LOG(Info, "Preparing the next scene " + name + " (" + std::to_string(meshFiles->size()) + " models)");
                    };
                });
            }
            if (!upcomingPrepared.empty()) {
                // The scene is still held by the preparation until it becomes active (or is cancelled).
                if (scenePreparation.Peek(upcomingPrepared)) {
                    upcomingNext = frameRenderer.RequestSceneResources(upcomingRecords, upcomingNext, 2.0);
                    if (upcomingNext == SIZE_MAX) upcomingPrepared.clear();
                } else {
                    upcomingPrepared.clear();
                }
            }
        }
        scenePreparation.Poll();
        if (rendered && benchmark.Active()) {
            // Cinematic playback figures: the music's lead over the picture's own clock, and camera cuts.
            static entt::entity lastCinematicCamera = entt::null;
            if (const Hephaestus::CinematicState* cinematic = Hephaestus::GetCinematicState(scene)) {
                const Hephaestus::CinematicCameraOverride* view = Hephaestus::GetCinematicCamera(scene);
                const entt::entity camera = view ? view->camera : entt::null;
                benchmark.NoteCinematic(cinematic->audioDrift, camera != lastCinematicCamera && lastCinematicCamera != entt::null);
                lastCinematicCamera = camera;
            }
        }
        if (rendered && benchmark.Active() && !scenePreparing && !exportWaiting && !benchmarkDone &&
            !benchmark.Record(frameRenderer.GetLastFrameStats().sample, frameRenderer.LatestGpuSample(), deltaTime)) {
            benchmarkDone = true;
        }
        // An export also waits for its last frame's picture.
        if (benchmarkDone && (g_Config.exportDir.empty() || !frameRenderer.HasPendingScreenshots())) {
            glfwSetWindowShouldClose(window, GLFW_TRUE);
        }
        if (!rendered) {
            if (frameRenderer.HasDeviceLost()) {
                HP_LOG(Error, "Vulkan device lost; stopping the game loop");
                Bootstrap::ShowFatalError("Renderer Error",
                    "The Vulkan device was lost. The game must close.");
                break;
            }
            recreateSwapchain = true;
        }
    }

    if (benchmark.Active()) {
        HP_LOG(Info, benchmark.Finish(g_Config.scenePath + " at " + std::to_string(swap.extent.width) + "x" +
                                      std::to_string(swap.extent.height) + ", " +
                                      frameRenderer.Profile().name + " " + graphics.profile + ", vsync " +
                                      (g_Config.vsync ? "on" : "off") + ", " + vkdev.DescribeCapabilities()));
        // Material textures as the GPU holds them (allocation sizes), by format.
        std::map<std::string, std::pair<size_t, size_t>> byFormat; // format -> count, bytes
        size_t prepared = 0, total = 0;
        for (const auto& texture : frameRenderer.MaterialTextures()) {
            auto& entry = byFormat[Hephaestus::TextureFormatName(texture.format)];
            ++entry.first;
            entry.second += texture.gpuBytes;
            total += texture.gpuBytes;
            prepared += texture.prepared ? 1 : 0;
        }
        std::string line = "Material textures: " + std::to_string(total / (1024 * 1024)) + " MB on the GPU, " +
                           std::to_string(prepared) + " prepared;";
        for (const auto& [format, entry] : byFormat) {
            line += " " + format + " " + std::to_string(entry.first) + " (" + std::to_string(entry.second / (1024 * 1024)) + " MB)";
        }
        HP_LOG(Info, line);
    }

    // ── Cleanup ───────────────────────────────────
    HP_LOG(Info, "Shutting down...");
    
#if HEPHAESTUS_RUNTIME_AUTOMATION
    if (packagedAutomation) {
        packagedAutomation->Stop();
    }
#endif

    vkDeviceWaitIdle(vkdev.device);
    cppScripts.Shutdown();
    g_GameCameraPtr = nullptr;
    g_GameScenePtr = nullptr;
    frameRenderer.Shutdown();
    swap.Cleanup();
    vkdev.Cleanup();
    vkDestroyInstance(instance, nullptr);
    
    glfwDestroyWindow(window);
    glfwTerminate();

    Bootstrap::Shutdown();
    
    return physicsFailed ? 1 : 0;
}

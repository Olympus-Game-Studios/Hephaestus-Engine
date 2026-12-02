#pragma once

#include "Build/EditorProblem.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Hephaestus::Build {

enum class BuildConfiguration {
    Development,
    Release
};

enum class BuildAction {
    Validate,
    Package,
    PackageAndRun,
    Clean
};

struct WindowSettings {
    std::string title;
    int width = 1280;
    int height = 720;
    bool fullscreen = false;
    bool resizable = true;
    bool vsync = true;
};

struct FileSizeEntry {
    std::string path;
    std::uintmax_t bytes = 0;
};

using LogCallback = std::function<void(const std::string&)>;
using ProgressCallback = std::function<void(float, const std::string&)>;
using CancellationCallback = std::function<bool()>;

struct BuildRequest {
    std::filesystem::path projectRoot;
    std::filesystem::path engineRoot;
    std::filesystem::path runtimeSearchRoot;
    std::filesystem::path outputRoot;
    std::string productName;
    std::string version = "0.1.0";
    std::string company;
    std::string engineVersion = "unknown";
    std::string startupScene;
    std::string inputProfile = "assets/input/Default.heinput";
    std::string renderQuality = "High";  // default visual quality tier; players can change it in game
    std::string upscaling = "Native";    // default resolution mode (UpscaleMode name), likewise
    std::string upscaler = "Engine";     // default upscaler (Upscaler name), likewise
    std::string targetFps = "60";        // what Dynamic resolution holds
    std::string dynamicMin = "50";       // Dynamic's range, percent of each side
    std::string dynamicMax = "100";
    std::string meshDetail = "Fine";     // how far simpler mesh versions may stray on screen (MeshDetailPixels)
    WindowSettings window;
    BuildConfiguration configuration = BuildConfiguration::Development;
    BuildAction action = BuildAction::Package;
    bool validateFirst = true;
    bool createZip = false;
    bool prepareMeshLevels = true;  // run the staged game's --cook-mesh-lods (off only for tests with a stand-in player)
    bool reportUnusedAssets = false;
    bool incremental = true;
    bool clean = false;
    bool enableRuntimeAutomation = false;
    bool physicsEnabled = true;
    std::filesystem::path applicationIcon;
    // Models and images that have a native asset ship only as the asset (and its cooked data) when this is on; their
    // sources stay in the project. Off by default: game modules and plugins may open files by paths they build.
    bool leaveOutImportedSources = false;
    // Project-relative files or folders (a trailing "/") that always ship as they are, whatever is left out.
    std::vector<std::string> runtimeFiles;
    // Prepares (block-compresses) one texture for the package: the project's source file, its use (a TextureUsage
    // name: Colour, TangentNormal, ObjectNormal, Mask; or Environment for a sky's HDRI, prepared for every quality
    // tier), and its copy in the package, beside which the prepared one is written. The editor gives TextureBuild's (CookPackagedTexture); without one, games decode source textures.
    std::function<bool(const std::filesystem::path& source, const std::string& usage,
                       const std::filesystem::path& staged, std::string& error)> prepareTexture;
    LogCallback onLog;
    ProgressCallback onProgress;
    CancellationCallback isCancelled;
};

struct BuildResult {
    bool success = false;
    bool cancelled = false;
    std::filesystem::path outputPath;
    std::filesystem::path executablePath;
    std::vector<EditorProblem> problems;
    std::vector<std::string> logSummary;
    std::uintmax_t packageBytes = 0;
    std::vector<FileSizeEntry> largestFiles;
};

inline const char* ToString(BuildConfiguration configuration) {
    return configuration == BuildConfiguration::Release ? "Release" : "Development";
}

} // namespace Hephaestus::Build

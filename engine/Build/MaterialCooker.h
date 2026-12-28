#pragma once

#include "Build/BuildTypes.h"
#include "Build/EditorProblem.h"
#include "Material/MaterialCompatibility.h"
#include "UI/MaterialEditor/MaterialShaderGenerator.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace Hephaestus::Build {

struct MaterialCookRequest {
    /// The program kinds (MaterialProgramKind bits) the package's renderers draw with (MaterialProgramsFor). Renderers
    /// share them: Standard Performance draws Standard Fidelity's raster programs, so a package for both is no larger
    /// than one for Fidelity (docs/universal-rendering/MATERIAL_COOKING_ARCHITECTURE.md).
    uint32_t programs = uint32_t(MaterialProgramKind::Raster) | uint32_t(MaterialProgramKind::RayTraced);
    /// The staged package content: every .hematerial under it is cooked in place. Its `.hemshader` files (copied from
    /// the project and plugins) are the editor's programs; each is replaced by the material's bindings, with its
    /// program written once to kCookedMaterialProgramDirectory.
    std::filesystem::path content;
    /// The previous package's content, whose cooked programs are reused (no compile) when their key matches; optional.
    std::filesystem::path previousContent;
    /// Staged folder -> the folder it was copied from. Materials and editor programs under a staged folder are read
    /// from its source (the same bytes): on-access antivirus scans a just-copied file when it is first opened, measured
    /// at ~1.7 ms a file, most of a no-compile cook. Optional; everything is still written under content.
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> sources;
    /// triangle.frag and its includes, as shipped with the runtime being packaged (`<runtime>/shaders/source`).
    std::filesystem::path shaderSourceDirectory;
    /// Release: a material that cannot be cooked, or whose program cannot be verified, fails the package.
    bool release = false;
    CancellationCallback isCancelled;
    ProgressCallback onProgress;
};

struct MaterialCookStats {
    std::size_t materials = 0;      ///< material documents read
    std::size_t needPrograms = 0;   ///< materials whose graph needs a compiled program
    std::size_t compiled = 0;       ///< programs compiled (glslang) during this cook
    std::size_t reused = 0;         ///< programs taken from this cook, the editor's file or the previous package
    std::size_t reusedPrevious = 0; ///< of reused: from the previous package
    std::size_t programs = 0;       ///< distinct program files written
    std::size_t staleEditorFiles = 0; ///< editor .hemshader files missing or out of date (not used as shipped)
    std::size_t removedFiles = 0;   ///< .hemshader files no material needs (not shipped)
    std::uintmax_t programBytes = 0;
    std::uintmax_t bindingBytes = 0;
    double milliseconds = 0.0;
    double compileMs = 0.0;
};

struct MaterialCookResult {
    bool success = false;
    bool cancelled = false;
    MaterialCookStats stats;
    std::vector<EditorProblem> problems;
    std::string summary; ///< one line for build logs
};

/// Cooks every material under request.content. Deterministic: the same materials, shader sources
/// and compiler give the same bytes. A program is compiled only when no equal one is known (this cook, the editor's
/// file when its hashes match, the previous package); parameter values and texture paths are bindings, never a reason
/// to compile.
MaterialCookResult CookMaterials(const MaterialCookRequest& request);

/// A project material whose compiled program an older engine, or another engine branch, wrote.
struct OutdatedMaterialProgram {
    std::filesystem::path material;
    std::filesystem::file_time_type materialTime; ///< of the graph below
    MaterialEditor::MaterialShaderGenerationResult generated; ///< its graph as this version generates it
};
/// Every material under root whose `.hemshader` has another interface version than this engine writes. Packages under
/// root are left alone. Reads material graphs, so it runs where node plugins are loaded and stay loaded.
std::vector<OutdatedMaterialProgram> FindOutdatedMaterialPrograms(const std::filesystem::path& root);
/// Compiles one again and replaces its `.hemshader`, unless the material was saved meanwhile. Any thread. False, with
/// the reason, when it cannot: the old file is kept.
bool RebuildMaterialProgram(const OutdatedMaterialProgram& outdated,
                            const std::filesystem::path& shaderSourceDirectory, std::string& outError);

} // namespace Hephaestus::Build

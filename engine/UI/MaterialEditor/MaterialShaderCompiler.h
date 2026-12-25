#pragma once

#include "../../Material/MaterialGraph.h"
#include "MaterialShaderGenerator.h"
#include "../../Assets/CompiledMaterialShader.h"

#include <filesystem>
#include <string>
#include <vector>

namespace MaterialEditor {

struct MaterialShaderCompileResult {
    bool ok = false;
    std::vector<std::string> diagnostics;
    Hephaestus::CompiledMaterialShader shader;
};

/// False when this tool was built without glslang (HEPHAESTUS_MATERIAL_SHADER_COMPILER).
bool MaterialShaderCompilerAvailable();

/// Bumped when the compiler's own behaviour changes (options, preamble, targets) without its sources changing, so
/// every program built by the previous behaviour is rebuilt: it is part of each program's surfaceHash.
inline constexpr int kStandardMaterialCompilerVersion = 1;
/// This compiler and its glslang version, e.g. "standard-material-compiler 1; glslang 16.6.0".
std::string StandardMaterialCompilerIdentity();
/// The surfaceHash a program compiled now against these sources would get; 0 when the sources are missing or this
/// tool has no compiler.
std::uint64_t StandardMaterialSurfaceHash(const std::filesystem::path& shaderSourceDirectory);

/// The folder holding triangle.frag and its includes that the build copies to `shaders/source`, found beside the
/// running editor; empty if not found. Defined in HephaestusEditorCore: packaging uses the runtime's own sources.
std::filesystem::path FindMaterialShaderSourceDirectory();

/// Compiles the graph into triangle.frag's raster and ray-traced-shadow builds. The program (SPIR-V) is compiled only
/// when no program with the same graph code and surface shader sources is known: reusable (typically the file being
/// replaced) or one compiled earlier in this process. Parameter values and texture paths are bindings, filled in
/// without compiling.
MaterialShaderCompileResult CompileMaterialGraph(const Graph& graph, const std::filesystem::path& shaderSourceDirectory,
                                                 const Hephaestus::CompiledMaterialShader* reusable = nullptr);
/// The same from already generated Standard GLSL (GenerateMaterialShader). Without rayTraced only the raster build is
/// made; a reused program may still have both.
MaterialShaderCompileResult CompileMaterialShader(const MaterialShaderGenerationResult& generated,
                                                  const std::filesystem::path& shaderSourceDirectory,
                                                  const Hephaestus::CompiledMaterialShader* reusable = nullptr,
                                                  bool rayTraced = true);

/// Programs compiled with glslang, and programs reused instead, since the process started.
struct MaterialShaderCompileStats {
    std::uint64_t compiled = 0;
    std::uint64_t reused = 0;
    double compileMs = 0.0; ///< total glslang time (both builds)
};
MaterialShaderCompileStats GetMaterialShaderCompileStats();

} // namespace MaterialEditor

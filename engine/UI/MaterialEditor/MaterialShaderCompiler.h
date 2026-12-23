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

/// False when the editor was built without glslang (HEPHAESTUS_MATERIAL_SHADER_COMPILER).
bool MaterialShaderCompilerAvailable();

/// The folder holding triangle.frag and its includes that the build copies to `shaders/source`; empty if not found.
std::filesystem::path FindMaterialShaderSourceDirectory();

/// Compiles the graph into triangle.frag's raster and ray-traced-shadow builds. The program (SPIR-V) is compiled only
/// when no program with the same graph code and surface shader sources is known: reusable (typically the file being
/// replaced) or one compiled earlier in this process. Parameter values and texture paths are bindings, filled in
/// without compiling.
MaterialShaderCompileResult CompileMaterialGraph(const Graph& graph, const std::filesystem::path& shaderSourceDirectory,
                                                 const Hephaestus::CompiledMaterialShader* reusable = nullptr);
/// The same from already generated Standard GLSL (GenerateMaterialShader).
MaterialShaderCompileResult CompileMaterialShader(const MaterialShaderGenerationResult& generated,
                                                  const std::filesystem::path& shaderSourceDirectory,
                                                  const Hephaestus::CompiledMaterialShader* reusable = nullptr);

/// Programs compiled with glslang, and programs reused instead, since the process started.
struct MaterialShaderCompileStats {
    std::uint64_t compiled = 0;
    std::uint64_t reused = 0;
    double compileMs = 0.0; ///< total glslang time (both builds)
};
MaterialShaderCompileStats GetMaterialShaderCompileStats();

} // namespace MaterialEditor

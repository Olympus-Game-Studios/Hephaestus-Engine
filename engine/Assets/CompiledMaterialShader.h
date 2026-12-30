#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Hephaestus {

/// Bumped whenever the surface contract a compiled graph is built against changes (shaders/triangle.frag,
/// material_common.glsl, MaterialUBO); a file outside the versions read below is ignored and the material draws with
/// the standard surface until the editor compiles it again. Version 2 (A4.7) reads runtime parameters from the
/// material's parameter block; version 1 programs bake them and still draw unchanged. Version 3 adds baked lightmaps,
/// texture layers, multiply blending and a 512-entry texture array, and version 4 longer layers (stretch, highlight
/// alphas) and lights that add to baked light; older programs still draw materials that use none of them, and address
/// only the first kOldMaterialTextureSlots textures. Version 5 adds camera-following probe grids, traced and
/// screen-space reflections; version 4 programs draw as before, without those. Version 6 adds area lights, surface
/// detail and the texture mip bias of upscaled views; version 5 programs draw without those.
inline constexpr std::uint32_t kMaterialShaderInterfaceVersion = 6;
inline constexpr std::uint32_t kOldestMaterialShaderInterfaceVersion = 1;
/// The first version whose programs evaluate lightmaps, layers and multiply blending as they are laid out now.
inline constexpr std::uint32_t kLayeredMaterialShaderInterfaceVersion = 4;
/// The first version whose programs read MaterialUBO::surfaceDetail; to older ones that word is another field.
inline constexpr std::uint32_t kSurfaceDetailInterfaceVersion = 6;
/// Texture array size programs before that version were compiled with.
inline constexpr std::uint32_t kOldMaterialTextureSlots = 128;

/// A material graph compiled into its own copy of the surface fragment shader, saved beside the material as
/// `<name>.hemshader` so packaged games need no shader compiler. Two parts: the program (sourceHash and SPIR-V),
/// which depends only on what shapes the generated code and is shared by every material with the same program; and
/// the material's bindings (textures, parameter values), which change without compiling
/// (docs/universal-rendering/MATERIAL_PARAMETER_ARCHITECTURE.md).
struct CompiledMaterialShader {
    std::uint32_t interfaceVersion = kMaterialShaderInterfaceVersion;
    std::uint64_t sourceHash = 0;           ///< hash of the generated graph source: the program's identity
    /// Hash of the surface shader sources it was compiled against (from version 2; 0 when unknown), so a program is reused
    /// only for the same graph code and the same engine shaders.
    std::uint64_t surfaceHash = 0;
    struct Texture {
        std::string path;    ///< portable path
        bool linear = false; ///< data such as normals or masks, sampled without sRGB decoding
        bool operator==(const Texture&) const = default;
    };
    std::vector<Texture> textures;          ///< in MaterialUBO::graphTextureSlots order
    /// A runtime parameter (Float, Bool, Color, Vector2 Parameter nodes): one vec4 of the material's block.
    struct Parameter {
        std::uint32_t node = 0;       ///< the parameter node's stable id in the material's graph
        std::uint32_t components = 1; ///< 1–4; unused components are 0
        std::array<float, 4> value{};
        bool operator==(const Parameter&) const = default;
    };
    std::vector<Parameter> parameters;      ///< block order; empty for version 1 programs (values baked)
    std::vector<std::uint32_t> spirv;       ///< triangle.frag with the graph
    std::vector<std::uint32_t> spirvRayTraced; ///< the RAY_TRACED_SHADOWS build, for GPUs with ray queries
};

/// `Foo.hematerial` -> `Foo.hemshader`.
std::filesystem::path CompiledMaterialShaderPath(const std::filesystem::path& materialPath);

/// Writes the material's bindings and, unless both SPIR-V builds are empty, its program. A file with no SPIR-V (cooked
/// packages, A4.8) names its program by sourceHash and surfaceHash; the program is stored once, beside every other
/// cooked program (WriteCompiledMaterialProgram).
bool WriteCompiledMaterialShader(const std::filesystem::path& path, const CompiledMaterialShader& shader,
                                 std::string& outError);

/// False when the file is missing, malformed or built for an interface version this build does not read. A file that
/// stores its program separately loads it from programDirectory (cooked packages: `<content>/shaders/materials`); it
/// fails, saying so, when the directory is not given or the program is missing, malformed or for other hashes.
bool ReadCompiledMaterialShader(const std::filesystem::path& path, CompiledMaterialShader& outShader,
                                std::string& outError, const std::filesystem::path& programDirectory = {});

/// The interface version a `.hemshader` was written for, readable or not; empty when it is missing or not such a file.
std::optional<std::uint32_t> CompiledMaterialShaderInterfaceVersion(const std::filesystem::path& path);

/// Where cooked packages keep their programs, relative to the content root.
inline constexpr const char* kCookedMaterialProgramDirectory = "shaders/materials";
/// `<sourceHash>-<surfaceHash>.hemprogram` (16 hex digits each): one file per program, shared by every material using it.
std::string CompiledMaterialProgramFileName(const CompiledMaterialShader& shader);
/// The program part of shader (interface version, hashes and both SPIR-V builds), for a cooked package.
bool WriteCompiledMaterialProgram(const std::filesystem::path& path, const CompiledMaterialShader& shader,
                                  std::string& outError);
/// Fills shader's SPIR-V from a program file; false unless the file holds shader's interface version and hashes.
bool ReadCompiledMaterialProgram(const std::filesystem::path& path, CompiledMaterialShader& shader,
                                 std::string& outError);

/// FNV-1a, stable across runs and platforms.
std::uint64_t HashMaterialShaderSource(const std::string& source);

/// The identity a renderer shares a loaded program (and its pipelines) under: graph code, engine shader sources and
/// interface version. Parameter values, textures and render state are bindings and never change it. Equal keys are
/// confirmed by comparing SPIR-V before sharing (EngineFrameRenderer::bindMaterialProgram).
std::uint64_t MaterialProgramKey(const CompiledMaterialShader& shader);

} // namespace Hephaestus

#include "MaterialShaderCompiler.h"

#include "MaterialShaderGenerator.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <fstream>
#include <iterator>
#include <mutex>

#if HEPHAESTUS_MATERIAL_SHADER_COMPILER
#include <glslang/build_info.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>
#endif

namespace MaterialEditor {
namespace {

constexpr const char* kSurfaceShader = "triangle.frag";
constexpr const char* kGraphInclude = "material_graph.glsl";

bool ReadText(const std::filesystem::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

/// Hash of triangle.frag and every .glsl beside it (its includes), in name order, and of the compiler that builds them
/// (StandardMaterialCompilerIdentity): what a program is compiled against and with.
std::uint64_t SurfaceSourceHash(const std::filesystem::path& directory, const std::string& surfaceSource) {
    std::vector<std::filesystem::path> includes;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        if (entry.path().extension() == ".glsl") includes.push_back(entry.path());
    }
    std::sort(includes.begin(), includes.end());
    std::string all = StandardMaterialCompilerIdentity() + '\0' + surfaceSource;
    std::string text;
    for (const std::filesystem::path& include : includes) {
        if (include.filename() == kGraphInclude) continue;
        all += '\0' + include.filename().string() + '\0';
        if (ReadText(include, text)) all += text;
    }
    return Hephaestus::HashMaterialShaderSource(all);
}

struct CachedProgram {
    std::uint64_t sourceHash = 0;
    std::uint64_t surfaceHash = 0;
    std::vector<std::uint32_t> spirv;
    std::vector<std::uint32_t> spirvRayTraced;
};

/// Programs compiled in this process, most recent last. shortcut: a fixed count (each holds two SPIR-V builds, about
/// 0.3 MB); an editing session revisits a handful of programs, so 32 is enough until a measured session needs more.
constexpr size_t kProgramCacheSize = 32;
std::mutex g_compileMutex;
std::deque<CachedProgram> g_programs;
MaterialShaderCompileStats g_stats;

#if HEPHAESTUS_MATERIAL_SHADER_COMPILER

class Process {
public:
    Process() { glslang::InitializeProcess(); }
    ~Process() { glslang::FinalizeProcess(); }
};

class Includer final : public glslang::TShader::Includer {
public:
    Includer(std::filesystem::path directory, std::string graphSource)
        : m_directory(std::move(directory)), m_graphSource(std::move(graphSource)) {}

    IncludeResult* includeLocal(const char* headerName, const char*, size_t) override {
        auto* text = new std::string();
        const std::string name = headerName ? headerName : "";
        if (name == kGraphInclude) {
            *text = m_graphSource;
        } else if (name.find("..") != std::string::npos || !ReadText(m_directory / name, *text)) {
            delete text;
            return nullptr;
        }
        return new IncludeResult(name, text->data(), text->size(), text);
    }

    IncludeResult* includeSystem(const char* headerName, const char* includerName, size_t depth) override {
        return includeLocal(headerName, includerName, depth);
    }

    void releaseInclude(IncludeResult* result) override {
        if (result) {
            delete static_cast<std::string*>(result->userData);
            delete result;
        }
    }

private:
    std::filesystem::path m_directory;
    std::string m_graphSource;
};

bool CompileVariant(const std::string& surfaceSource, const std::filesystem::path& directory,
                    const std::string& graphSource, bool rayTraced, std::vector<std::uint32_t>& outSpirv,
                    std::vector<std::string>& diagnostics) {
    static Process process;
    glslang::TShader shader(EShLangFragment);
    const char* text = surfaceSource.c_str();
    const char* name = kSurfaceShader;
    shader.setStringsWithLengthsAndNames(&text, nullptr, &name, 1);
    shader.setPreamble(rayTraced ? "#define MATERIAL_GRAPH\n#define RAY_TRACED_SHADOWS\n" : "#define MATERIAL_GRAPH\n");
    shader.setEnvInput(glslang::EShSourceGlsl, EShLangFragment, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, rayTraced ? glslang::EShTargetVulkan_1_2 : glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, rayTraced ? glslang::EShTargetSpv_1_4 : glslang::EShTargetSpv_1_0);
    Includer includer(directory, graphSource);
    const auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
    if (!shader.parse(GetDefaultResources(), 460, false, messages, includer)) {
        diagnostics.push_back(shader.getInfoLog());
        return false;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages)) {
        diagnostics.push_back(program.getInfoLog());
        return false;
    }
    outSpirv.clear();
    glslang::GlslangToSpv(*program.getIntermediate(EShLangFragment), outSpirv);
    return !outSpirv.empty();
}

#endif

} // namespace

std::string StandardMaterialCompilerIdentity() {
#if HEPHAESTUS_MATERIAL_SHADER_COMPILER
    return "standard-material-compiler " + std::to_string(kStandardMaterialCompilerVersion) + "; glslang " +
           std::to_string(GLSLANG_VERSION_MAJOR) + "." + std::to_string(GLSLANG_VERSION_MINOR) + "." +
           std::to_string(GLSLANG_VERSION_PATCH) + GLSLANG_VERSION_FLAVOR;
#else
    return "standard-material-compiler " + std::to_string(kStandardMaterialCompilerVersion) + "; no compiler";
#endif
}

std::uint64_t StandardMaterialSurfaceHash(const std::filesystem::path& shaderSourceDirectory) {
#if HEPHAESTUS_MATERIAL_SHADER_COMPILER
    std::string surfaceSource;
    if (shaderSourceDirectory.empty() || !ReadText(shaderSourceDirectory / kSurfaceShader, surfaceSource)) return 0;
    return SurfaceSourceHash(shaderSourceDirectory, surfaceSource);
#else
    (void)shaderSourceDirectory;
    return 0;
#endif
}

bool MaterialShaderCompilerAvailable() {
#if HEPHAESTUS_MATERIAL_SHADER_COMPILER
    return true;
#else
    return false;
#endif
}

MaterialShaderCompileStats GetMaterialShaderCompileStats() {
    std::lock_guard lock(g_compileMutex);
    return g_stats;
}

MaterialShaderCompileResult CompileMaterialGraph(const Graph& graph, const std::filesystem::path& shaderSourceDirectory,
                                                 const Hephaestus::CompiledMaterialShader* reusable) {
    return CompileMaterialShader(GenerateMaterialShader(graph), shaderSourceDirectory, reusable);
}

MaterialShaderCompileResult CompileMaterialShader(const MaterialShaderGenerationResult& generated,
                                                  const std::filesystem::path& shaderSourceDirectory,
                                                  const Hephaestus::CompiledMaterialShader* reusable, bool rayTraced) {
    MaterialShaderCompileResult result;
    if (!generated.ok) {
        result.diagnostics = generated.diagnostics;
        return result;
    }
    const std::string graphSource = BuildMaterialGraphSource(generated);
    result.shader.sourceHash = Hephaestus::HashMaterialShaderSource(graphSource);
    for (const GeneratedSamplerBinding& sampler : generated.samplers) {
        result.shader.textures.push_back({sampler.resourcePath, sampler.linear});
    }
    result.shader.parameters = generated.parameters;

#if HEPHAESTUS_MATERIAL_SHADER_COMPILER
    std::string surfaceSource;
    if (shaderSourceDirectory.empty() || !ReadText(shaderSourceDirectory / kSurfaceShader, surfaceSource)) {
        result.diagnostics.push_back("The engine's surface shader source (shaders/source/triangle.frag) is missing, "
                                     "so the material cannot be compiled.");
        return result;
    }
    Hephaestus::CompiledMaterialShader& shader = result.shader;
    shader.surfaceHash = SurfaceSourceHash(shaderSourceDirectory, surfaceSource);
    std::lock_guard lock(g_compileMutex);
    if (reusable && reusable->interfaceVersion == shader.interfaceVersion && reusable->sourceHash == shader.sourceHash &&
        reusable->surfaceHash == shader.surfaceHash && !reusable->spirv.empty() &&
        (!rayTraced || !reusable->spirvRayTraced.empty())) {
        shader.spirv = reusable->spirv;
        shader.spirvRayTraced = reusable->spirvRayTraced;
        ++g_stats.reused;
        result.ok = true;
        return result;
    }
    const auto cached = std::find_if(g_programs.begin(), g_programs.end(), [&](const CachedProgram& program) {
        return program.sourceHash == shader.sourceHash && program.surfaceHash == shader.surfaceHash &&
               (!rayTraced || !program.spirvRayTraced.empty());
    });
    if (cached != g_programs.end()) {
        shader.spirv = cached->spirv;
        shader.spirvRayTraced = cached->spirvRayTraced;
        ++g_stats.reused;
        result.ok = true;
        return result;
    }
    const auto start = std::chrono::steady_clock::now();
    result.ok = CompileVariant(surfaceSource, shaderSourceDirectory, graphSource, false, shader.spirv,
                               result.diagnostics) &&
                (!rayTraced || CompileVariant(surfaceSource, shaderSourceDirectory, graphSource, true,
                                              shader.spirvRayTraced, result.diagnostics));
    ++g_stats.compiled;
    g_stats.compileMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (result.ok) {
        if (g_programs.size() >= kProgramCacheSize) g_programs.pop_front();
        g_programs.push_back({shader.sourceHash, shader.surfaceHash, shader.spirv, shader.spirvRayTraced});
    }
#else
    (void)shaderSourceDirectory;
    (void)reusable;
    result.diagnostics.push_back("This editor was built without a shader compiler, so per-pixel material graphs "
                                 "cannot be compiled.");
#endif
    return result;
}

} // namespace MaterialEditor

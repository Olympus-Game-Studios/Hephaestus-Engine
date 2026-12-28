// A4.8 material cooking: deterministic, incremental, deduplicated Standard programs; stale, missing, corrupt and
// outdated cooked data; parameter values that never compile.
#include "Assets/CompiledMaterialShader.h"
#include "Build/MaterialCooker.h"
#include "Material/MaterialGraph.h"
#include "UI/MaterialEditor/MaterialAssetSerializer.h"
#include "UI/MaterialEditor/MaterialShaderCompiler.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>

using namespace MaterialEditor;
using namespace Hephaestus::Build;
namespace fs = std::filesystem;
using Hephaestus::CompiledMaterialShader;

namespace {

bool Check(bool condition, const std::string& message) {
    if (!condition) std::cerr << "[FAIL] " << message << "\n";
    return condition;
}

std::string ReadFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void WriteFile(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

// Every file under root, relative path -> bytes.
std::map<std::string, std::string> Snapshot(const fs::path& root) {
    std::map<std::string, std::string> files;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file()) files[entry.path().lexically_relative(root).generic_string()] = ReadFile(entry.path());
    }
    return files;
}

std::size_t CountPrograms(const fs::path& content) {
    const fs::path directory = content / Hephaestus::kCookedMaterialProgramDirectory;
    if (!fs::exists(directory)) return 0;
    return static_cast<std::size_t>(std::distance(fs::directory_iterator(directory), fs::directory_iterator{}));
}

bool HasProblem(const MaterialCookResult& result, const std::string& code, const std::string& asset = {}) {
    return std::any_of(result.problems.begin(), result.problems.end(), [&](const EditorProblem& problem) {
        return problem.code == code && (asset.empty() || problem.assetPath == asset);
    });
}

// UV tiled by a runtime Vector2 Parameter, sampled, tinted by a ConstantVec3: a per-pixel graph needing a program.
Graph TiledGraph(Float3 tiling, Float3 tint) {
    Graph graph;
    Node& output = graph.CreateNode(NodeType::MaterialOutput);
    const std::vector<PinID> outputs = output.inputs;
    const PinID uvOut = graph.CreateNode(NodeType::TexCoord).outputs[0];
    Node& tilingNode = graph.CreateNode(NodeType::TextureTilingOffset);
    const std::vector<PinID> tilingIn = tilingNode.inputs;
    const PinID tilingOut = tilingNode.outputs[0];
    Node& scale = graph.CreateNode(NodeType::Vector2Parameter);
    scale.color = tiling;
    const PinID scaleOut = scale.outputs[0];
    Node& sample = graph.CreateNode(NodeType::TextureSample);
    sample.resourcePath = "assets/textures/bark.png";
    const std::vector<PinID> sampleIn = sample.inputs;
    const PinID sampleRgb = sample.outputs[1];
    Node& constant = graph.CreateNode(NodeType::ConstantVec3);
    constant.color = tint;
    const PinID tintOut = constant.outputs[0];
    Node& multiply = graph.CreateNode(NodeType::Multiply);
    const std::vector<PinID> multiplyIn = multiply.inputs;
    const PinID multiplyOut = multiply.outputs[0];
    graph.CreateLink(uvOut, tilingIn[0]);
    graph.CreateLink(scaleOut, tilingIn[1]);
    graph.CreateLink(tilingOut, sampleIn[0]);
    graph.CreateLink(sampleRgb, multiplyIn[0]);
    graph.CreateLink(tintOut, multiplyIn[1]);
    graph.CreateLink(multiplyOut, outputs[0]);
    graph.SetHasSourceGraph(true);
    return graph;
}

// Sets the "color" of the first node of a type in a saved material.
void EditNodeColor(const fs::path& material, const std::string& type, Float3 value) {
    nlohmann::json root = nlohmann::json::parse(ReadFile(material));
    for (auto& node : root["graph"]["nodes"]) {
        if (node.value("type", "") == type) {
            node["color"] = {value.x, value.y, value.z};
            break;
        }
    }
    WriteFile(material, root.dump(2));
}

MaterialCookResult Cook(const fs::path& content, const fs::path& shaders, const fs::path& previous = {},
                        bool release = false) {
    MaterialCookRequest request;
    request.content = content;
    request.previousContent = previous;
    request.shaderSourceDirectory = shaders;
    request.release = release;
    return CookMaterials(request);
}

fs::path Stage(const fs::path& source, const fs::path& stage) {
    fs::remove_all(stage);
    fs::copy(source, stage, fs::copy_options::recursive);
    return stage;
}

} // namespace

// The key a renderer shares programs and their pipeline sets under (A5.1): bindings never change it, the program's
// graph code, engine shaders and interface do.
bool ProgramKeyTests() {
    bool ok = true;
    CompiledMaterialShader a;
    a.sourceHash = 0x1234;
    a.surfaceHash = 0x5678;
    CompiledMaterialShader b = a;
    b.parameters.push_back({7, 4, {1.0f, 0.5f, 0.25f, 1.0f}});
    b.textures.push_back({"textures/rock.png", false});
    ok &= Check(Hephaestus::MaterialProgramKey(a) == Hephaestus::MaterialProgramKey(b),
                "parameter values and textures share the program key (and its pipelines)");
    CompiledMaterialShader graph = a;
    graph.sourceHash = 0x1235;
    CompiledMaterialShader surface = a;
    surface.surfaceHash = 0x5679;
    CompiledMaterialShader version = a;
    version.interfaceVersion = a.interfaceVersion + 1;
    ok &= Check(Hephaestus::MaterialProgramKey(graph) != Hephaestus::MaterialProgramKey(a),
                "different graph code is another program");
    ok &= Check(Hephaestus::MaterialProgramKey(surface) != Hephaestus::MaterialProgramKey(a),
                "a changed engine shader include is another program");
    ok &= Check(Hephaestus::MaterialProgramKey(version) != Hephaestus::MaterialProgramKey(a),
                "another binding interface is another program");
    return ok;
}

int main() {
    if (!ProgramKeyTests()) return 1;
    const fs::path root = fs::temp_directory_path() / "hephaestus_material_cook_tests";
    fs::remove_all(root);
    const fs::path shaders = FindMaterialShaderSourceDirectory();
    if (!MaterialShaderCompilerAvailable() || shaders.empty()) {
        std::cout << "Material cook tests skipped: no shader compiler or shader sources\n";
        return 0;
    }
    bool ok = true;
    std::string error;

    // The project as the editor saved it: A and B share a graph with different parameter values, C has another tint
    // constant (another program), Flat has no graph, Orphan.hemshader belongs to no material.
    const fs::path source = root / "source";
    const fs::path materials = source / "assets" / "materials";
    fs::create_directories(materials);
    const auto save = [&](const std::string& name, const Graph& graph) {
        std::vector<std::string> diagnostics;
        const bool saved = SaveMaterialAssetCompat(materials / (name + ".hematerial"), MaterialComponent{}, name, graph,
                                                   {}, error, &diagnostics);
        std::string why = error;
        for (const std::string& line : diagnostics) why += "\n" + line;
        ok &= Check(saved && fs::exists(materials / (name + ".hemshader")), "editor saves and compiles " + name + ": " +
                                                                                 why);
    };
    save("A", TiledGraph({4.0f, 2.0f, 0.0f}, {1.0f, 0.5f, 0.25f}));
    save("B", TiledGraph({8.0f, 1.0f, 0.0f}, {1.0f, 0.5f, 0.25f}));
    save("C", TiledGraph({4.0f, 2.0f, 0.0f}, {0.2f, 0.9f, 0.3f}));
    WriteFile(materials / "Flat.hematerial", R"({"name":"Flat","albedo":[0.5,0.5,0.5]})");
    fs::copy_file(materials / "A.hemshader", materials / "Orphan.hemshader");
    CompiledMaterialShader editorA;
    ok &= Check(Hephaestus::ReadCompiledMaterialShader(materials / "A.hemshader", editorA, error), "editor file reads");

    // 1. Full cook from the editor's files: nothing compiles, two programs, bindings only, the orphan is dropped.
    const fs::path first = Stage(source, root / "first");
    const MaterialCookResult cooked = Cook(first, shaders);
    ok &= Check(cooked.success, "first cook succeeds: " + cooked.summary);
    ok &= Check(cooked.stats.materials == 4 && cooked.stats.needPrograms == 3, "three of four materials need programs");
    ok &= Check(cooked.stats.compiled == 0 && cooked.stats.reused == 3 && cooked.stats.staleEditorFiles == 0,
                "up-to-date editor programs are reused, not compiled: " + cooked.summary);
    ok &= Check(cooked.stats.programs == 2 && CountPrograms(first) == 2,
                "A and B share one program file; C has its own");
    ok &= Check(cooked.stats.removedFiles == 1 && !fs::exists(first / "assets/materials/Orphan.hemshader") &&
                    !fs::exists(first / "assets/materials/Flat.hemshader"),
                "a compiled program no material needs is not shipped");
    // A package for Standard Performance alone carries no ray-traced programs; the material bindings are the same.
    {
        const fs::path rasterStage = Stage(source, root / "raster");
        MaterialCookRequest request;
        request.content = rasterStage;
        request.shaderSourceDirectory = shaders;
        request.programs = uint32_t(Hephaestus::MaterialProgramKind::Raster);
        const MaterialCookResult raster = CookMaterials(request);
        CompiledMaterialShader a;
        ok &= Check(raster.success && raster.stats.programs == 2 && raster.stats.compiled == 0,
                    "raster-only cook reuses the editor's programs: " + raster.summary);
        ok &= Check(Hephaestus::ReadCompiledMaterialShader(rasterStage / "assets/materials/A.hemshader", a, error,
                                                           rasterStage / Hephaestus::kCookedMaterialProgramDirectory) &&
                        a.spirv == editorA.spirv && a.spirvRayTraced.empty(),
                    "raster-only programs hold no ray-traced permutation: " + error);
    }
    const fs::path programs = first / Hephaestus::kCookedMaterialProgramDirectory;
    {
        CompiledMaterialShader bindings;
        std::string separateError;
        ok &= Check(!Hephaestus::ReadCompiledMaterialShader(first / "assets/materials/A.hemshader", bindings,
                                                            separateError) &&
                        separateError.find("separately") != std::string::npos,
                    "cooked bindings say their program is stored separately when no folder is given");
        ok &= Check(Hephaestus::ReadCompiledMaterialShader(first / "assets/materials/A.hemshader", bindings, error,
                                                           programs) &&
                        bindings.spirv == editorA.spirv && bindings.spirvRayTraced == editorA.spirvRayTraced &&
                        !bindings.spirvRayTraced.empty(),
                    "cooked bindings load the shared program: raster and ray-traced-shadow permutations: " + error);
        ok &= Check(bindings.parameters.size() == 1 && bindings.parameters[0].value[0] == 4.0f,
                    "A keeps its own parameter value");
        CompiledMaterialShader b;
        ok &= Check(Hephaestus::ReadCompiledMaterialShader(first / "assets/materials/B.hemshader", b, error, programs) &&
                        b.parameters.size() == 1 && b.parameters[0].value[0] == 8.0f && b.spirv == bindings.spirv,
                    "B shares A's program with its own parameter value");
        ok &= Check(fs::file_size(first / "assets/materials/A.hemshader") * 20 < fs::file_size(materials / "A.hemshader"),
                    "bindings are a small fraction of a whole compiled file");
    }

    // 2. Deterministic: the same inputs cook to the same bytes.
    const fs::path second = Stage(source, root / "second");
    ok &= Check(Cook(second, shaders).success && Snapshot(second) == Snapshot(first), "cooking is deterministic");

    // 3. Incremental from the previous package: no editor files at all, still nothing compiles.
    const fs::path third = Stage(source, root / "third");
    for (const char* name : {"A", "B", "C"}) fs::remove(third / "assets/materials" / (std::string(name) + ".hemshader"));
    const MaterialCookResult incremental = Cook(third, shaders, first);
    ok &= Check(incremental.success && incremental.stats.compiled == 0 && incremental.stats.reused == 3 &&
                    incremental.stats.reusedPrevious == 2,
                "the previous package's programs are reused when editor files are missing: " + incremental.summary);
    ok &= Check(incremental.stats.staleEditorFiles == 3 && HasProblem(incremental, "MATERIAL_SHADER_STALE"),
                "missing editor programs are reported");
    ok &= Check(Snapshot(third) == Snapshot(first), "an incremental cook gives the same package");

    // 4. A parameter value edited after the editor compiled: new bindings, no compile, same program.
    const fs::path fourth = Stage(source, root / "fourth");
    EditNodeColor(fourth / "assets/materials/B.hematerial", "Vector2Parameter", {16.0f, 3.0f, 0.0f});
    const MaterialCookResult parameter = Cook(fourth, shaders, first);
    CompiledMaterialShader b;
    ok &= Check(parameter.success && parameter.stats.compiled == 0 && parameter.stats.staleEditorFiles == 0 &&
                    CountPrograms(fourth) == 2,
                "a parameter value change compiles nothing: " + parameter.summary);
    ok &= Check(Hephaestus::ReadCompiledMaterialShader(fourth / "assets/materials/B.hemshader", b, error,
                                                       fourth / Hephaestus::kCookedMaterialProgramDirectory) &&
                    b.parameters.size() == 1 && b.parameters[0].value[0] == 16.0f && b.parameters[0].value[1] == 3.0f,
                "the cooked bindings carry the new parameter value");

    // 5. A constant edited outside the editor (stale editor file): only C compiles; A and B are untouched.
    const fs::path fifth = Stage(source, root / "fifth");
    EditNodeColor(fifth / "assets/materials/C.hematerial", "ConstantVec3", {0.7f, 0.1f, 0.1f});
    const MaterialCookResult structural = Cook(fifth, shaders);
    ok &= Check(structural.success && structural.stats.compiled == 1 && structural.stats.reused == 2,
                "a structural change recompiles only its material: " + structural.summary);
    ok &= Check(structural.stats.staleEditorFiles == 1 &&
                    HasProblem(structural, "MATERIAL_SHADER_STALE", "assets/materials/C.hematerial"),
                "the stale editor program is detected and reported");
    {
        const auto before = Snapshot(first), after = Snapshot(fifth);
        ok &= Check(before.at("assets/materials/A.hemshader") == after.at("assets/materials/A.hemshader") &&
                        before.at("assets/materials/B.hemshader") == after.at("assets/materials/B.hemshader"),
                    "unrelated materials cook to the same bytes");
        ok &= Check(CountPrograms(fifth) == 2, "the replaced program is not packaged");
    }

    // 6. The engine's material shaders (or the compiler) change: every program recompiles once, then is shared.
    const fs::path changedShaders = root / "shaders";
    fs::copy(shaders, changedShaders, fs::copy_options::recursive);
    WriteFile(changedShaders / "material_common.glsl", ReadFile(changedShaders / "material_common.glsl") + "\n// A4.8\n");
    ok &= Check(StandardMaterialSurfaceHash(changedShaders) != StandardMaterialSurfaceHash(shaders) &&
                    StandardMaterialSurfaceHash(shaders) == editorA.surfaceHash,
                "the surface hash covers the shader includes and matches the editor's compile");
    const fs::path sixth = Stage(source, root / "sixth");
    const MaterialCookResult surface = Cook(sixth, changedShaders, first);
    ok &= Check(surface.success && surface.stats.compiled == 2 && surface.stats.reused == 1 &&
                    surface.stats.reusedPrevious == 0 && surface.stats.staleEditorFiles == 3,
                "changed engine shaders recompile each program once and ignore older cooked data: " + surface.summary);

    // 7. Corrupt, missing, mismatched and outdated cooked data fail loudly, never silently draw something else.
    {
        const fs::path bindingsPath = first / "assets/materials/A.hemshader";
        CompiledMaterialShader bindings;
        Hephaestus::ReadCompiledMaterialShader(bindingsPath, bindings, error, programs);
        const fs::path programPath = programs / Hephaestus::CompiledMaterialProgramFileName(bindings);
        const std::string programBytes = ReadFile(programPath);
        CompiledMaterialShader loaded;
        std::string readError;

        WriteFile(programPath, programBytes.substr(0, programBytes.size() / 2));
        ok &= Check(!Hephaestus::ReadCompiledMaterialShader(bindingsPath, loaded, readError, programs) &&
                        readError.find("malformed") != std::string::npos,
                    "a truncated program is rejected: " + readError);
        fs::remove(programPath);
        ok &= Check(!Hephaestus::ReadCompiledMaterialShader(bindingsPath, loaded, readError, programs) &&
                        readError.find("Missing cooked material program") != std::string::npos,
                    "a missing program is reported: " + readError);
        CompiledMaterialShader c;
        Hephaestus::ReadCompiledMaterialShader(first / "assets/materials/C.hemshader", c, error, programs);
        fs::copy_file(programs / Hephaestus::CompiledMaterialProgramFileName(c), programPath);
        ok &= Check(!Hephaestus::ReadCompiledMaterialShader(bindingsPath, loaded, readError, programs) &&
                        readError.find("stale cooked data") != std::string::npos,
                    "another material's program under this name is rejected: " + readError);
        WriteFile(programPath, programBytes);

        std::string bindingBytes = ReadFile(bindingsPath);
        WriteFile(root / "truncated.hemshader", bindingBytes.substr(0, bindingBytes.size() - 3));
        ok &= Check(!Hephaestus::ReadCompiledMaterialShader(root / "truncated.hemshader", loaded, readError, programs),
                    "truncated bindings are rejected");
        const std::uint32_t future = 99;
        bindingBytes.replace(4, sizeof(future), reinterpret_cast<const char*>(&future), sizeof(future));
        WriteFile(root / "future.hemshader", bindingBytes);
        ok &= Check(!Hephaestus::ReadCompiledMaterialShader(root / "future.hemshader", loaded, readError, programs) &&
                        readError.find("another engine version") != std::string::npos,
                    "bindings from another interface version are rejected: " + readError);
    }

    // 8. A tool that cannot compile (no shader sources here): verified editor programs ship with a warning; a missing
    //    program fails a Release package, and a stale one cannot be shipped as current.
    {
        const fs::path noSources = root / "no-sources";
        fs::create_directories(noSources);
        const fs::path stage = Stage(source, root / "eighth");
        const MaterialCookResult unverified = Cook(stage, noSources);
        ok &= Check(unverified.success && HasProblem(unverified, "MATERIAL_COOK_UNVERIFIED") &&
                        CountPrograms(stage) == 2,
                    "editor programs whose graph matches ship unverified in Development: " + unverified.summary);
        const fs::path missing = Stage(source, root / "ninth");
        fs::remove(missing / "assets/materials/C.hemshader");
        const MaterialCookResult failed = Cook(missing, noSources, {}, true);
        ok &= Check(!failed.success && HasProblem(failed, "MATERIAL_COOK_FAILED", "assets/materials/C.hematerial"),
                    "a material without a program fails a Release package when nothing can compile");
        const fs::path stale = Stage(source, root / "tenth");
        EditNodeColor(stale / "assets/materials/C.hematerial", "ConstantVec3", {0.7f, 0.1f, 0.1f});
        const MaterialCookResult staleRelease = Cook(stale, noSources, {}, true);
        ok &= Check(!staleRelease.success && HasProblem(staleRelease, "MATERIAL_COOK_STALE_PROGRAM"),
                    "a stale program that cannot be recompiled fails a Release package");
    }

    // 9. A node this tool does not know (an unloaded plugin's): the editor's program ships, marked unverified.
    {
        const fs::path stage = Stage(source, root / "eleventh");
        nlohmann::json material = nlohmann::json::parse(ReadFile(stage / "assets/materials/C.hematerial"));
        for (auto& node : material["graph"]["nodes"]) {
            if (node.value("type", "") == "Multiply") node["type"] = "UnloadedPluginNode";
        }
        WriteFile(stage / "assets/materials/C.hematerial", material.dump(2));
        const MaterialCookResult plugin = Cook(stage, shaders);
        ok &= Check(plugin.success && HasProblem(plugin, "MATERIAL_COOK_UNVERIFIED", "assets/materials/C.hematerial") &&
                        fs::exists(stage / "assets/materials/C.hemshader"),
                    "a graph that cannot be regenerated keeps the editor's program, reported: " + plugin.summary);
    }

    // 10. Programs another engine version wrote: an older interface version, and the other branch's format 2 (no surface
    //     hash or parameters). The project's are compiled again; a package's under it are left alone.
    {
        const fs::path project = Stage(source, root / "twelfth");
        const fs::path folder = project / "assets/materials";
        fs::create_directories(project / "Builds/Game");
        fs::copy(first, project / "Builds/Game/Content", fs::copy_options::recursive);
        ok &= Check(FindOutdatedMaterialPrograms(project).empty(), "current programs are left alone");
        const auto rewriteVersion = [](const fs::path& path, std::uint32_t version) {
            std::string bytes = ReadFile(path);
            bytes.replace(4, sizeof(version), reinterpret_cast<const char*>(&version), sizeof(version));
            WriteFile(path, bytes);
        };
        rewriteVersion(folder / "A.hemshader", 3);
        rewriteVersion(project / "Builds/Game/Content/assets/materials/A.hemshader", 3);
        std::string foreign = ReadFile(folder / "C.hemshader").substr(0, 4);
        const auto put = [&foreign](auto value) { foreign.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
        put(std::uint32_t(2));
        put(std::uint64_t(7));                  // source hash
        put(std::uint32_t(0));                  // textures
        put(std::uint32_t(8));                  // SPIR-V words
        for (std::uint32_t word : {0x07230203u, 0x00010500u, 0u, 1u, 0u, 0u, 0u, 0u}) put(word);
        put(std::uint32_t(0));
        WriteFile(folder / "C.hemshader", foreign);
        CompiledMaterialShader read;
        std::string readError;
        ok &= Check(!Hephaestus::ReadCompiledMaterialShader(folder / "C.hemshader", read, readError) &&
                        readError.find("incompatible engine build") != std::string::npos,
                    "the other branch's file is refused with a reason: " + readError);

        const auto outdated = FindOutdatedMaterialPrograms(project);
        ok &= Check(outdated.size() == 2, "both outdated programs are found, the package's is not");
        for (const OutdatedMaterialProgram& material : outdated) {
            ok &= Check(RebuildMaterialProgram(material, shaders, readError), "it compiles again: " + readError);
        }
        ok &= Check(Snapshot(folder) == Snapshot(materials), "rebuilt files equal the ones a save writes");
        ok &= Check(FindOutdatedMaterialPrograms(project).empty(), "nothing is outdated afterwards");

        // Without its source graph, or saved meanwhile, the file is not replaced.
        rewriteVersion(folder / "A.hemshader", 3);
        const std::string kept = ReadFile(folder / "A.hemshader");
        auto stale = FindOutdatedMaterialPrograms(project);
        fs::last_write_time(folder / "A.hematerial", fs::last_write_time(folder / "A.hematerial") + std::chrono::seconds(2));
        ok &= Check(stale.size() == 1 && RebuildMaterialProgram(stale[0], shaders, readError) &&
                        ReadFile(folder / "A.hemshader") == kept,
                    "a material saved meanwhile keeps the file its save wrote");
        WriteFile(folder / "A.hematerial", R"({"name":"A","albedo":[1,1,1]})");
        stale = FindOutdatedMaterialPrograms(project);
        for (const OutdatedMaterialProgram& material : stale) {
            ok &= Check(!RebuildMaterialProgram(material, shaders, readError) && !readError.empty(),
                        "a program without its graph is reported, not replaced");
        }
        ok &= Check(ReadFile(folder / "A.hemshader") == kept, "its file is kept");
    }

    fs::remove_all(root);
    if (ok) std::cout << "Material cook tests passed.\n";
    return ok ? 0 : 1;
}

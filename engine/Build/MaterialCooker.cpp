#include "Build/MaterialCooker.h"

#include "Assets/CompiledMaterialShader.h"
#include "Material/MaterialAsset.h"
#include "Material/UniversalMaterial.h"
#include "UI/MaterialEditor/MaterialShaderCompiler.h"
#include "UI/MaterialEditor/MaterialShaderGenerator.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>

namespace Hephaestus::Build {
namespace {

namespace fs = std::filesystem;

std::string LowerExtension(const fs::path& path) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

std::uint64_t HashSpirv(const CompiledMaterialShader& shader) {
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto* words : {&shader.spirv, &shader.spirvRayTraced}) {
        const auto* bytes = reinterpret_cast<const unsigned char*>(words->data());
        for (std::size_t i = 0; i < words->size() * sizeof(std::uint32_t); ++i) {
            hash ^= bytes[i];
            hash *= 1099511628211ull;
        }
        hash ^= words->size();
    }
    return hash;
}

std::string Join(const std::vector<std::string>& lines) {
    std::string text;
    for (const std::string& line : lines) {
        if (!text.empty()) text += "\n";
        text += line;
    }
    return text;
}

constexpr std::size_t kListedStaleFiles = 20;

std::uintmax_t FileBytes(const fs::path& path) {
    std::error_code ec;
    const std::uintmax_t bytes = fs::file_size(path, ec);
    return ec ? 0 : bytes;
}

// Where a staged file's bytes can be read without first opening the staged copy (MaterialCookRequest::sources).
fs::path ReadPath(const MaterialCookRequest& request, const fs::path& staged) {
    for (const auto& [folder, source] : request.sources) {
        const fs::path relative = staged.lexically_relative(folder);
        if (relative.empty() || *relative.begin() == "..") continue;
        std::error_code ec;
        const fs::path original = source / relative;
        if (fs::is_regular_file(original, ec) && fs::file_size(original, ec) == fs::file_size(staged, ec) && !ec) {
            return original;
        }
    }
    return staged;
}

} // namespace

MaterialCookResult CookMaterials(const MaterialCookRequest& request) {
    const auto start = std::chrono::steady_clock::now();
    MaterialCookResult result;
    MaterialCookStats& stats = result.stats;
    const auto problem = [&result](ProblemSeverity severity, std::string code, std::string message,
                                   std::string detail, std::string asset, std::string action) {
        EditorProblem entry{severity, std::move(code), std::move(message), std::move(detail), std::move(asset)};
        if (!action.empty()) entry.actions.push_back(std::move(action));
        result.problems.push_back(std::move(entry));
    };
    const ProblemSeverity failure = request.release ? ProblemSeverity::Error : ProblemSeverity::Warning;

    std::vector<fs::path> materials;
    std::vector<fs::path> shaderFiles;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(request.content, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string extension = LowerExtension(it->path());
        if (extension == ".hematerial") materials.push_back(it->path());
        else if (extension == ".hemshader") shaderFiles.push_back(it->path());
    }
    if (ec) {
        problem(ProblemSeverity::Error, "MATERIAL_COOK_TRAVERSAL_FAILED", "Could not list the materials to cook",
                request.content.generic_string() + ": " + ec.message(), {}, {});
        return result;
    }
    std::sort(materials.begin(), materials.end());

    const fs::path programDirectory = request.content / kCookedMaterialProgramDirectory;
    const std::uint64_t surfaceHash = MaterialEditor::StandardMaterialSurfaceHash(request.shaderSourceDirectory);
    const bool canCompile = MaterialEditor::MaterialShaderCompilerAvailable() && surfaceHash != 0;
    const bool rayTraced = (request.programs & uint32_t(MaterialProgramKind::RayTraced)) != 0;
    std::unordered_map<std::string, std::uint64_t> programs; // file name -> SPIR-V hash
    std::set<fs::path> keptShaders;

    for (std::size_t index = 0; index < materials.size(); ++index) {
        if (request.isCancelled && request.isCancelled()) {
            result.cancelled = true;
            return result;
        }
        const fs::path& material = materials[index];
        if (request.onProgress) {
            request.onProgress(0.0F, "Cooking materials " + std::to_string(index + 1) + " / " +
                                         std::to_string(materials.size()));
        }
        ++stats.materials;
        MaterialAssetDocument document;
        std::string error;
        if (!ReadMaterialAsset(ReadPath(request, material), document, error)) continue; // reported by project validation
        LoweredMaterialGraph lowered;
        LowerMaterialAsset(document, nullptr, &lowered);
        if (!lowered.ir || !lowered.needsProgram) continue;
        ++stats.needPrograms;

        const std::string asset = material.lexically_relative(request.content).generic_string();
        const fs::path shaderPath = CompiledMaterialShaderPath(material);
        CompiledMaterialShader editor;
        std::string readError;
        const bool hasEditor =
            fs::exists(shaderPath, ec) && ReadCompiledMaterialShader(ReadPath(request, shaderPath), editor, readError);
        const MaterialEditor::MaterialShaderGenerationResult generated = MaterialEditor::GenerateMaterialShader(*lowered.ir);
        const std::uint64_t sourceHash =
            generated.ok ? HashMaterialShaderSource(MaterialEditor::BuildMaterialGraphSource(generated)) : 0;

        CompiledMaterialShader shader;
        if (!generated.ok) {
            // Typically a node whose plugin this tool has not loaded: ship what the editor compiled, said plainly.
            if (!hasEditor) {
                if (!readError.empty()) { // a graph without any file is reported by validation
                    problem(failure, "MATERIAL_COOK_FAILED",
                            "Material graph could not be regenerated and its compiled program cannot be read",
                            readError + "\n" + Join(generated.diagnostics), asset,
                            "Package from the editor with the plugins its nodes come from enabled, or fix the graph");
                }
                continue;
            }
            problem(ProblemSeverity::Warning, "MATERIAL_COOK_UNVERIFIED",
                    "Material graph could not be regenerated, so the editor's compiled program is packaged unverified",
                    Join(generated.diagnostics), asset,
                    "Package from the editor with the plugins its nodes come from enabled, or fix the graph");
            shader = std::move(editor);
        } else if (!canCompile) {
            if (!hasEditor) {
                problem(failure, "MATERIAL_COOK_FAILED", "Material needs a compiled program and none can be cooked",
                        MaterialEditor::MaterialShaderCompilerAvailable()
                            ? "The engine's surface shader sources were not found in " +
                                  request.shaderSourceDirectory.generic_string()
                            : "This packaging tool was built without a shader compiler",
                        asset, "Package from the editor, or save the material in the editor first");
                continue;
            }
            if (editor.sourceHash != sourceHash) {
                problem(failure, "MATERIAL_COOK_STALE_PROGRAM",
                        "Material graph changed since its program was compiled, and this tool cannot recompile it",
                        MaterialEditor::MaterialShaderCompilerAvailable()
                            ? "The engine's surface shader sources were not found in " +
                                  request.shaderSourceDirectory.generic_string()
                            : "This packaging tool was built without a shader compiler",
                        asset,
                        "Open and save the material in the editor, or package from the editor");
                if (request.release) continue;
            } else {
                problem(ProblemSeverity::Warning, "MATERIAL_COOK_UNVERIFIED",
                        "Material program matches its graph but could not be checked against the engine's shaders",
                        "This packaging tool cannot compile shaders", asset, "Package from the editor");
            }
            shader = std::move(editor);
        } else {
            // Reuse, in order: a program this cook already wrote, the editor's file, the previous package.
            CompiledMaterialShader candidate;
            candidate.sourceHash = sourceHash;
            candidate.surfaceHash = surfaceHash;
            const std::string name = CompiledMaterialProgramFileName(candidate);
            const CompiledMaterialShader* reusable = nullptr;
            bool fromPrevious = false;
            std::string ignored;
            if (programs.count(name) && ReadCompiledMaterialProgram(programDirectory / name, candidate, ignored)) {
                reusable = &candidate;
            } else if (hasEditor && editor.interfaceVersion == kMaterialShaderInterfaceVersion &&
                       editor.sourceHash == sourceHash && editor.surfaceHash == surfaceHash &&
                       (!rayTraced || !editor.spirvRayTraced.empty())) {
                reusable = &editor;
            } else if (!request.previousContent.empty() &&
                       ReadCompiledMaterialProgram(request.previousContent / kCookedMaterialProgramDirectory / name,
                                                   candidate, ignored)) {
                reusable = &candidate;
                fromPrevious = true;
            }
            const MaterialEditor::MaterialShaderCompileStats before = MaterialEditor::GetMaterialShaderCompileStats();
            MaterialEditor::MaterialShaderCompileResult compiled =
                MaterialEditor::CompileMaterialShader(generated, request.shaderSourceDirectory, reusable, rayTraced);
            const MaterialEditor::MaterialShaderCompileStats after = MaterialEditor::GetMaterialShaderCompileStats();
            if (!compiled.ok) {
                problem(failure, "MATERIAL_COOK_FAILED", "Material graph program failed to compile",
                        Join(compiled.diagnostics), asset, "Open the material in the editor to see where it fails");
                continue;
            }
            if (after.compiled > before.compiled) {
                ++stats.compiled;
                stats.compileMs += after.compileMs - before.compileMs;
            } else {
                ++stats.reused;
                if (fromPrevious && (!rayTraced || !candidate.spirvRayTraced.empty())) ++stats.reusedPrevious;
            }
            // Listed per material up to a limit: an engine shader change makes every editor program stale at once.
            if ((!hasEditor || editor.sourceHash != sourceHash || editor.surfaceHash != surfaceHash) &&
                ++stats.staleEditorFiles <= kListedStaleFiles) {
                problem(ProblemSeverity::Info, "MATERIAL_SHADER_STALE",
                        hasEditor ? "The editor's compiled program is out of date; the package has a freshly cooked one"
                                  : "Material has no compiled program in the project; the package has a cooked one",
                        !hasEditor ? std::string()
                        : editor.sourceHash != sourceHash
                            ? "Its graph changed after it was compiled"
                            : "The engine's material shaders or compiler changed after it was compiled",
                        asset, "Open and save the material in the editor so the editor draws the same program");
            }
            shader = std::move(compiled.shader);
        }

        if (!rayTraced) shader.spirvRayTraced.clear(); // no renderer of this package draws it

        // The program once per package; the material keeps its bindings, naming the program by its hashes.
        const std::string name = CompiledMaterialProgramFileName(shader);
        const std::uint64_t spirvHash = HashSpirv(shader);
        const auto [known, inserted] = programs.try_emplace(name, spirvHash);
        bool separate = true;
        if (inserted) {
            fs::create_directories(programDirectory, ec);
            if (!WriteCompiledMaterialProgram(programDirectory / name, shader, error)) {
                problem(ProblemSeverity::Error, "MATERIAL_COOK_WRITE_FAILED", "Could not write a cooked program",
                        error, asset, {});
                return result;
            }
            ++stats.programs;
            stats.programBytes += FileBytes(programDirectory / name);
        } else if (known->second != spirvHash) {
            separate = false; // two programs with the same hashes: keep this one inside its own file
            problem(ProblemSeverity::Warning, "MATERIAL_PROGRAM_HASH_COLLISION",
                    "Two different material programs have the same hashes; this one is packaged with its material",
                    name, asset, {});
        }
        if (separate) {
            shader.spirv.clear();
            shader.spirvRayTraced.clear();
        }
        if (!WriteCompiledMaterialShader(shaderPath, shader, error)) {
            problem(ProblemSeverity::Error, "MATERIAL_COOK_WRITE_FAILED", "Could not write cooked material bindings",
                    error, asset, {});
            return result;
        }
        stats.bindingBytes += FileBytes(shaderPath);
        keptShaders.insert(shaderPath);
    }

    if (stats.staleEditorFiles > kListedStaleFiles) {
        problem(ProblemSeverity::Info, "MATERIAL_SHADER_STALE",
                std::to_string(stats.staleEditorFiles - kListedStaleFiles) +
                    " more materials have out-of-date or missing editor programs; the package has cooked ones",
                {}, {}, "Open and save them in the editor so the editor draws the same programs");
    }

    // A compiled program no material needs (its graph no longer needs one, or its material is gone) is not shipped:
    // the runtime would otherwise draw the material with it.
    for (const fs::path& file : shaderFiles) {
        if (keptShaders.count(file)) continue;
        if (fs::remove(file, ec)) ++stats.removedFiles;
    }

    stats.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    result.success = std::none_of(result.problems.begin(), result.problems.end(), [](const EditorProblem& entry) {
        return entry.severity == ProblemSeverity::Error;
    });
    std::ostringstream summary;
    summary << "Cooked " << stats.needPrograms << " of " << stats.materials << " materials for Standard ("
            << (rayTraced ? "raster and ray-traced; " : "raster only; ")
            << MaterialEditor::StandardMaterialCompilerIdentity() << "): " << stats.programs << " programs, "
            << stats.compiled << " compiled, " << stats.reused << " reused";
    if (stats.staleEditorFiles) summary << ", " << stats.staleEditorFiles << " editor programs out of date";
    if (stats.removedFiles) summary << ", " << stats.removedFiles << " unused programs not packaged";
    summary << " in " << static_cast<long long>(stats.milliseconds) << " ms";
    result.summary = summary.str();
    return result;
}

std::vector<OutdatedMaterialProgram> FindOutdatedMaterialPrograms(const std::filesystem::path& root) {
    std::vector<OutdatedMaterialProgram> found;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code entryError;
        if (it->is_directory(entryError)) {
            // Hidden folders hold no project assets, and a folder with cooked programs is a package's content.
            if (it->path().filename().string().starts_with('.') ||
                fs::is_directory(it->path() / kCookedMaterialProgramDirectory, entryError)) {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (LowerExtension(it->path()) != ".hematerial") continue;
        const std::optional<std::uint32_t> version =
            CompiledMaterialShaderInterfaceVersion(CompiledMaterialShaderPath(it->path()));
        if (!version || *version == kMaterialShaderInterfaceVersion) continue;
        OutdatedMaterialProgram outdated;
        outdated.material = it->path();
        outdated.generated.ok = false; // until its graph generates
        outdated.materialTime = fs::last_write_time(it->path(), entryError);
        MaterialAssetDocument document;
        std::string error;
        LoweredMaterialGraph lowered;
        if (!ReadMaterialAsset(it->path(), document, error)) {
            outdated.generated.diagnostics = {error};
        } else {
            LowerMaterialAsset(document, nullptr, &lowered);
            if (lowered.ir && !lowered.needsProgram) continue; // this version draws it without a program
            if (lowered.ir) outdated.generated = MaterialEditor::GenerateMaterialShader(*lowered.ir);
            else outdated.generated.diagnostics = {"The material holds no graph to compile"};
        }
        found.push_back(std::move(outdated));
    }
    return found;
}

bool RebuildMaterialProgram(const OutdatedMaterialProgram& outdated, const std::filesystem::path& shaderSourceDirectory,
                            std::string& outError) {
    const MaterialEditor::MaterialShaderCompileResult compiled =
        MaterialEditor::CompileMaterialShader(outdated.generated, shaderSourceDirectory);
    if (!compiled.ok) {
        outError = Join(compiled.diagnostics);
        return false;
    }
    std::error_code ec;
    if (fs::last_write_time(outdated.material, ec) != outdated.materialTime || ec) return true; // saved: compiled then
    return WriteCompiledMaterialShader(CompiledMaterialShaderPath(outdated.material), compiled.shader, outError);
}

} // namespace Hephaestus::Build

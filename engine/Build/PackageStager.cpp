#include "Build/PackageStager.h"
#include "Build/MaterialCooker.h"
#include "Render/GraphicsSettings.h"
#include "../Assets/AssetTypes.h"
#include "../Assets/CompiledMaterialShader.h"
#include "../PluginAPI/ScriptLanguageAPI.h"
#include "../Plugins/PluginContent.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>

#include <nlohmann/json.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <sys/wait.h>
#endif

namespace Hephaestus::Build {
namespace {

// Runs the staged game with `arguments`, its output going to `log`, and waits. Returns its exit status, or -1 when it
// could not start.
int RunStagedGame(const std::filesystem::path& executable, const std::vector<std::string>& arguments,
                  const std::filesystem::path& log) {
#ifdef _WIN32
    std::wstring command = L"\"" + executable.wstring() + L"\"";
    for (const std::string& argument : arguments) {
        command += L" \"" + std::filesystem::path(argument).wstring() + L"\"";
    }
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE output = CreateFileW(log.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = output;
    startup.hStdError = output;
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(executable.wstring().c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, executable.parent_path().wstring().c_str(), &startup,
                                        &process);
    if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
    if (!started) return -1;
    DWORD status = 0;
    if (WaitForSingleObject(process.hProcess, 30 * 60 * 1000) == WAIT_TIMEOUT) { // a stuck game must not hold the build
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, INFINITE);
        status = static_cast<DWORD>(-1);
    } else {
        GetExitCodeProcess(process.hProcess, &status);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(status);
#else
    const auto quote = [](const std::string& text) {
        std::string quoted = "'";
        for (const char c : text) quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
        return quoted + "'";
    };
    std::string command = quote(executable.string());
    for (const std::string& argument : arguments) command += " " + quote(argument);
    command += " > " + quote(log.string()) + " 2>&1";
    const int status = std::system(command.c_str());
    return status == -1 ? -1 : WEXITSTATUS(status);
#endif
}

bool Cancelled(const BuildRequest& request) {
    return request.isCancelled && request.isCancelled();
}

void Problem(PackageStageResult& result, ProblemSeverity severity, std::string code,
             std::string message, std::string detail = {}) {
    result.problems.push_back(
        {severity, std::move(code), std::move(message), std::move(detail)});
}

// Blender and Maya scenes: authoring files the runtime cannot load.
bool IsAuthoringOnlyFile(const std::filesystem::path& file) {
    std::string extension = file.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".blend" || extension == ".blend1" || extension == ".ma" || extension == ".mb" ||
        extension == ".hptex") { // texture settings: applied when the package's textures are prepared
        return true;
    }
    // Anything under a folder named EditorOnly is for the editor alone, such as generated previews.
    for (const auto& part : file.parent_path()) {
        std::string name = part.string();
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name == "editoronly") {
            return true;
        }
    }
    return false;
}

bool SameFile(const std::filesystem::path& left, const std::filesystem::path& right) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(right, ec) ||
        std::filesystem::file_size(left, ec) != std::filesystem::file_size(right, ec) || ec) {
        return false;
    }
    std::ifstream a(left, std::ios::binary);
    std::ifstream b(right, std::ios::binary);
    constexpr std::size_t BUFFER_SIZE = 64 * 1024;
    char leftBuffer[BUFFER_SIZE];
    char rightBuffer[BUFFER_SIZE];
    while (a && b) {
        a.read(leftBuffer, sizeof(leftBuffer));
        b.read(rightBuffer, sizeof(rightBuffer));
        if (a.gcount() != b.gcount() ||
            !std::equal(leftBuffer, leftBuffer + a.gcount(), rightBuffer)) {
            return false;
        }
    }
    return true;
}

bool CopyOne(const std::filesystem::path& source,
             const std::filesystem::path& destination,
             const std::filesystem::path& previous,
             bool incremental,
             std::string& error) {
    std::error_code ec;
    std::filesystem::create_directories(destination.parent_path(), ec);
    if (ec) {
        error = "Could not create " + destination.parent_path().generic_string() + ": " + ec.message();
        return false;
    }
    const auto copySource =
        incremental && !previous.empty() && SameFile(source, previous) ? previous : source;
    std::filesystem::copy_file(copySource, destination,
                               std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        error = "Could not copy " + source.generic_string() + ": " + ec.message();
        return false;
    }
    return true;
}

// The material shader sources (shaders/source) are the editor's and the packaging tools' compiler input; the game
// loads compiled SPIR-V and cooked material programs only.
bool IsShaderCompilerSource(const std::filesystem::path& relative) {
    return !relative.empty() && *relative.begin() == "source";
}

// Shaders only a renderer with hardware ray tracing loads.
bool IsRayTracedShader(const std::filesystem::path& relative) {
    return relative == "triangle_rt.frag.spv" || relative == "probe_trace.comp.spv" || relative == "cascade_trace.comp.spv" ||
           relative == "cascade_update.comp.spv" || relative == "skin_vertices.comp.spv";
}

// Whether `relative` (project-relative) is one of the project's Runtime files, or inside one of its folders.
bool IsRuntimeFile(const BuildRequest& request, const std::string& relative) {
    const auto normal = [](std::string text) {
        std::replace(text.begin(), text.end(), '\\', '/');
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    };
    const std::string file = normal(relative);
    for (const std::string& entry : request.runtimeFiles) {
        const std::string pattern = normal(entry);
        if (pattern.empty()) continue;
        if (pattern.back() == '/' ? file.rfind(pattern, 0) == 0 : file == pattern) return true;
    }
    return false;
}

// Whether a native asset beside `source` (`Crate.fbx` -> `Crate.hemesh` or `Crate_fbx.hemesh`, `.hetexture` for images)
// was imported from it. BuildCore reads the asset's JSON itself (NativeAssets is in the runtime library).
bool HasNativeAsset(const std::filesystem::path& source) {
    const bool texture = AssetTypeFromExtension(source.extension().string()) == AssetType::Texture;
    const char* ext = texture ? ".hetexture" : ".hemesh";
    std::string suffix = LowerExtension(source);
    if (!suffix.empty()) suffix.erase(0, 1);
    std::error_code ec;
    const std::filesystem::path wanted = std::filesystem::absolute(source, ec).lexically_normal();
    for (std::filesystem::path asset : {std::filesystem::path(source).replace_extension(ext),
                                        source.parent_path() / (source.stem().string() + "_" + suffix + ext)}) {
        std::ifstream in(asset);
        if (!in) continue;
        const nlohmann::json json = nlohmann::json::parse(in, nullptr, false);
        if (!json.is_object() || !json.contains("source") || !json["source"].is_object()) continue;
        const std::filesystem::path recorded(json["source"].value("path", std::string()));
        if (!recorded.empty() && std::filesystem::absolute(asset.parent_path() / recorded, ec).lexically_normal() == wanted) return true;
    }
    return false;
}

// A model or image source that a native asset was imported from, left out of the package when the project asks
// (BuildRequest::leaveOutImportedSources) and it is not one of the Runtime files.
bool LeftOutSource(const BuildRequest& request, const std::filesystem::path& projectFile) {
    if (!request.leaveOutImportedSources) return false;
    const AssetType type = AssetTypeFromExtension(projectFile.extension().string());
    if ((type != AssetType::StaticMesh && type != AssetType::Texture) || HasNativeExtension(projectFile, ".hemesh") ||
        HasNativeExtension(projectFile, ".hetexture")) {
        return false;
    }
    const std::string relative = projectFile.lexically_relative(request.projectRoot).generic_string();
    return !IsRuntimeFile(request, relative) && HasNativeAsset(projectFile);
}

bool CopyTree(const std::filesystem::path& source,
              const std::filesystem::path& destination,
              const std::filesystem::path& previous,
              const std::string& stageName,
              const BuildRequest& request,
              PackageStageResult& result,
              const std::function<bool(const std::filesystem::path& relative)>& skip = {}) {
    std::error_code ec;
    if (!std::filesystem::exists(source, ec)) {
        return true;
    }
    std::vector<std::filesystem::path> files;
    for (std::filesystem::recursive_directory_iterator it(
             source, std::filesystem::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && !it->is_symlink(ec) && !IsAuthoringOnlyFile(it->path().lexically_relative(source)) &&
            !(skip && skip(it->path().lexically_relative(source))) && !LeftOutSource(request, it->path())) {
            files.push_back(it->path());
        }
    }
    if (ec) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_TRAVERSAL_FAILED",
                "Could not traverse package source", source.generic_string() + ": " + ec.message());
        return false;
    }
    std::sort(files.begin(), files.end());
    if (request.onProgress) {
        request.onProgress(0.0F, stageName);
    }
    for (std::size_t index = 0; index < files.size(); ++index) {
        const auto& file = files[index];
        if (Cancelled(request)) {
            result.cancelled = true;
            return false;
        }
        if (request.onProgress) {
            request.onProgress(
                0.0F, stageName + " " + std::to_string(index + 1) + " / " +
                          std::to_string(files.size()));
        }
        const auto relative = file.lexically_relative(source);
        std::string error;
        if (!CopyOne(file, destination / relative, previous / relative,
                     request.incremental && !request.clean, error)) {
            Problem(result, ProblemSeverity::Error, "PACKAGE_COPY_FAILED",
                    "Could not copy package file", error);
            return false;
        }
    }
    return true;
}

std::string LowerText(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool ClaimsExtension(const HPScriptLanguage& language, const std::string& extension) {
    std::stringstream list(language.extensions ? language.extensions : "");
    for (std::string item; std::getline(list, item, ';');) {
        if (!item.empty() && LowerText(item) == extension) {
            return true;
        }
    }
    return false;
}

// Loads the source module, not the staged copy, so the staging folder never stays locked.
bool PackageLanguageScripts(const std::filesystem::path& module, const std::string& pluginId,
                            const BuildRequest& request, const std::filesystem::path& content,
                            const std::vector<std::filesystem::path>& scriptRoots,
                            PackageStageResult& result) {
#ifdef _WIN32
    HMODULE library = LoadLibraryExW(module.wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    const std::string loadError = library ? std::string() : "error " + std::to_string(GetLastError());
    const auto getLanguages = library ? reinterpret_cast<HPGetScriptLanguagesFn>(
        GetProcAddress(library, HP_SCRIPT_LANGUAGES_EXPORT_NAME)) : nullptr;
#else
    void* library = dlopen(module.c_str(), RTLD_NOW | RTLD_LOCAL);
    const char* dlError = library ? nullptr : dlerror();
    const std::string loadError = library ? std::string() : (dlError ? dlError : "unknown error");
    const auto getLanguages = library ? reinterpret_cast<HPGetScriptLanguagesFn>(
        dlsym(library, HP_SCRIPT_LANGUAGES_EXPORT_NAME)) : nullptr;
#endif
    if (!library) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_PLUGIN_RUNTIME_LOAD_FAILED",
                "Plugin " + pluginId + " runtime module could not be loaded to prepare its scripts",
                module.generic_string() + " (" + loadError + ")");
        return false;
    }
    if (!getLanguages) {
#ifdef _WIN32
        FreeLibrary(library);
#else
        dlclose(library);
#endif
        return true;
    }
    uint32_t count = 0;
    const HPScriptLanguage* const* languages = getLanguages(HP_SCRIPT_LANGUAGE_API_VERSION, &count);
    bool ok = true;
    for (uint32_t i = 0; ok && languages && i < count; ++i) {
        const HPScriptLanguage* language = languages[i];
        if (!language || language->structSize < offsetof(HPScriptLanguage, packageScript) +
                                                    sizeof(language->packageScript) ||
            !language->packageScript) {
            continue;
        }
        for (const auto& root : scriptRoots) {
            std::error_code ec;
            if (!std::filesystem::exists(root, ec)) {
                continue;
            }
            for (std::filesystem::recursive_directory_iterator it(root, ec), end; ok && !ec && it != end;
                 it.increment(ec)) {
                if (!it->is_regular_file(ec) ||
                    !ClaimsExtension(*language, LowerText(it->path().extension().string()))) {
                    continue;
                }
                // The staged copy, so the prepared output matches the source that ships.
                const auto source = it->path();
                if (request.onProgress) {
                    request.onProgress(0.0F, std::string("Preparing ") + language->displayName + " script " +
                                                 source.filename().string());
                }
                char error[4096] = {};
                if (!language->packageScript(request.projectRoot.string().c_str(), source.string().c_str(),
                                             content.string().c_str(), error, sizeof(error))) {
                    Problem(result, ProblemSeverity::Error, "PACKAGE_SCRIPT_PREPARE_FAILED",
                            std::string(language->displayName) + " script " +
                                source.lexically_relative(content).generic_string() +
                                " could not be packaged (plugin " + pluginId + ")",
                            error);
                    ok = false;
                }
            }
            if (ec) {
                Problem(result, ProblemSeverity::Error, "PACKAGE_TRAVERSAL_FAILED",
                        "Could not traverse package scripts", root.generic_string() + ": " + ec.message());
                ok = false;
            }
        }
    }
#ifdef _WIN32
    FreeLibrary(library);
#else
    dlclose(library);
#endif
    return ok;
}

bool WriteText(const std::filesystem::path& path, const std::string& text,
               PackageStageResult& result) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_WRITE_FAILED",
                "Could not write package metadata", path.generic_string());
        return false;
    }
    stream << text;
    return static_cast<bool>(stream);
}

std::vector<FileSizeEntry> Inventory(const std::filesystem::path& root) {
    std::vector<FileSizeEntry> files;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(root, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            files.push_back({it->path().lexically_relative(root).generic_string(),
                             it->file_size(ec)});
        }
    }
    std::sort(files.begin(), files.end(),
              [](const auto& a, const auto& b) { return a.path < b.path; });
    return files;
}

// Every texture the package's materials and scenes use, with what for (the names TextureUsage parses, and
// "Environment" for a sky's HDRI): the keys a material or environment is saved with, wherever they appear (material
// files, scenes).
void CollectMaterialTextures(const nlohmann::json& json, std::map<std::string, std::set<std::string>>& out) {
    static const std::pair<const char*, const char*> kKeys[] = {
        {"albedoTexturePath", "Colour"}, {"normalTexturePath", "TangentNormal"}, {"roughnessTexturePath", "Mask"},
        {"metallicTexturePath", "Mask"}, {"aoTexturePath", "Mask"},          {"lightmapTexturePath", "Colour"},
        {"emissiveTexturePath", "Colour"},
        {"hdriPath", "Environment"}};
    if (json.is_object()) {
        for (const auto& [key, usage] : kKeys) {
            const auto it = json.find(key);
            if (it != json.end() && it->is_string() && !it->get<std::string>().empty()) out[it->get<std::string>()].insert(usage);
        }
        const auto layers = json.find("layers");
        if (layers != json.end() && layers->is_array()) {
            for (const auto& layer : *layers) {
                const auto frames = layer.is_object() ? layer.find("frames") : layer.end();
                if (frames == layer.end() || !frames->is_array()) continue;
                for (const auto& frame : *frames) {
                    if (frame.is_string()) out[frame.get<std::string>()].insert("Colour");
                }
            }
        }
    }
    if (json.is_object() || json.is_array()) {
        for (const auto& child : json) CollectMaterialTextures(child, out);
    }
}

// Prepared (block-compressed) copies of the package's textures, written beside them; see BuildRequest::prepareTexture.
// Read from the project's own files, so the project's derived data is reused from one build to the next.
void PrepareTextures(const BuildRequest& request, const std::filesystem::path& staging, PackageStageResult& result) {
    namespace fs = std::filesystem;
    std::map<std::string, std::set<std::string>> references;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string extension = it->path().extension().string();
        if (extension == ".hemshader") { // a material graph's own textures
            CompiledMaterialShader shader;
            std::string error;
            if (!ReadCompiledMaterialShader(it->path(), shader, error, staging / kCookedMaterialProgramDirectory)) continue; // the material cook reported it
            for (const auto& texture : shader.textures) {
                if (!texture.path.empty()) references[texture.path].insert(texture.linear ? "Mask" : "Colour");
            }
            continue;
        }
        if (!it->is_regular_file(ec) || (extension != ".hematerial" && !HasNativeExtension(it->path(), ".hescene"))) continue;
        std::ifstream in(it->path(), std::ios::binary);
        const nlohmann::json json = nlohmann::json::parse(in, nullptr, false);
        if (!json.is_discarded()) CollectMaterialTextures(json, references);
    }
    // A texture path is relative to the project, or to its assets folder (as the renderer resolves it).
    // Its copy in the package -> the project's file and its uses.
    std::map<fs::path, std::pair<fs::path, std::set<std::string>>> textures;
    for (const auto& [path, usages] : references) {
        for (const fs::path& candidate : {request.projectRoot / path, request.projectRoot / "assets" / path}) {
            if (fs::is_regular_file(candidate, ec)) {
                const fs::path source = candidate.lexically_normal();
                auto& entry = textures[staging / source.lexically_relative(request.projectRoot)];
                entry.first = source;
                entry.second.insert(usages.begin(), usages.end());
                break;
            }
        }
    }
    // Surface-detail normal maps the mesh levels step put in the package's derived data (object space).
    const fs::path detail = staging / ".hephaestus" / "ddc" / "detail";
    for (fs::directory_iterator it(detail, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.size() > 6 && name.compare(name.size() - 6, 6, "_n.png") == 0) {
            // From the project's derived data when it has the same map (it keys that cache), else the package's.
            const fs::path project = request.projectRoot / ".hephaestus" / "ddc" / "detail" / name;
            auto& entry = textures[it->path()];
            entry.first = fs::is_regular_file(project, ec) ? project : it->path();
            entry.second.insert("ObjectNormal");
        }
    }
    size_t done = 0, prepared = 0, failed = 0;
    const auto start = std::chrono::steady_clock::now();
    for (const auto& [staged, use] : textures) {
        const auto& [source, usages] = use;
        if (Cancelled(request)) return;
        if (request.onProgress) {
            request.onProgress(static_cast<float>(done) / static_cast<float>(textures.size()), "Preparing textures");
        }
        ++done;
        if (!fs::is_regular_file(staged, ec)) continue; // left out of the package
        for (const std::string& usage : usages) {
            std::string error;
            if (request.prepareTexture(source, usage, staged, error)) {
                ++prepared;
            } else {
                ++failed;
                Problem(result, ProblemSeverity::Warning, "PACKAGE_TEXTURE_NOT_PREPARED",
                        "A texture could not be prepared; it will be decoded when loaded",
                        source.generic_string() + " (" + usage + "): " + error);
            }
        }
    }
    // With sources left out, a texture asset's own image is not shipped either once it has cooked data: the game reads
    // the cooked copy (and decompresses it on a GPU without block compression).
    if (request.leaveOutImportedSources) {
        for (fs::recursive_directory_iterator it(staging / "assets", ec), end; !ec && it != end; it.increment(ec)) {
            if (!HasNativeExtension(it->path(), ".hetexture")) continue;
            const std::string relative = it->path().lexically_relative(staging).generic_string();
            if (IsRuntimeFile(request, relative)) continue;
            bool cooked = false;
            for (const char* use : {"Colour", "Normal", "ObjectNormal", "Mask", "Hdr"}) {
                cooked |= fs::exists(it->path().string() + "." + use + ".hctex", ec);
            }
            if (cooked) fs::remove(it->path().string() + ".hedata", ec);
        }
    }
    if (request.onLog) {
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        request.onLog("Prepared " + std::to_string(prepared) + " texture(s) for the GPU in " + std::to_string(seconds) +
                      " s" + (failed ? ", " + std::to_string(failed) + " failed" : std::string()));
    }
}

std::string LicenseNotices(const std::filesystem::path& engineRoot) {
    std::ifstream stream(engineRoot / "THIRD_PARTY_NOTICES.md", std::ios::binary);
    if (!stream) {
        return {};
    }
    std::ostringstream output;
    output << stream.rdbuf();
    if (!output || stream.bad()) {
        return {};
    }
    return output.str();
}

std::string PowerShellLiteral(std::string value) {
    std::size_t position = 0;
    while ((position = value.find('\'', position)) != std::string::npos) {
        value.insert(position, "'");
        position += 2;
    }
    return "'" + value + "'";
}

std::string UtcTimestamp() {
    const std::time_t now = std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now());
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    std::ostringstream stream;
    stream << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return stream.str();
}

bool IsLockedForReplacement(const std::filesystem::path& path) {
#ifdef _WIN32
    if (!std::filesystem::is_regular_file(path)) {
        return false;
    }
    const HANDLE handle = CreateFileW(
        path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return true;
    }
    CloseHandle(handle);
#else
    (void)path;
#endif
    return false;
}

#ifdef __APPLE__
std::string XmlEscape(const std::string& text) {
    std::string escaped;
    for (const char character : text) {
        switch (character) {
            case '&': escaped += "&amp;"; break;
            case '<': escaped += "&lt;"; break;
            case '>': escaped += "&gt;"; break;
            case '"': escaped += "&quot;"; break;
            default: escaped.push_back(character);
        }
    }
    return escaped;
}

std::string BundleIdPart(const std::string& text) {
    std::string part;
    for (const unsigned char character : text) {
        if (std::isalnum(character)) {
            part.push_back(static_cast<char>(std::tolower(character)));
        } else if (!part.empty() && part.back() != '-') {
            part.push_back('-');
        }
    }
    while (!part.empty() && part.back() == '-') {
        part.pop_back();
    }
    return part.empty() ? "hephaestus" : part;
}

std::string MacInfoPlist(const BuildRequest& request, const std::string& product) {
    const std::string name = XmlEscape(request.productName.empty() ? product : request.productName);
    const std::string version = XmlEscape(request.version);
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
           "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
           "<plist version=\"1.0\">\n<dict>\n"
           "\t<key>CFBundleExecutable</key>\n\t<string>" + product + "</string>\n"
           "\t<key>CFBundleIdentifier</key>\n\t<string>com." + BundleIdPart(request.company) + "." +
               BundleIdPart(product) + "</string>\n"
           "\t<key>CFBundleName</key>\n\t<string>" + name + "</string>\n"
           "\t<key>CFBundleDisplayName</key>\n\t<string>" + name + "</string>\n"
           "\t<key>CFBundleShortVersionString</key>\n\t<string>" + version + "</string>\n"
           "\t<key>CFBundleVersion</key>\n\t<string>" + version + "</string>\n"
           "\t<key>CFBundlePackageType</key>\n\t<string>APPL</string>\n"
           "\t<key>CFBundleInfoDictionaryVersion</key>\n\t<string>6.0</string>\n"
           "\t<key>CFBundleIconFile</key>\n\t<string>MacOS-Icon</string>\n"
           "\t<key>CFBundleIconName</key>\n\t<string>MacOS-Icon</string>\n"
           "\t<key>NSHighResolutionCapable</key>\n\t<true/>\n"
           "</dict>\n</plist>\n";
}
#endif

} // namespace

std::filesystem::path PackageStager::contentDirectory(const std::filesystem::path& package,
                                                      const std::string& product) {
#ifdef __APPLE__
    return package / (product + ".app") / "Contents" / "Resources";
#else
    (void)product;
    return package;
#endif
}

std::filesystem::path PackageStager::launchPath(const std::filesystem::path& package,
                                                const std::string& product) {
#ifdef __APPLE__
    return package / (product + ".app");
#else
    return package / (product + kExecutableSuffix);
#endif
}

std::string PackageStager::sanitizeProductName(const std::string& productName) {
    std::string result;
    result.reserve(productName.size());
    for (unsigned char character : productName) {
        if (std::isalnum(character) || character == '-' || character == '_') {
            result.push_back(static_cast<char>(character));
        } else if (std::isspace(character) && !result.empty() && result.back() != '_') {
            result.push_back('_');
        }
    }
    while (!result.empty() && (result.back() == '_' || result.back() == '.')) {
        result.pop_back();
    }
    if (result.empty()) {
        return "HephaestusGame";
    }
    std::string upper = result;
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    static const std::set<std::string> reserved = {
        "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5",
        "COM6", "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4",
        "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"
    };
    if (reserved.contains(upper)) {
        result.insert(result.begin(), '_');
    }
    return result;
}

PackageStageResult PackageStager::clean(const BuildRequest& request) const {
    PackageStageResult result;
    const std::string product = sanitizeProductName(request.productName);
    const auto output = request.outputRoot / product;
    result.outputPath = output;

    if (IsLockedForReplacement(output / (product + kExecutableSuffix)) ||
        IsLockedForReplacement(output / "lua54.dll") ||
        IsLockedForReplacement(output / "lua.dll")) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_OUTPUT_LOCKED",
                "Cannot clean the current package because a runtime file is in use",
                "Stop the packaged game and try again.");
        return result;
    }

    std::error_code ec;
    for (const auto& path : {
             request.outputRoot / ("." + product + "_building"),
             request.outputRoot / ("." + product + "_previous"),
             output}) {
        std::filesystem::remove_all(path, ec);
        if (ec) {
            Problem(result, ProblemSeverity::Error, "PACKAGE_CLEAN_FAILED",
                    "Could not remove package output",
                    path.generic_string() + ": " + ec.message());
            return result;
        }
    }
    result.success = true;
    return result;
}

PackageStageResult PackageStager::stage(const BuildRequest& request,
                                        const RuntimeArtifacts& runtime) const {
    PackageStageResult result;
    const std::string product = sanitizeProductName(request.productName);
    const auto output = request.outputRoot / product;
    const auto staging = request.outputRoot / ("." + product + "_building");
    const auto backup = request.outputRoot / ("." + product + "_previous");
    const auto content = contentDirectory(staging, product);
    const auto previousContent = contentDirectory(output, product);
    result.outputPath = output;

    if (IsLockedForReplacement(output / (product + kExecutableSuffix)) ||
        IsLockedForReplacement(output / "lua54.dll") ||
        IsLockedForReplacement(output / "lua.dll")) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_OUTPUT_LOCKED",
                "Cannot replace the current package because a runtime file is in use",
                "Stop the packaged game or choose a different output directory.");
        return result;
    }

    if (request.onProgress) {
        request.onProgress(0.0F, "Creating staging directory");
    }
    std::error_code ec;
    std::filesystem::create_directories(request.outputRoot, ec);
    std::filesystem::remove_all(staging, ec);
    ec.clear();
    std::filesystem::create_directories(staging, ec);
    if (ec) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_STAGE_CREATE_FAILED",
                "Could not create transactional staging directory", ec.message());
        return result;
    }

    const auto fail = [&]() {
        std::error_code cleanupError;
        std::filesystem::remove_all(staging, cleanupError);
        return result;
    };

    if (Cancelled(request)) {
        result.cancelled = true;
        return fail();
    }
    // The project's renderers decide which shaders and material programs ship.
    Hephaestus::GraphicsConfig graphics;
    std::string graphicsError;
    std::vector<std::string> graphicsProblems;
    if (!Hephaestus::LoadGraphicsConfig(request.projectRoot.string(), graphics, graphicsError)) {
        graphicsProblems.push_back(graphicsError);
    } else {
        graphicsProblems = Hephaestus::ValidateGraphicsConfig(graphics);
    }
    for (const std::string& detail : graphicsProblems) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_GRAPHICS_INVALID",
                "The project's graphics settings cannot be packaged", detail);
    }
    if (!graphicsProblems.empty()) {
        return fail();
    }
    const std::uint32_t materialPrograms = Hephaestus::MaterialProgramsFor(graphics);
    const bool rayTraced = (materialPrograms & std::uint32_t(Hephaestus::MaterialProgramKind::RayTraced)) != 0;
    if (!CopyTree(request.projectRoot / "assets", content / "assets", previousContent / "assets",
                  "Copying assets", request, result) ||
        !CopyTree(request.projectRoot / "scripts", content / "scripts", previousContent / "scripts",
                  "Copying scripts", request, result) ||
        !CopyTree(request.engineRoot / ".engine" / "meshes", content / ".engine" / "meshes",
                  previousContent / ".engine" / "meshes", "Copying builtin meshes", request, result) ||
        !CopyTree(request.engineRoot / ".engine" / "hdris", content / ".engine" / "hdris",
                  previousContent / ".engine" / "hdris", "Copying builtin HDRIs", request, result) ||
        !CopyTree(request.engineRoot / "assets" / "fonts", content / ".engine" / "fonts",
                  previousContent / ".engine" / "fonts", "Copying builtin fonts", request, result) ||
        !CopyTree(request.projectRoot / ".engine", content / ".engine",
                  previousContent / ".engine", "Copying project runtime content", request, result) ||
        !CopyTree(runtime.shadersDirectory, content / "shaders", previousContent / "shaders",
                  "Copying shaders", request, result, [&](const std::filesystem::path& relative) {
                      return IsShaderCompilerSource(relative) || (!rayTraced && IsRayTracedShader(relative));
                  })) {
        return fail();
    }

    std::string copyError;
#ifdef __APPLE__
    // The player bundle, with its Frameworks and icon, becomes <product>.app.
    const auto app = launchPath(staging, product);
    const auto playerBundle = runtime.executable.parent_path().parent_path().parent_path();
    if (playerBundle.extension() != ".app" || !std::filesystem::is_regular_file(runtime.executable, ec)) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_RUNTIME_COPY_FAILED",
                "Could not copy runtime prerequisite",
                runtime.executable.generic_string() + " is not inside a player .app bundle");
        return fail();
    }
    if (!CopyTree(playerBundle, app, launchPath(output, product), "Copying player", request,
                  result)) {
        return fail();
    }
    std::filesystem::rename(app / "Contents" / "MacOS" / runtime.executable.filename(),
                            app / "Contents" / "MacOS" / product, ec);
    if (ec) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_RUNTIME_COPY_FAILED",
                "Could not name the game executable", ec.message());
        return fail();
    }
    if (!WriteText(app / "Contents" / "Info.plist", MacInfoPlist(request, product), result)) {
        return fail();
    }
#else
    const auto executable = staging / (product + kExecutableSuffix);
    if (!CopyOne(runtime.executable, executable, output / (product + kExecutableSuffix),
                 request.incremental && !request.clean, copyError) ||
        (kRuntimeShipsLua &&
         !CopyOne(runtime.luaLibrary, staging / "lua54.dll", output / "lua54.dll",
                  request.incremental && !request.clean, copyError))) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_RUNTIME_COPY_FAILED",
                "Could not copy runtime prerequisite", copyError);
        return fail();
    }
    // AMD's FidelityFX runtime for FSR 3.1 is optional: without it the game uses its own upscaler.
    const auto fidelityFx = runtime.executable.parent_path() / "amd_fidelityfx_vk.dll";
    if (std::filesystem::is_regular_file(fidelityFx, ec) &&
        !CopyOne(fidelityFx, staging / "amd_fidelityfx_vk.dll", output / "amd_fidelityfx_vk.dll",
                 request.incremental && !request.clean, copyError)) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_RUNTIME_COPY_FAILED",
                "Could not copy runtime prerequisite", copyError);
        return fail();
    }
#endif
    // Settings read from an older engine's project file are only in memory; that file does not ship.
    if (!graphics.importedFrom.empty() &&
        !Hephaestus::SaveGraphicsConfig(content.string(), graphics, graphicsError)) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_SETTINGS_COPY_FAILED", "Could not write graphics.json",
                graphicsError);
        return fail();
    }
    for (const char* name : {"physics_layers.json", "graphics.json"}) {
        const auto source = request.projectRoot / ".hephaestus" / name;
        if (!std::filesystem::exists(source)) continue;
        std::filesystem::create_directories(content / ".hephaestus", ec);
        if (!CopyOne(source, content / ".hephaestus" / name, previousContent / ".hephaestus" / name,
                     request.incremental && !request.clean, copyError)) {
            Problem(result, ProblemSeverity::Error, "PACKAGE_SETTINGS_COPY_FAILED",
                    std::string("Could not copy ") + name, copyError);
            return fail();
        }
    }

    const auto missingPlugins = Hephaestus::Plugins::FindMissingEnabledPlugins(
        request.engineRoot, request.projectRoot);
    for (const auto& id : missingPlugins) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_PLUGIN_NOT_FOUND",
                "Enabled plugin " + id + " was not found, so its content cannot be packaged",
                "Searched " + (request.engineRoot / "Plugins").generic_string() + " and " +
                    (request.projectRoot / "Plugins").generic_string());
    }
    if (!missingPlugins.empty()) {
        return fail();
    }

    std::vector<Hephaestus::Plugins::StagedPluginMount> stagedMounts;
    std::vector<std::pair<std::filesystem::path, std::string>> languageModules;
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> cookSources{
        {content / "assets", request.projectRoot / "assets"}};
    const auto pluginContent = Hephaestus::Plugins::CollectEnabledPluginContent(
        request.engineRoot, request.projectRoot);
    for (const auto& plugin : pluginContent) {
        const auto pluginRelative = std::filesystem::path("Plugins") / plugin.id;
        Hephaestus::Plugins::StagedPluginMount mount{plugin.id, {}, {}};
        if (!plugin.sourceRoot.empty()) {
            const auto relative = pluginRelative / "Content";
            cookSources.emplace_back(content / relative, plugin.sourceRoot);
            if (!CopyTree(plugin.sourceRoot, content / relative, previousContent / relative,
                          "Copying plugin content " + plugin.id, request, result)) {
                return fail();
            }
            mount.relativeRoot = relative;
        }
        if (!plugin.runtimeEntry.empty()) {
            // A source checkout builds plugin modules beside the player, not into the plugin's own folder.
            auto runtimeRoot = runtime.executable.parent_path() / "Plugins" / plugin.pluginRoot.filename();
            if (!std::filesystem::is_regular_file(runtimeRoot / plugin.runtimeEntry, ec)) {
                runtimeRoot = plugin.pluginRoot;
            }
            const auto module = runtimeRoot / plugin.runtimeEntry;
            if (!std::filesystem::is_regular_file(module, ec)) {
                Problem(result, ProblemSeverity::Error, "PACKAGE_PLUGIN_RUNTIME_MISSING",
                        "Plugin " + plugin.id + " runtime module was not found",
                        module.generic_string() + " (build the plugin before packaging)");
                return fail();
            }
            // The module's whole folder ships so a language runtime can bring its own libraries.
            const auto folder = plugin.runtimeEntry.parent_path();
            const auto staged = pluginRelative / plugin.runtimeEntry;
            if (folder.empty()) {
                if (!CopyOne(module, content / staged, previousContent / staged,
                             request.incremental && !request.clean, copyError)) {
                    Problem(result, ProblemSeverity::Error, "PACKAGE_PLUGIN_RUNTIME_COPY_FAILED",
                            "Could not copy plugin runtime module", copyError);
                    return fail();
                }
            } else if (!CopyTree(runtimeRoot / folder, content / pluginRelative / folder,
                                 previousContent / pluginRelative / folder,
                                 "Copying plugin runtime " + plugin.id, request, result)) {
                return fail();
            }
            mount.runtimeEntry = staged;
            languageModules.emplace_back(module, plugin.id);
        }
        stagedMounts.push_back(std::move(mount));
    }
    // Scripts are prepared once every plugin's content is staged, so plugin scripts are included.
    std::vector<std::filesystem::path> scriptRoots{content / "assets", content / "scripts"};
    for (const auto& mount : stagedMounts) {
        if (!mount.relativeRoot.empty()) {
            scriptRoots.push_back(content / mount.relativeRoot);
        }
    }
    for (const auto& [module, pluginId] : languageModules) {
        if (!PackageLanguageScripts(module, pluginId, request, content, scriptRoots, result)) {
            return fail();
        }
    }
    {
        std::string mountsError;
        if (!Hephaestus::Plugins::WriteStagedPluginMounts(content, stagedMounts, mountsError)) {
            Problem(result, ProblemSeverity::Error, "PACKAGE_PLUGIN_MOUNTS_FAILED",
                    "Could not write staged plugin content mounts", mountsError);
            return fail();
        }
    }
    // Every staged material (project, project .engine and plugin content) is cooked for the project's allowed renderers.
    {
        MaterialCookRequest cook;
        cook.programs = materialPrograms;
        cook.content = content;
        cook.sources = cookSources;
        if (request.incremental && !request.clean) cook.previousContent = previousContent;
        cook.shaderSourceDirectory = runtime.shadersDirectory / "source";
        cook.release = request.configuration == BuildConfiguration::Release;
        cook.isCancelled = request.isCancelled;
        cook.onProgress = request.onProgress;
        MaterialCookResult cooked = CookMaterials(cook);
        result.problems.insert(result.problems.end(), cooked.problems.begin(), cooked.problems.end());
        result.materialCook = cooked.stats;
        result.materialCookSummary = cooked.summary;
        if (cooked.cancelled) {
            result.cancelled = true;
            return fail();
        }
        if (!cooked.success) {
            return fail();
        }
    }

    const std::string startup = request.startupScene;
    if (request.onProgress) {
        request.onProgress(0.0F, "Writing configuration");
    }
    std::ostringstream ini;
    ini << "[Game]\nproject_name = " << request.productName
        << "\nwindow_title = "
        << (request.window.title.empty() ? request.productName : request.window.title)
        << "\nscene = " << startup
        << "\ninput_profile = " << request.inputProfile
        << "\nphysics_enabled = " << (request.physicsEnabled ? "true" : "false")
        << "\n\n[Display]\nwindow_width = " << request.window.width
        << "\nwindow_height = " << request.window.height << "\nfullscreen = "
        << (request.window.fullscreen ? "true" : "false") << "\nvsync = "
        << (request.window.vsync ? "true" : "false") << "\n";
    if (request.enableRuntimeAutomation &&
        request.configuration == BuildConfiguration::Development) {
        ini << "\n[Automation]\nenabled = true\nport = 0\n";
    }
#ifdef __APPLE__
    const std::string requirements =
        "Open " + launchPath({}, product).string() + " to start the game.\n"
        "Requires macOS on Apple silicon or Intel with Metal support.\n";
#elif defined(__linux__)
    const std::string requirements =
        "Run ./" + product + " to start the game.\n"
        "Requires Linux, a Vulkan-capable GPU with current drivers, and the system Lua "
        "shared library.\n";
#else
    const std::string requirements =
        "Run " + product + kExecutableSuffix + " to start the game.\n"
        "Requires Windows x64, a Vulkan-capable GPU with current drivers, "
        "and the Microsoft Visual C++ 2015-2022 x64 Redistributable.\n";
#endif
    if (!WriteText(content / "game.ini", ini.str(), result) ||
        !WriteText(staging / "README.txt",
                   request.productName + " " + request.version + "\n\n" + requirements +
                   "The Hephaestus Editor, engine source, CMake, and Vulkan SDK are "
                   "not required to run this package.\n", result)) {
        return fail();
    }
    const std::string notices = LicenseNotices(request.engineRoot);
    if (notices.empty()) {
        Problem(result, ProblemSeverity::Warning, "THIRD_PARTY_NOTICES_MISSING",
                "Third-party notices were not found",
                "Expected " + (request.engineRoot / "THIRD_PARTY_NOTICES.md").generic_string() +
                "; the package has no ThirdPartyNotices.txt.");
    } else if (!WriteText(content / "ThirdPartyNotices.txt", notices, result)) {
        return fail();
    }
    // Automatic levels (MeshLod) for every model, made now by the staged game itself so they match what it loads;
    // players' computers never build them. The project's derived-data cache is reused and filled. Only games whose
    // quality profiles draw them pay for making and shipping them.
    const bool meshLevels = request.prepareMeshLevels && Hephaestus::DrawsMeshLevels(graphics);
    if (meshLevels && request.onProgress) {
        request.onProgress(0.0F, "Preparing automatic mesh levels");
    }
#ifdef __APPLE__
    const auto cookExecutable = launchPath(staging, product) / "Contents" / "MacOS" / product;
#else
    const auto cookExecutable = staging / (product + kExecutableSuffix);
#endif
    const auto cookLog = request.outputRoot / (product + "_mesh_levels.log");
    if (meshLevels && RunStagedGame(cookExecutable, {"--cook-mesh-lods", request.projectRoot.string()}, cookLog) != 0) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_MESH_LEVELS_FAILED",
                "Could not prepare automatic mesh levels", "See " + cookLog.generic_string());
        return fail();
    }
    // After the mesh levels: their surface-detail maps are prepared too.
    if (request.prepareTexture) {
        PrepareTextures(request, content, result);
        if (Cancelled(request)) {
            result.cancelled = true;
            return fail();
        }
    } else {
        Problem(result, ProblemSeverity::Warning, "PACKAGE_TEXTURES_NOT_PREPARED",
                "Textures were not prepared for the GPU",
                "This build tool cannot compress textures; the game decodes them when loading. Package from the editor.");
    }

    if (product != request.productName) {
        Problem(result, ProblemSeverity::Warning, "PACKAGE_PRODUCT_NAME_SANITIZED",
                "The product name was adjusted for a Windows filename",
                request.productName + " -> " + product);
    }

#ifdef __APPLE__
    // Renaming the executable and rewriting Info.plist invalidate the player's signature.
    if (RunQuietly({"codesign", "--force", "--sign", "-", launchPath(staging, product).string()}) != 0) {
        Problem(result, ProblemSeverity::Warning, "PACKAGE_SIGN_FAILED",
                "Could not ad-hoc sign the game's app bundle",
                "Run codesign --force --sign - on " + launchPath(output, product).string());
    }
#endif

    BuildManifestData manifest;
    manifest.productName = request.productName;
    manifest.version = request.version;
    manifest.company = request.company;
    manifest.engineVersion = request.engineVersion;
    manifest.configuration = ToString(request.configuration);
    manifest.timestampUtc = UtcTimestamp();
    manifest.startupScene = startup;
    manifest.executable = launchPath({}, product).generic_string();
    manifest.files = Inventory(staging);
    std::string manifestError;
    if (!BuildManifest::writeJson(staging / "build_manifest.json", manifest, &manifestError) ||
        !BuildManifest::writeExportList(staging / "export_manifest.txt", manifest, &manifestError)) {
        Problem(result, ProblemSeverity::Error, "PACKAGE_MANIFEST_FAILED",
                "Could not write package manifests", manifestError);
        return fail();
    }

    if (Cancelled(request)) {
        result.cancelled = true;
        return fail();
    }

    if (request.onProgress) {
        request.onProgress(0.0F, "Finalising package");
    }
    std::filesystem::remove_all(backup, ec);
    ec.clear();
    if (std::filesystem::exists(output, ec)) {
        std::filesystem::rename(output, backup, ec);
        if (ec) {
            Problem(result, ProblemSeverity::Error, "PACKAGE_OUTPUT_LOCKED",
                    "Could not replace the previous package",
                    "The packaged game may still be running, or a file is locked: " +
                        ec.message());
            return fail();
        }
    }
    std::filesystem::rename(staging, output, ec);
    if (ec) {
        std::error_code restoreError;
        if (std::filesystem::exists(backup, restoreError)) {
            std::filesystem::rename(backup, output, restoreError);
        }
        Problem(result, ProblemSeverity::Error, "PACKAGE_COMMIT_FAILED",
                "Could not commit the staged package", ec.message());
        return fail();
    }
    std::filesystem::remove_all(backup, ec);

    const auto inventory = Inventory(output);
    result.packageBytes = 0;
    for (const auto& file : inventory) {
        result.packageBytes += file.bytes;
    }
    result.largestFiles = inventory;
    std::sort(result.largestFiles.begin(), result.largestFiles.end(),
              [](const auto& a, const auto& b) {
                  return a.bytes != b.bytes ? a.bytes > b.bytes : a.path < b.path;
              });
    if (result.largestFiles.size() > 10) {
        result.largestFiles.resize(10);
    }
    if (request.createZip) {
#ifdef _WIN32
        const auto zipPath = request.outputRoot / (product + ".zip");
        const std::string command =
            "powershell -NoProfile -NonInteractive -Command \"Compress-Archive -Path " +
            PowerShellLiteral((output / "*").string()) + " -DestinationPath " +
            PowerShellLiteral(zipPath.string()) + " -Force\"";
        if (std::system(command.c_str()) != 0) {
            Problem(result, ProblemSeverity::Warning, "PACKAGE_ZIP_FAILED",
                    "The package succeeded but its ZIP archive could not be created",
                    zipPath.generic_string());
        }
#else
        Problem(result, ProblemSeverity::Warning, "PACKAGE_ZIP_UNSUPPORTED",
                "ZIP creation is currently supported only on Windows");
#endif
    }
    result.executablePath = launchPath(output, product);
    result.success = true;
    return result;
}

} // namespace Hephaestus::Build

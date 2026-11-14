/**
 * @file UnrealExportImport.cpp
 * @brief Imports a Hephaestus Bridge export (Unreal Editor) into a project, keyed by Unreal path.
 */

#include "UnrealExportImport.h"

#include "AssetIntake.h"
#include "AssetPathPolicy.h"
#include "MeshSettings.h"
#include "ModelImporter.h"
#include "ModelMaterialImport.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <system_error>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace Hephaestus::UnrealExportImport {
namespace {

constexpr const char* kSchema = "HephaestusUnrealExport";
constexpr int kVersion = 1;

bool IsUnderFolder(const fs::path& root, const fs::path& candidate) {
    const fs::path rel = candidate.lexically_normal().lexically_relative(root.lexically_normal());
    return !rel.empty() && rel != "." && *rel.begin() != ".." && !rel.is_absolute();
}

/// FNV-1a of a file's bytes; empty when it cannot be read.
std::string FileHash(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return {};
    }
    std::uint64_t hash = 14695981039346656037ull;
    char buffer[65536];
    while (in.read(buffer, sizeof(buffer)) || in.gcount() > 0) {
        for (std::streamsize i = 0; i < in.gcount(); ++i) {
            hash = (hash ^ static_cast<unsigned char>(buffer[i])) * 1099511628211ull;
        }
    }
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
    return text;
}

/// What the last import wrote, by portable path, so a re-import only replaces files nobody has changed since.
class ImportRecord {
public:
    ImportRecord(fs::path projectRoot)
        : m_projectRoot(std::move(projectRoot)), m_file(m_projectRoot / ".hephaestus" / "unreal-import-record.json") {
        try {
            std::ifstream in(m_file);
            if (in) {
                m_hashes = json::parse(in).value("files", json::object()).get<std::map<std::string, std::string>>();
            }
        } catch (const std::exception&) {
            m_hashes.clear(); // An unreadable record only means every existing file is treated as the user's.
        }
    }

    std::string Key(const fs::path& file) const {
        return AssetPathPolicy::ToPortableKey(m_projectRoot, file.generic_string());
    }

    /// A missing file, or one still exactly as the last import wrote it.
    bool MayReplace(const fs::path& file) const {
        std::error_code ec;
        if (!fs::exists(file, ec)) {
            return true;
        }
        const auto found = m_hashes.find(Key(file));
        return found != m_hashes.end() && found->second == FileHash(file);
    }

    void Remember(const fs::path& file) { m_hashes[Key(file)] = FileHash(file); }

    bool Save(std::string& outError) const {
        std::error_code ec;
        fs::create_directories(m_file.parent_path(), ec);
        std::ofstream out(m_file, std::ios::trunc);
        out << json{{"schema", "HephaestusUnrealImportRecord"}, {"files", m_hashes}}.dump(2) << '\n';
        if (!out) {
            outError = "Could not write " + m_file.string();
            return false;
        }
        return true;
    }

private:
    fs::path m_projectRoot;
    fs::path m_file;
    std::map<std::string, std::string> m_hashes;
};

/// "/Game/Props/SM_Crate" → <root>/Game/Props/SM_Crate<extension>; empty for anything that is not a plain Unreal
/// package path, so a manifest cannot write outside the import folder.
fs::path TargetFor(const fs::path& root, const std::string& id, const std::string& extension) {
    if (id.size() < 2 || id.front() != '/') {
        return {};
    }
    fs::path target = root;
    size_t start = 1;
    while (start <= id.size()) {
        const size_t end = std::min(id.find('/', start), id.size());
        const std::string segment = id.substr(start, end - start);
        if (segment.empty() || segment == "." || segment == ".." || SanitizeAssetName(segment) != segment) {
            return {};
        }
        target /= segment;
        start = end + 1;
    }
    target += extension;
    return IsUnderFolder(root, target) ? target : fs::path();
}

/// A file named by the manifest, which must be inside the export folder.
fs::path ExportFile(const fs::path& exportFolder, const json& entry) {
    const std::string relative = entry.value("file", "");
    if (relative.empty()) {
        return {};
    }
    const fs::path file = (exportFolder / fs::path(std::u8string(relative.begin(), relative.end()))).lexically_normal();
    std::error_code ec;
    return IsUnderFolder(exportFolder, file) && fs::is_regular_file(file, ec) ? file : fs::path();
}

Vec3 ReadColor(const json& value, Vec3 fallback) {
    if (!value.is_array() || value.size() < 3) {
        return fallback;
    }
    return Vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
}

bool WriteText(const fs::path& file, const std::string& text, std::string& outError) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
    if (!out) {
        outError = "Could not write " + file.string();
        return false;
    }
    return true;
}

} // namespace

bool IsExport(const fs::path& folder) {
    std::error_code ec;
    return fs::is_regular_file(folder / kManifestFile, ec);
}

bool Import(const fs::path& projectRoot, const fs::path& exportFolder, AssetIntakeResult& outResult,
            std::string& outError) {
    json manifest;
    try {
        std::ifstream in(exportFolder / kManifestFile);
        manifest = json::parse(in);
    } catch (const std::exception& e) {
        outError = std::string("The Unreal export's manifest could not be read: ") + e.what();
        return false;
    }
    if (manifest.value("schema", "") != kSchema || manifest.value("version", 0) != kVersion) {
        outError = "This Unreal export was written by a different version of the Hephaestus Bridge plugin. Update "
                   "the plugin in Unreal from the engine's Plugins/UnrealBridge folder.";
        return false;
    }

    const fs::path root = projectRoot / kImportRoot;
    outResult.folder = kImportRoot;
    ImportRecord record(projectRoot);
    std::set<std::string> kept;
    // Writes one file of the import unless the user changed the copy already there; returns false when it was kept.
    auto replace = [&](const fs::path& target, const std::function<bool(std::string&)>& write) {
        if (!record.MayReplace(target)) {
            kept.insert(record.Key(target));
            return false;
        }
        std::string error;
        if (!write(error)) {
            outResult.warnings.push_back(error);
            return false;
        }
        record.Remember(target);
        return true;
    };

    for (const json& warning : manifest.value("warnings", json::array())) {
        if (warning.is_string()) {
            outResult.warnings.push_back(warning.get<std::string>());
        }
    }

    try {
        std::map<std::string, fs::path> textures; // Unreal path → file in the project
        for (const json& entry : manifest.value("textures", json::array())) {
            const std::string id = entry.value("id", "");
            const fs::path source = ExportFile(exportFolder, entry);
            const fs::path target = TargetFor(root, id, ".png");
            if (source.empty() || target.empty()) {
                outResult.warnings.push_back("Skipped texture " + id + ": its file or path is not valid.");
                continue;
            }
            replace(target, [&](std::string& error) {
                SourceTexture texture;
                texture.file = source;
                texture.flipGreen = entry.value("normalMap", false); // Unreal normal maps are DirectX (green down)
                MaterialAssetWriter writer(projectRoot, target.parent_path());
                if (writer.WriteTexture(texture, target.stem().string(), false).empty()) {
                    error = "Could not write " + target.string();
                    return false;
                }
                return true;
            });
            textures[id] = target;
        }

        std::map<std::string, std::string> materials; // Unreal path → portable .hematerial path
        for (const json& entry : manifest.value("materials", json::array())) {
            const std::string id = entry.value("id", "");
            const fs::path target = TargetFor(root, id, ".hematerial");
            if (target.empty()) {
                outResult.warnings.push_back("Skipped material " + id + ": its path is not valid.");
                continue;
            }
            SourceMaterial material;
            material.name = target.stem().string();
            material.baseColor = ReadColor(entry.value("baseColor", json()), material.baseColor);
            material.metallic = entry.value("metallic", material.metallic);
            material.roughness = entry.value("roughness", material.roughness);
            material.emissive = ReadColor(entry.value("emissive", json()), material.emissive);
            material.opacity = entry.value("opacity", material.opacity);
            material.blend = entry.value("blend", "opaque") == "translucent" ? SourceBlend::Blend : SourceBlend::Opaque;
            MaterialTexturePaths paths;
            auto bind = [&](const char* key, SourceTexture& texture, std::string& path) {
                const json slot = entry.value(key, json());
                if (!slot.is_object()) {
                    return false;
                }
                const std::string textureId = slot.value("texture", "");
                const auto found = textures.find(textureId);
                if (found == textures.end()) {
                    outResult.warnings.push_back(id + ": texture " + textureId + " was not exported.");
                    return false;
                }
                texture.file = found->second;
                texture.channel = slot.value("channel", -1);
                path = record.Key(found->second);
                return true;
            };
            if (bind("baseColorTexture", material.baseColorTexture, paths.baseColor)) {
                material.baseColor = Vec3(1.0f, 1.0f, 1.0f);
            }
            bind("normalTexture", material.normalTexture, paths.normal);
            if (bind("roughnessTexture", material.roughnessTexture, paths.roughness)) {
                material.roughness = 1.0f;
            }
            if (bind("metallicTexture", material.metallicTexture, paths.metallic)) {
                material.metallic = 1.0f;
            }
            bind("aoTexture", material.aoTexture, paths.ao);
            replace(target, [&](std::string& error) { return WriteText(target, MaterialDocument(material, paths), error); });
            // The Unreal graph and parameters, kept for the material node importer; the .hematerial is what renders.
            if (entry.contains("unreal")) {
                const fs::path graph = TargetFor(root, id, ".unreal.json");
                if (replace(graph, [&](std::string& error) { return WriteText(graph, entry["unreal"].dump(2) + '\n', error); })) {
                    outResult.otherFiles.push_back(record.Key(graph));
                }
            }
            materials[id] = record.Key(target);
            outResult.materials.push_back(materials[id]);
        }

        for (const json& entry : manifest.value("meshes", json::array())) {
            const std::string id = entry.value("id", "");
            const fs::path source = ExportFile(exportFolder, entry);
            const fs::path target = source.empty() ? fs::path() : TargetFor(root, id, source.extension().string());
            if (target.empty()) {
                outResult.warnings.push_back("Skipped mesh " + id + ": its file or path is not valid.");
                continue;
            }
            replace(target, [&](std::string& error) {
                std::error_code ec;
                fs::create_directories(target.parent_path(), ec);
                fs::copy_file(source, target, fs::copy_options::overwrite_existing, ec);
                if (ec) {
                    error = "Could not copy " + source.string() + ": " + ec.message();
                    return false;
                }
                return true;
            });
            MeshData mesh;
            std::string error;
            if (!ModelImporter::LoadModel(target, mesh, error)) {
                outResult.warnings.push_back(id + ": " + error);
                continue;
            }
            // FBX names each section's material after the Unreal material asset; slots without a match go by order.
            const json slots = entry.value("slots", json::array());
            std::vector<std::string> applied;
            for (size_t s = 0; s < std::max<size_t>(mesh.submeshes.size(), 1); ++s) {
                std::string materialId;
                for (const json& slot : slots) {
                    if (s < mesh.submeshes.size() && slot.value("name", "") == mesh.submeshes[s].name) {
                        materialId = slot.value("material", "");
                        break;
                    }
                }
                if (materialId.empty() && s < slots.size()) {
                    materialId = slots[s].value("material", "");
                }
                const auto found = materials.find(materialId);
                applied.push_back(found == materials.end() ? std::string() : found->second);
            }
            replace(MeshSettings::SidecarPath(target), [&](std::string& writeError) {
                return MeshSettings::SaveDefaultMaterials(target, applied, writeError);
            });
            outResult.models.push_back(record.Key(target));
        }
    } catch (const std::exception& e) {
        outError = std::string("The Unreal export's manifest is not valid: ") + e.what();
        return false;
    }

    for (const std::string& path : kept) {
        outResult.warnings.push_back(path + " was changed in Hephaestus since the last import, so it was kept.");
    }
    std::string error;
    if (!record.Save(error)) {
        outResult.warnings.push_back(error);
    }
    if (outResult.models.empty() && outResult.materials.empty()) {
        outError = outResult.warnings.empty() ? "The Unreal export contained nothing to import."
                                              : "Nothing could be imported: " + outResult.warnings.front();
        return false;
    }
    return true;
}

} // namespace Hephaestus::UnrealExportImport

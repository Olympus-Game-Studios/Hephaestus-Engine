#include "MaterialAsset.h"

#include "../Assets/AssetPathPolicy.h"
#include "../Scene/MaterialLayersJson.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <utility>

namespace Hephaestus {
namespace {

using json = nlohmann::json;

// Each reader leaves its field at its default when the key is absent, and warns when the key has the wrong type.
class Reader {
public:
    Reader(const json& root, std::vector<std::string>& warnings) : m_root(root), m_warnings(warnings) {}

    void Number(const char* key, float& out) const
    {
        if (const json* value = find(key)) {
            if (value->is_number()) {
                out = value->get<float>();
            } else {
                wrongType(key, "a number");
            }
        }
    }
    void Flag(const char* key, bool& out) const
    {
        if (const json* value = find(key)) {
            if (value->is_boolean()) {
                out = value->get<bool>();
            } else {
                wrongType(key, "true or false");
            }
        }
    }
    void Text(const char* key, std::string& out) const
    {
        if (const json* value = find(key)) {
            if (value->is_string()) {
                out = value->get<std::string>();
            } else {
                wrongType(key, "a string");
            }
        }
    }
    void Color(const char* key, Vec3& out) const
    {
        const json* value = find(key);
        if (!value) return;
        if (!value->is_array() || value->size() < 3) {
            wrongType(key, "an array of three numbers");
            return;
        }
        float* channels[3] = {&out.x, &out.y, &out.z};
        for (size_t i = 0; i < 3; ++i) {
            if ((*value)[i].is_number()) {
                *channels[i] = (*value)[i].get<float>();
            } else {
                wrongType(key, "an array of three numbers");
            }
        }
    }
    /// A texture channel selector: 0 R, 1 G, 2 B, 3 A.
    void Channel(const char* key, uint32_t& out) const
    {
        const json* value = find(key);
        if (!value) return;
        if (!value->is_number_integer() || value->get<int64_t>() < 0) {
            wrongType(key, "a channel index 0 to 3");
            return;
        }
        const uint64_t channel = value->get<uint64_t>();
        if (channel > 3) m_warnings.push_back(std::string(key) + " " + std::to_string(channel) + " read as " +
                                              std::to_string(channel & 3u) + " (channels are 0 to 3)");
        out = static_cast<uint32_t>(channel & 3u);
    }

private:
    const json* find(const char* key) const
    {
        const auto it = m_root.find(key);
        return it != m_root.end() ? &*it : nullptr;
    }
    void wrongType(const char* key, const char* expected) const
    {
        m_warnings.push_back(std::string("Ignored \"") + key + "\": expected " + expected);
    }

    const json& m_root;
    std::vector<std::string>& m_warnings;
};

} // namespace

const nlohmann::json* MaterialAssetDocument::Graph() const
{
    const auto it = root.find("graph");
    return it != root.end() && it->is_object() ? &*it : nullptr;
}

bool ParseMaterialAsset(json root, MaterialAssetDocument& out, std::string& error)
{
    out.material = RenderMaterial();
    out.formatVersion = 1;
    out.warnings.clear();
    if (!root.is_object()) {
        error = "Material file root must be an object.";
        return false;
    }
    if (const auto version = root.find("formatVersion"); version != root.end()) {
        if (!version->is_number_integer() || version->get<int64_t>() <= 0) {
            out.warnings.emplace_back("Ignored \"formatVersion\": expected a positive integer; read as version 1");
        } else if (version->get<uint64_t>() > static_cast<uint64_t>(kMaterialAssetFormatVersion)) {
            error = "Material format version " + std::to_string(version->get<uint64_t>()) +
                    " is newer than this engine reads (" + std::to_string(kMaterialAssetFormatVersion) + ").";
            return false;
        } else {
            out.formatVersion = static_cast<int>(version->get<uint64_t>());
        }
    }
    // Version 1 is the only format so far; a version 2 reader migrates its differences here.

    const Reader read(root, out.warnings);
    RenderMaterial& m = out.material;
    read.Text("name", out.name);
    read.Color("albedo", m.albedo);
    read.Number("metallic", m.metallic);
    read.Number("roughness", m.roughness);
    read.Number("ao", m.ao);
    read.Color("emissive", m.emissive);
    read.Number("emissiveStrength", m.emissiveStrength);
    read.Number("emissiveLight", m.emissiveLight);
    read.Number("reflectionStrength", m.reflectionStrength);
    read.Number("specular", m.specular);
    read.Number("opacity", m.opacity);
    read.Number("opacityMask", m.opacityMask);
    read.Number("refraction", m.refraction);
    std::string blendMode;
    read.Text("blendMode", blendMode);
    if (!blendMode.empty()) {
        m.blendMode = MaterialBlendModeFromName(blendMode);
        if (m.blendMode == MaterialBlendMode::Opaque && blendMode != MaterialBlendModeName(MaterialBlendMode::Opaque)) {
            out.warnings.push_back("Unknown blendMode \"" + blendMode + "\" read as opaque");
        }
    }
    read.Flag("useAlbedoTexture", m.useAlbedoTexture);
    read.Text("albedoTexturePath", m.albedoTexturePath);
    read.Flag("useNormalTexture", m.useNormalTexture);
    read.Text("normalTexturePath", m.normalTexturePath);
    read.Flag("useRoughnessTexture", m.useRoughnessTexture);
    read.Text("roughnessTexturePath", m.roughnessTexturePath);
    read.Flag("useMetallicTexture", m.useMetallicTexture);
    read.Text("metallicTexturePath", m.metallicTexturePath);
    read.Flag("useAoTexture", m.useAoTexture);
    read.Text("aoTexturePath", m.aoTexturePath);
    read.Flag("useLightmap", m.useLightmap);
    read.Text("lightmapTexturePath", m.lightmapTexturePath);
    read.Flag("useEmissiveTexture", m.useEmissiveTexture);
    read.Text("emissiveTexturePath", m.emissiveTexturePath);
    if (const auto layers = root.find("layers"); layers != root.end()) {
        std::string problem;
        if (!ParseMaterialLayers(*layers, m.layers, problem)) {
            m.layers.clear();
            out.warnings.push_back("Ignored \"layers\": " + problem);
        }
    }
    if (const auto deform = root.find("deform"); deform != root.end()) {
        if (!ParseMaterialDeform(*deform, m.deformWave, m.deformSpread)) {
            out.warnings.push_back("Ignored \"deform\": not a wave with a known function");
        }
    }
    read.Channel("roughnessChannel", m.roughnessChannel);
    read.Channel("metallicChannel", m.metallicChannel);
    read.Channel("aoChannel", m.aoChannel);
    read.Flag("useWorldAlignedTexture", m.useWorldAlignedTexture);
    read.Number("worldTextureScale", m.worldTextureScale);
    if (const auto graph = root.find("graph"); graph != root.end() && !graph->is_object()) {
        out.warnings.emplace_back("Ignored \"graph\": expected an object");
    }
    out.root = std::move(root);
    error.clear();
    return true;
}

bool ReadMaterialAsset(const std::filesystem::path& path, MaterialAssetDocument& out, std::string& error)
{
    out = MaterialAssetDocument();
    out.name = path.stem().string();
    std::ifstream in(path);
    if (!in) {
        error = "Unable to open material file for reading.";
        return false;
    }
    json root;
    try {
        in >> root;
    } catch (const std::exception& ex) {
        error = std::string("Failed to parse material JSON: ") + ex.what();
        return false;
    }
    return ParseMaterialAsset(std::move(root), out, error);
}

bool IsMaterialAssetKey(const std::string& key)
{
    static const char* const kKeys[] = {
        "name", "formatVersion", "graph", "extensions", "compatibility", "albedo", "metallic", "roughness", "ao", "emissive",
        "emissiveStrength", "emissiveLight", "reflectionStrength", "specular", "opacity", "opacityMask", "refraction", "blendMode",
        "useAlbedoTexture", "albedoTexturePath", "useNormalTexture", "normalTexturePath", "useRoughnessTexture",
        "roughnessTexturePath", "useMetallicTexture", "metallicTexturePath", "useAoTexture", "aoTexturePath",
        "useLightmap", "lightmapTexturePath", "useEmissiveTexture", "emissiveTexturePath", "layers", "deform", "roughnessChannel", "metallicChannel", "aoChannel", "useWorldAlignedTexture", "worldTextureScale"};
    return std::any_of(std::begin(kKeys), std::end(kKeys), [&](const char* known) { return key == known; });
}

void StoreMaterialAssetValues(const RenderMaterial& material, const std::string& name, json& root)
{
    if (!root.is_object()) root = json::object();
    root["name"] = name;
    root["albedo"] = {material.albedo.x, material.albedo.y, material.albedo.z};
    root["metallic"] = material.metallic;
    root["roughness"] = material.roughness;
    root["ao"] = material.ao;
    root["emissive"] = {material.emissive.x, material.emissive.y, material.emissive.z};
    root["emissiveStrength"] = material.emissiveStrength;
    if (material.emissiveLight > 0.0f) {
        root["emissiveLight"] = material.emissiveLight;
    } else {
        root.erase("emissiveLight");
    }
    root["specular"] = material.specular;
    root["opacity"] = material.opacity;
    root["opacityMask"] = material.opacityMask;
    root["refraction"] = material.refraction;
    if (material.blendMode != MaterialBlendMode::Opaque) {
        root["blendMode"] = MaterialBlendModeName(material.blendMode);
    } else {
        root.erase("blendMode");
    }
    // Written only when it differs from its default or was already in the file (it was added after the others).
    if (root.contains("reflectionStrength") || material.reflectionStrength != 1.0f) {
        root["reflectionStrength"] = material.reflectionStrength;
    }
    root["useAlbedoTexture"] = material.useAlbedoTexture;
    root["albedoTexturePath"] = AssetPathPolicy::ToPortableKey({}, material.albedoTexturePath);
    root["useNormalTexture"] = material.useNormalTexture;
    root["normalTexturePath"] = AssetPathPolicy::ToPortableKey({}, material.normalTexturePath);
    root["useRoughnessTexture"] = material.useRoughnessTexture;
    root["roughnessTexturePath"] = AssetPathPolicy::ToPortableKey({}, material.roughnessTexturePath);
    root["useMetallicTexture"] = material.useMetallicTexture;
    root["metallicTexturePath"] = AssetPathPolicy::ToPortableKey({}, material.metallicTexturePath);
    root["useAoTexture"] = material.useAoTexture;
    root["aoTexturePath"] = AssetPathPolicy::ToPortableKey({}, material.aoTexturePath);
    // Written only when used, like the channels below.
    if (material.useLightmap || !material.lightmapTexturePath.empty()) {
        root["useLightmap"] = material.useLightmap;
        root["lightmapTexturePath"] = AssetPathPolicy::ToPortableKey({}, material.lightmapTexturePath);
    } else {
        root.erase("useLightmap");
        root.erase("lightmapTexturePath");
    }
    if (material.useEmissiveTexture || !material.emissiveTexturePath.empty()) {
        root["useEmissiveTexture"] = material.useEmissiveTexture;
        root["emissiveTexturePath"] = AssetPathPolicy::ToPortableKey({}, material.emissiveTexturePath);
    } else {
        root.erase("useEmissiveTexture");
        root.erase("emissiveTexturePath");
    }
    if (!material.layers.empty()) {
        root["layers"] = MaterialLayersToJson(material.layers);
    } else {
        root.erase("layers");
    }
    if (material.deformWave.function != MaterialWave::Function::None) {
        root["deform"] = MaterialDeformToJson(material.deformWave, material.deformSpread);
    } else {
        root.erase("deform");
    }
    for (const auto& [key, channel] : {std::pair{"roughnessChannel", material.roughnessChannel},
                                       std::pair{"metallicChannel", material.metallicChannel},
                                       std::pair{"aoChannel", material.aoChannel}}) {
        if (channel != 0) {
            root[key] = channel;
        } else {
            root.erase(key);
        }
    }
    root["useWorldAlignedTexture"] = material.useWorldAlignedTexture;
    root["worldTextureScale"] = material.worldTextureScale;
}

bool WriteMaterialAssetFile(const std::filesystem::path& path, const json& root, std::string& error)
{
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        error = "Unable to open material file for writing.";
        return false;
    }
    out << root.dump(2) << "\n";
    if (!out.good()) {
        error = "Failed to write material data.";
        return false;
    }
    error.clear();
    return true;
}

std::filesystem::path ResolveMaterialAssetPath(const std::string& projectRoot, const std::string& materialPath)
{
    namespace fs = std::filesystem;
    const fs::path path(materialPath);
    if (path.is_absolute() || projectRoot.empty()) return path.lexically_normal();
    std::error_code ec;
    const fs::path assets = fs::path(projectRoot) / "assets" / path;
    if (fs::exists(assets, ec)) return assets.lexically_normal();
    const fs::path rooted = fs::path(projectRoot) / path;
    if (fs::exists(rooted, ec)) return rooted.lexically_normal();
    return path.lexically_normal();
}

} // namespace Hephaestus

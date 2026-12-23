#include "UniversalMaterial.h"

#include <algorithm>

namespace Hephaestus {
namespace {

using json = nlohmann::json;

void Note(std::vector<std::string>* diagnostics, std::string text)
{
    if (diagnostics) diagnostics->push_back(std::move(text));
}

std::optional<MaterialTexture> Texture(bool use, const std::string& path, MaterialColorSpace colorSpace,
                                       MaterialTextureRead read, const char* useKey,
                                       std::vector<std::string>* diagnostics)
{
    if (!use) return std::nullopt; // a disabled texture keeps its authored path, but the surface does not read it
    if (path.empty()) {
        Note(diagnostics, std::string(useKey) + " is set without a texture path: the surface is drawn without it");
        return std::nullopt;
    }
    return MaterialTexture{path, colorSpace, read, {}};
}

MaterialTextureRead Channel(uint32_t channel)
{
    return static_cast<MaterialTextureRead>(static_cast<uint8_t>(MaterialTextureRead::R) + (channel & 3u));
}

MaterialCoverage Coverage(MaterialBlendMode mode)
{
    switch (mode) {
    case MaterialBlendMode::AlphaBlend: return MaterialCoverage::Blended;
    case MaterialBlendMode::Additive: return MaterialCoverage::Additive;
    case MaterialBlendMode::Masked: return MaterialCoverage::Masked;
    case MaterialBlendMode::Opaque: break;
    }
    return MaterialCoverage::Opaque;
}

void DeriveRequirements(UniversalMaterial& material)
{
    const UniversalSurface& s = material.surface;
    MaterialRequirements& r = material.requirements;
    if (s.baseColorTexture) r.required |= uint32_t(MaterialFeature::BaseColorTexture);
    if (s.uv.source == MaterialUvSource::WorldAligned) r.required |= uint32_t(MaterialFeature::WorldAlignedUv);
    if (s.emissionIntensity != 0.0f &&
        (s.emissionColor.x != 0.0f || s.emissionColor.y != 0.0f || s.emissionColor.z != 0.0f)) {
        r.required |= uint32_t(MaterialFeature::Emission);
    }
    switch (s.coverage) {
    case MaterialCoverage::Masked: r.required |= uint32_t(MaterialFeature::Masked); break;
    case MaterialCoverage::Blended: r.required |= uint32_t(MaterialFeature::Blended); break;
    case MaterialCoverage::Additive: r.required |= uint32_t(MaterialFeature::Additive); break;
    case MaterialCoverage::Opaque: break;
    }
    if (s.normalTexture) r.optional |= uint32_t(MaterialFeature::NormalMap);
    if (s.metallicTexture || s.roughnessTexture || s.occlusionTexture) r.optional |= uint32_t(MaterialFeature::ScalarMaps);
}

/// "<namespace>.<name>", both non-empty.
bool NamespacedId(const std::string& id)
{
    const size_t dot = id.find('.');
    return dot != std::string::npos && dot > 0 && dot + 1 < id.size();
}

/// One authored extension entry: {"version": n, "required": b, "values": {...}}, every key optional.
bool ParseExtension(const std::string& id, const json& entry, MaterialExtension& out, std::string& problem)
{
    if (!NamespacedId(id)) {
        problem = "its id is not \"<namespace>.<name>\"";
        return false;
    }
    if (!entry.is_object()) {
        problem = "expected an object";
        return false;
    }
    out = MaterialExtension{id, 1, false, json::object()};
    for (const auto& [key, value] : entry.items()) {
        if (key == "version" && value.is_number_integer() && value.get<int64_t>() > 0 &&
            value.get<uint64_t>() <= UINT32_MAX) {
            out.version = value.get<uint32_t>();
        } else if (key == "required" && value.is_boolean()) {
            out.required = value.get<bool>();
        } else if (key == "values") {
            out.values = value;
        } else {
            problem = "\"" + key + "\" is not a version (positive integer), required (true or false) or values";
            return false;
        }
    }
    return true;
}

} // namespace

bool UniversalMaterial::Portable() const
{
    return requirements.rendererSpecific.empty() &&
           std::none_of(extensions.begin(), extensions.end(), [](const MaterialExtension& e) { return e.required; });
}

const MaterialExtension* UniversalMaterial::FindExtension(const std::string& id) const
{
    const auto it = std::find_if(extensions.begin(), extensions.end(),
                                 [&](const MaterialExtension& e) { return e.id == id; });
    return it != extensions.end() ? &*it : nullptr;
}

UniversalMaterial LowerMaterial(const MaterialComponent& m, std::vector<std::string>* diagnostics)
{
    UniversalMaterial out;
    UniversalSurface& s = out.surface;
    s.baseColor = {m.albedo.x, m.albedo.y, m.albedo.z};
    s.baseColorTexture = Texture(m.useAlbedoTexture, m.albedoTexturePath, MaterialColorSpace::Srgb,
                                 MaterialTextureRead::Rgba, "useAlbedoTexture", diagnostics);
    s.metallic = m.metallic;
    s.metallicTexture = Texture(m.useMetallicTexture, m.metallicTexturePath, MaterialColorSpace::Linear,
                                Channel(m.metallicChannel), "useMetallicTexture", diagnostics);
    s.roughness = m.roughness;
    s.roughnessTexture = Texture(m.useRoughnessTexture, m.roughnessTexturePath, MaterialColorSpace::Linear,
                                 Channel(m.roughnessChannel), "useRoughnessTexture", diagnostics);
    s.specular = m.specular;
    s.normalTexture = Texture(m.useNormalTexture, m.normalTexturePath, MaterialColorSpace::Linear,
                              MaterialTextureRead::Rgb, "useNormalTexture", diagnostics);
    s.occlusion = m.ao;
    s.occlusionTexture = Texture(m.useAoTexture, m.aoTexturePath, MaterialColorSpace::Linear, Channel(m.aoChannel),
                                 "useAoTexture", diagnostics);
    s.emissionColor = {m.emissive.x, m.emissive.y, m.emissive.z};
    s.emissionIntensity = m.emissiveStrength;
    s.coverage = Coverage(m.blendMode);
    s.opacity = m.opacity;
    s.alphaCutoff = m.opacityMask;
    s.uv = {m.useWorldAlignedTexture ? MaterialUvSource::WorldAligned : MaterialUvSource::Mesh0,
            m.worldTextureScale};
    if (s.coverage == MaterialCoverage::Opaque &&
        std::clamp(s.opacity, 0.0f, 1.0f) < std::clamp(s.alphaCutoff, 0.0f, 1.0f)) {
        Note(diagnostics, "Opaque with opacity below opacityMask: every fragment is cut out");
    }

    // Standard-only and reserved fields become extensions, written only when they differ from their default.
    if (m.reflectionStrength != 1.0f) {
        out.extensions.push_back({kStandardEnvironmentReflection, 1, false, {{"strength", m.reflectionStrength}}});
    }
    if (m.refraction != 0.0f) {
        out.extensions.push_back({kHephaestusRefraction, 1, false, {{"value", m.refraction}}});
        Note(diagnostics, "refraction is reserved: kept as an extension, no renderer reads it");
    }
    std::sort(out.extensions.begin(), out.extensions.end(),
              [](const MaterialExtension& a, const MaterialExtension& b) { return a.id < b.id; });
    DeriveRequirements(out);
    return out;
}

UniversalMaterial LowerMaterialAsset(const MaterialAssetDocument& document, std::vector<std::string>* diagnostics)
{
    UniversalMaterial out = LowerMaterial(document.material, diagnostics);
    out.sourceFormatVersion = document.formatVersion;
    for (const auto& [key, value] : document.root.items()) { // sorted by key: deterministic
        if (key == "graph") {
            if (!value.is_object()) {
                out.preserved[key] = value;
                Note(diagnostics, "\"graph\" is not an object: kept, not interpreted");
                continue;
            }
            // The graph stays in the authored document and draws only through the Standard renderer's compiled
            // program (its IR is derived when it compiles: MaterialGraphIR); its flat values are what other renderers
            // would draw.
            out.requirements.required |= uint32_t(MaterialFeature::MaterialGraph);
            out.requirements.rendererSpecific.push_back(kStandardMaterialGraph);
        } else if (key == "extensions") {
            if (!value.is_object()) {
                out.preserved[key] = value;
                Note(diagnostics, "\"extensions\" is not an object: kept, not interpreted");
                continue;
            }
            for (const auto& [id, entry] : value.items()) {
                MaterialExtension extension;
                std::string problem;
                if (!ParseExtension(id, entry, extension, problem)) {
                    out.preserved["extensions"][id] = entry;
                    Note(diagnostics, "Extension \"" + id + "\": " + problem + "; kept, not interpreted");
                } else if (out.FindExtension(id)) {
                    out.preserved["extensions"][id] = entry;
                    Note(diagnostics, "Extension \"" + id + "\" is also derived from a material field; the field "
                                      "wins, the authored entry is kept, not interpreted");
                } else {
                    out.extensions.push_back(std::move(extension));
                }
            }
        } else if (!IsMaterialAssetKey(key)) {
            out.preserved[key] = value;
            Note(diagnostics, "\"" + key + "\" is not a material key: kept, not interpreted");
        }
    }
    std::sort(out.extensions.begin(), out.extensions.end(),
              [](const MaterialExtension& a, const MaterialExtension& b) { return a.id < b.id; });
    return out;
}

} // namespace Hephaestus

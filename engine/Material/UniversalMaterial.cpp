#include "UniversalMaterial.h"

#include "MaterialGraphEvaluator.h"
#include "MaterialGraphIR.h"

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
    case MaterialBlendMode::Multiply: return MaterialCoverage::Multiply;
    case MaterialBlendMode::Multiply2x: return MaterialCoverage::Multiply2x;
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
        if (s.emissionTexture) r.required |= uint32_t(MaterialFeature::EmissionMap);
    }
    switch (s.coverage) {
    case MaterialCoverage::Masked: r.required |= uint32_t(MaterialFeature::Masked); break;
    case MaterialCoverage::Blended: r.required |= uint32_t(MaterialFeature::Blended); break;
    case MaterialCoverage::Additive: r.required |= uint32_t(MaterialFeature::Additive); break;
    case MaterialCoverage::Multiply:
    case MaterialCoverage::Multiply2x: r.required |= uint32_t(MaterialFeature::MultiplyBlend); break;
    case MaterialCoverage::Opaque: break;
    }
    if (s.lightmap) r.required |= uint32_t(MaterialFeature::Lightmap);
    if (!s.layers.empty()) r.required |= uint32_t(MaterialFeature::Layers);
    if (s.deformWave.function != MaterialWave::Function::None) r.required |= uint32_t(MaterialFeature::VertexDeform);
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

void AddOnce(std::vector<std::string>& list, std::string value)
{
    if (std::find(list.begin(), list.end(), value) == list.end()) list.push_back(std::move(value));
}

} // namespace

void ApplyMaterialGraphRequirements(const MaterialEditor::MaterialGraphIR& ir, MaterialRequirements& r)
{
    using MaterialEditor::NodeType;
    r.required |= uint32_t(MaterialFeature::MaterialGraph);
    for (const MaterialEditor::GraphNodeUse& use : ir.nodes) {
        if (use.type == NodeType::Custom || use.type == NodeType::Unknown) AddOnce(r.rendererSpecific, kStandardGlsl);
    }
    for (const MaterialEditor::GraphDiagnostic& warning : ir.warnings) {
        const auto use = std::find_if(ir.nodes.begin(), ir.nodes.end(),
                                      [&](const MaterialEditor::GraphNodeUse& u) { return u.node == warning.node; });
        AddOnce(r.unsupported, "graph." + (use != ir.nodes.end() ? use->typeName : std::string("MaterialOutput")));
    }
    const bool otherErrors = std::any_of(ir.errors.begin(), ir.errors.end(), [&](const MaterialEditor::GraphDiagnostic& e) {
        return std::none_of(ir.nodes.begin(), ir.nodes.end(), [&](const MaterialEditor::GraphNodeUse& u) {
            return u.node == e.node && u.type == NodeType::Unknown;
        });
    });
    if (otherErrors) AddOnce(r.unsupported, "graph.invalid");
    std::sort(r.rendererSpecific.begin(), r.rendererSpecific.end());
    std::sort(r.unsupported.begin(), r.unsupported.end());
}

std::vector<MaterialParameter> GraphMaterialParameters(const MaterialEditor::MaterialGraphIR& ir)
{
    using MaterialEditor::NodeType;
    std::vector<MaterialParameter> out;
    out.reserve(ir.parameters.size());
    for (const MaterialEditor::GraphParameter& declared : ir.parameters) {
        MaterialParameter parameter;
        parameter.name = declared.name;
        parameter.node = static_cast<uint32_t>(declared.node);
        const auto& v = declared.value;
        switch (declared.kind) {
        case NodeType::TextureParameter:
            parameter.type = MaterialParameter::Type::Texture;
            parameter.value = declared.texture >= 0 && size_t(declared.texture) < ir.textures.size()
                                  ? nlohmann::json(ir.textures[size_t(declared.texture)].path)
                                  : nlohmann::json("");
            break;
        case NodeType::ColorParameter:
            parameter.type = MaterialParameter::Type::MaterialRgb;
            parameter.value = nlohmann::json::array({v[0], v[1], v[2]});
            break;
        case NodeType::Vector2Parameter:
            parameter.type = MaterialParameter::Type::Float2;
            parameter.value = nlohmann::json::array({v[0], v[1]});
            break;
        case NodeType::BoolParameter:
        case NodeType::StaticSwitchParameter:
            parameter.type = MaterialParameter::Type::Bool;
            parameter.value = v[0] != 0.0f ? 1 : 0;
            parameter.compileTime = declared.kind == NodeType::StaticSwitchParameter;
            break;
        default:
            parameter.type = MaterialParameter::Type::Float;
            parameter.value = v[0];
            break;
        }
        out.push_back(std::move(parameter));
    }
    std::sort(out.begin(), out.end(), [](const MaterialParameter& a, const MaterialParameter& b) {
        return a.name != b.name ? a.name < b.name : a.node < b.node;
    });
    return out;
}

namespace {

bool ParseFallback(const json& value, MaterialFallback& out)
{
    if (!value.is_object()) return false;
    for (const auto& [key, entry] : value.items()) {
        if (key != "fallback" || !entry.is_string()) return false;
        const std::string mode = entry.get<std::string>();
        if (mode == "none") out = MaterialFallback::None;
        else if (mode == "surface") out = MaterialFallback::Surface;
        else if (mode == "diagnostic") out = MaterialFallback::Diagnostic;
        else return false;
    }
    return true;
}

} // namespace

const UniversalMaterial& DiagnosticMaterial()
{
    static const UniversalMaterial material = [] {
        UniversalMaterial m;
        m.surface.baseColor = {0.0f, 0.0f, 0.0f};
        m.surface.roughness = 1.0f;
        m.surface.specular = 0.0f;
        m.surface.emissionColor = {1.0f, 0.0f, 1.0f};
        m.surface.emissionIntensity = 1.0f;
        m.requirements.required = uint32_t(MaterialFeature::Emission);
        return m;
    }();
    return material;
}

bool UniversalMaterial::Portable() const
{
    return requirements.rendererSpecific.empty() && requirements.unsupported.empty() &&
           std::none_of(extensions.begin(), extensions.end(), [](const MaterialExtension& e) { return e.required; });
}

const MaterialExtension* UniversalMaterial::FindExtension(const std::string& id) const
{
    const auto it = std::find_if(extensions.begin(), extensions.end(),
                                 [&](const MaterialExtension& e) { return e.id == id; });
    return it != extensions.end() ? &*it : nullptr;
}

UniversalMaterial LowerMaterial(const RenderMaterial& m, std::vector<std::string>* diagnostics)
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
    s.emissionTexture = Texture(m.useEmissiveTexture, m.emissiveTexturePath, MaterialColorSpace::Srgb,
                                MaterialTextureRead::Rgb, "useEmissiveTexture", diagnostics);
    s.emissionIntensity = m.emissiveStrength;
    s.coverage = Coverage(m.blendMode);
    s.opacity = m.opacity;
    s.alphaCutoff = m.opacityMask;
    s.uv = {m.useWorldAlignedTexture ? MaterialUvSource::WorldAligned : MaterialUvSource::Mesh0,
            m.worldTextureScale};
    s.lightmap = Texture(m.useLightmap, m.lightmapTexturePath, MaterialColorSpace::Srgb, MaterialTextureRead::Rgb,
                         "useLightmap", diagnostics);
    s.layers = m.layers;
    if (s.layers.size() > kMaxMaterialLayers) {
        Note(diagnostics, "Only the first " + std::to_string(kMaxMaterialLayers) + " layers are drawn");
        s.layers.resize(kMaxMaterialLayers);
    }
    if (m.deformWave.function != MaterialWave::Function::None) { // a still material's leftover numbers mean nothing
        s.deformWave = m.deformWave;
        s.deformSpread = m.deformSpread;
    }
    if (s.coverage == MaterialCoverage::Opaque &&
        std::clamp(s.opacity, 0.0f, 1.0f) < std::clamp(s.alphaCutoff, 0.0f, 1.0f)) {
        Note(diagnostics, "Opaque with opacity below opacityMask: every fragment is cut out");
    }

    // Standard-only and reserved fields become extensions, written only when they differ from their default.
    if (m.reflectionStrength != 1.0f) {
        out.extensions.push_back({kStandardEnvironmentReflection, 1, false, {{"strength", m.reflectionStrength}}});
    }
    if (m.emissiveLight > 0.0f) {
        out.extensions.push_back({kStandardEmissiveLight, 1, false, {{"strength", m.emissiveLight}}});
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

UniversalMaterial LowerMaterialAsset(const MaterialAssetDocument& document, std::vector<std::string>* diagnostics,
                                     LoweredMaterialGraph* graphOut)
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
            // The graph stays in the authored document; its IR says what it computes and needs. Standard draws it
            // through the program compiled from that IR (.hemshader); its flat values are the surface fallback.
            MaterialEditor::Graph graph;
            std::vector<std::string> graphWarnings;
            MaterialEditor::MaterialGraphIR ir;
            bool needsProgram = false;
            if (MaterialEditor::ParseMaterialGraph(value, graph, graphWarnings)) {
                ir = MaterialEditor::LowerMaterialGraph(graph);
                needsProgram = MaterialEditor::GraphNeedsCompiledShader(graph);
            } else {
                ir.ok = false;
                for (std::string& warning : graphWarnings) ir.errors.push_back({0, std::move(warning), {}});
                if (ir.errors.empty()) ir.errors.push_back({0, "the graph cannot be read", {}});
            }
            ApplyMaterialGraphRequirements(ir, out.requirements);
            out.parameters = GraphMaterialParameters(ir);
            if (graphOut) {
                graphOut->ir = std::make_shared<const MaterialEditor::MaterialGraphIR>(std::move(ir));
                graphOut->needsProgram = needsProgram;
            }
        } else if (key == "compatibility") {
            if (!ParseFallback(value, out.fallback)) {
                out.preserved[key] = value;
                Note(diagnostics, "\"compatibility\" is not {\"fallback\": \"none\", \"surface\" or \"diagnostic\"}: "
                                  "kept, not interpreted");
            }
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

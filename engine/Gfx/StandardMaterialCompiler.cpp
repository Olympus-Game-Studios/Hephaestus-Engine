#include "StandardMaterialCompiler.h"

#include "../Assets/CompiledMaterialShader.h"
#include "../Material/UniversalMaterial.h"

#include <cstring>
#include <iterator>
#include <optional>

namespace Hephaestus {
namespace {

/// A number in an extension's values, or fallback when the extension, the key or a number is missing.
float ExtensionNumber(const UniversalMaterial& material, const char* id, const char* key, float fallback)
{
    for (const MaterialExtension& extension : material.extensions) { // no temporary std::string per lookup
        if (extension.id != id) continue;
        if (!extension.values.is_object()) return fallback;
        const auto value = extension.values.find(key);
        return value != extension.values.end() && value->is_number() ? value->get<float>() : fallback;
    }
    return fallback;
}

/// The R..A channel index a scalar map reads (0 when it reads several).
uint32_t ChannelIndex(MaterialTextureRead read)
{
    switch (read) {
    case MaterialTextureRead::G: return 1;
    case MaterialTextureRead::B: return 2;
    case MaterialTextureRead::A: return 3;
    default: return 0;
    }
}

} // namespace

uint32_t StandardBlendMode(MaterialCoverage coverage)
{
    switch (coverage) {
    case MaterialCoverage::Blended: return 1;
    case MaterialCoverage::Additive: return 2;
    case MaterialCoverage::Masked: return 3;
    case MaterialCoverage::Opaque: break;
    }
    return 0;
}

bool CompileStandardMaterial(const UniversalMaterial* material, const CompiledMaterialShader* program,
                             StandardTextureSlots& textures, MaterialUBO& out, uint32_t graphParameterBase)
{
    std::memset(&out, 0, sizeof(out));
    const uint32_t fallback = textures.DefaultSlot();
    out.albedoTextureIndex = out.normalTextureIndex = out.roughnessTextureIndex = out.metallicTextureIndex =
        out.aoTextureIndex = fallback;
    static const UniversalMaterial defaults;
    const UniversalMaterial& m = material ? *material : defaults;
    const UniversalSurface& s = m.surface;
    bool complete = true;

    out.albedo = Vec3(s.baseColor.x, s.baseColor.y, s.baseColor.z);
    out.metallic = s.metallic;
    out.emissive = Vec3(s.emissionColor.x, s.emissionColor.y, s.emissionColor.z);
    out.roughness = s.roughness;
    out.ao = s.occlusion;
    out.emissiveStrength = s.emissionIntensity;
    auto texture = [&](const std::optional<MaterialTexture>& map, uint32_t& use, uint32_t& slot) {
        if (!map) return;
        slot = textures.Slot(map->path, map->colorSpace == MaterialColorSpace::Linear);
        use = slot != fallback ? 1u : 0u;
        complete &= use != 0;
    };
    texture(s.baseColorTexture, out.useAlbedoTexture, out.albedoTextureIndex);
    texture(s.normalTexture, out.useNormalTexture, out.normalTextureIndex);
    texture(s.roughnessTexture, out.useRoughnessTexture, out.roughnessTextureIndex);
    texture(s.metallicTexture, out.useMetallicTexture, out.metallicTextureIndex);
    texture(s.occlusionTexture, out.useAoTexture, out.aoTextureIndex);
    // A map that is not drawn reads no channel: its bits stay 0, so materials differing only there share an entry.
    out.textureChannels = (s.roughnessTexture ? ChannelIndex(s.roughnessTexture->read) : 0u) |
                          (s.metallicTexture ? ChannelIndex(s.metallicTexture->read) << 2 : 0u) |
                          (s.occlusionTexture ? ChannelIndex(s.occlusionTexture->read) << 4 : 0u);
    out.useWorldAlignedTexture = s.uv.source == MaterialUvSource::WorldAligned ? 1u : 0u;
    out.worldTextureScale = s.uv.worldScale;
    out.reflectionStrength = ExtensionNumber(m, kStandardEnvironmentReflection, "strength", 1.0f);
    out.specular = s.specular;
    out.opacity = s.opacity;
    out.opacityMask = s.alphaCutoff;
    out.refraction = ExtensionNumber(m, kHephaestusRefraction, "value", 0.0f); // reserved: no shader reads it
    out.blendMode = StandardBlendMode(s.coverage);
    if (program) {
        out.graphParameterBase = program->parameters.empty() ? 0u : graphParameterBase;
        const auto& graphTextures = program->textures;
        for (size_t i = 0; i < graphTextures.size() && i < std::size(out.graphTextureSlots); ++i) {
            out.graphTextureSlots[i] = textures.Slot(graphTextures[i].path, graphTextures[i].linear);
            complete &= graphTextures[i].path.empty() || out.graphTextureSlots[i] != fallback;
        }
    }
    return complete;
}

void StandardGraphParameterValues(const UniversalMaterial* material, const CompiledMaterialShader& program,
                                  std::vector<std::array<float, 4>>& out)
{
    out.clear();
    out.reserve(program.parameters.size());
    for (const CompiledMaterialShader::Parameter& compiled : program.parameters) {
        std::array<float, 4> value = compiled.value;
        const MaterialParameter* authored = nullptr;
        if (material) {
            for (const MaterialParameter& parameter : material->parameters) {
                if (parameter.node == compiled.node && !parameter.compileTime &&
                    parameter.type != MaterialParameter::Type::Texture) {
                    authored = &parameter;
                    break;
                }
            }
        }
        if (authored && authored->value.is_number()) {
            value = {authored->value.get<float>(), 0.0f, 0.0f, 0.0f};
        } else if (authored && authored->value.is_array()) {
            value = {};
            for (size_t c = 0; c < compiled.components && c < authored->value.size(); ++c) {
                if (authored->value[c].is_number()) value[c] = authored->value[c].get<float>();
            }
        }
        out.push_back(value);
    }
}

void ApplyStandardParticleColor(MaterialUBO& material, const Vec3& tint, float alpha)
{
    material.albedo = Vec3(material.albedo.x * tint.x, material.albedo.y * tint.y, material.albedo.z * tint.z);
    material.opacity *= alpha;
    if (material.blendMode == StandardBlendMode(MaterialCoverage::Opaque)) {
        material.blendMode = StandardBlendMode(MaterialCoverage::Blended);
    }
}

} // namespace Hephaestus

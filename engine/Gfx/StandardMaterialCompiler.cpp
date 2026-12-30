#include "StandardMaterialCompiler.h"

#include "../Assets/CompiledMaterialShader.h"
#include "../Material/UniversalMaterial.h"
#include "../Render/RenderMaterialRegistry.h"

#include <algorithm>
#include <bit>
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

using LayerValue = RenderParameterBlocks::Value;

/// One layer as shaders/material_layers.glsl reads it. Integers are stored by their bits.
void PackLayer(const MaterialLayer& layer, const uint32_t (&frames)[MaterialLayer::kMaxFrames], uint32_t frameCount,
               bool hasLightmap, LayerValue* out)
{
    const auto bits = [](uint32_t value) { return std::bit_cast<float>(value); };
    const auto wave = [](const MaterialWave& w) { return LayerValue{w.base, w.amplitude, w.phase, w.frequency}; };
    const MaterialLayer::Source source = layer.source == MaterialLayer::Source::Lightmap && !hasLightmap
                                             ? MaterialLayer::Source::White
                                             : layer.source;
    out[0] = {bits(uint32_t(source) | (layer.clamp ? 0x100u : 0u) | (layer.environment ? 0x200u : 0u)),
              bits(uint32_t(layer.src) | uint32_t(layer.dst) << 8 | uint32_t(layer.alphaTest) << 16 |
                   uint32_t(layer.color) << 24),
              bits(frameCount),
              bits(uint32_t(layer.colorWave.function) | uint32_t(layer.alphaWave.function) << 8 |
                   uint32_t(layer.stretch.function) << 16)};
    out[1] = {bits(frames[0]), bits(frames[1]), bits(frames[2]), bits(frames[3])};
    out[2] = {bits(frames[4]), bits(frames[5]), bits(frames[6]), bits(frames[7])};
    out[3] = wave(layer.colorWave);
    out[4] = wave(layer.alphaWave);
    out[5] = {layer.constantColor[0], layer.constantColor[1], layer.constantColor[2], layer.frameRate};
    out[6] = {layer.scale[0], layer.scale[1], layer.scroll[0], layer.scroll[1]};
    out[7] = {layer.rotation, layer.turbulenceAmplitude, layer.turbulenceFrequency, layer.turbulencePhase};
    out[8] = wave(layer.stretch);
    out[9] = {layer.specularOrigin[0], layer.specularOrigin[1], layer.specularOrigin[2], 0.0f};
}

} // namespace

void ForEachStandardLayerTexture(const std::array<float, 4>* vec4s, uint32_t layerCount,
                                 const std::function<void(uint32_t slot)>& visit)
{
    for (uint32_t layer = 0; layer < layerCount; ++layer, vec4s += kStandardLayerVec4s) {
        for (uint32_t i = 0; i < MaterialLayer::kMaxFrames; ++i) {
            visit(std::bit_cast<uint32_t>(vec4s[1 + i / 4][i % 4]));
        }
    }
}

bool StandardProgramOutdated(const UniversalMaterial& material, const CompiledMaterialShader& program)
{
    return program.interfaceVersion < kLayeredMaterialShaderInterfaceVersion &&
           (material.requirements.required &
            (MaterialFeature::Lightmap | MaterialFeature::Layers | MaterialFeature::MultiplyBlend)) != 0;
}

uint32_t StandardBlendMode(MaterialCoverage coverage)
{
    switch (coverage) {
    case MaterialCoverage::Blended: return 1;
    case MaterialCoverage::Additive: return 2;
    case MaterialCoverage::Masked: return 3;
    case MaterialCoverage::Multiply: return 4;
    case MaterialCoverage::Multiply2x: return 5;
    case MaterialCoverage::Opaque: break;
    }
    return 0;
}

bool CompileStandardMaterial(const UniversalMaterial* material, const CompiledMaterialShader* program,
                             StandardTextureSlots& textures, MaterialUBO& out, uint32_t graphParameterBase,
                             RenderParameterBlocks* blocks)
{
    std::memset(&out, 0, sizeof(out));
    const uint32_t fallback = textures.DefaultSlot();
    out.albedoTextureIndex = out.normalTextureIndex = out.roughnessTextureIndex = out.metallicTextureIndex =
        out.aoTextureIndex = fallback;
    static const UniversalMaterial defaults;
    const UniversalMaterial& m = material ? *material : defaults;
    const UniversalSurface& s = m.surface;
    bool complete = true;
    const bool oldProgram = program && program->interfaceVersion < kLayeredMaterialShaderInterfaceVersion;
    // The slot of a texture the shader can address, and whether the texture itself is there.
    auto slotOf = [&](const std::string& path, TextureUsage usage) {
        const uint32_t slot = textures.Slot(path, usage);
        complete &= path.empty() || slot != fallback;
        return oldProgram && slot >= kOldMaterialTextureSlots ? fallback : slot;
    };

    out.albedo = Vec3(s.baseColor.x, s.baseColor.y, s.baseColor.z);
    out.metallic = s.metallic;
    out.emissive = Vec3(s.emissionColor.x, s.emissionColor.y, s.emissionColor.z);
    out.roughness = s.roughness;
    out.ao = s.occlusion;
    out.emissiveStrength = s.emissionIntensity;
    out.emissiveLight = ExtensionNumber(m, kStandardEmissiveLight, "strength", 0.0f);
    auto texture = [&](const std::optional<MaterialTexture>& map, uint32_t& use, uint32_t& slot,
                       TextureUsage data = TextureUsage::Mask) {
        if (!map) return;
        slot = slotOf(map->path, map->colorSpace == MaterialColorSpace::Linear ? data : TextureUsage::Colour);
        use = slot != fallback ? 1u : 0u;
    };
    texture(s.baseColorTexture, out.useAlbedoTexture, out.albedoTextureIndex);
    texture(s.normalTexture, out.useNormalTexture, out.normalTextureIndex, TextureUsage::TangentNormal);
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
            out.graphTextureSlots[i] = slotOf(graphTextures[i].path, graphTextures[i].linear ? TextureUsage::Mask : TextureUsage::Colour);
        }
    }
    uint32_t useLightmap = 0, lightmapSlot = fallback;
    texture(s.lightmap, useLightmap, lightmapSlot);
    out.lightmapTextureIndex = useLightmap ? lightmapSlot : 0u;
    uint32_t useEmissive = 0, emissiveSlot = fallback;
    texture(s.emissionTexture, useEmissive, emissiveSlot);
    out.emissiveTextureIndex = useEmissive ? emissiveSlot : 0u;
    if (blocks && !s.layers.empty()) {
        std::array<LayerValue, kMaxMaterialLayers * kStandardLayerVec4s> packed{};
        out.layerCount = static_cast<uint32_t>(std::min(s.layers.size(), kMaxMaterialLayers));
        for (uint32_t i = 0; i < out.layerCount; ++i) {
            const MaterialLayer& layer = s.layers[i];
            const size_t frameCount = std::min(layer.frames.size(), MaterialLayer::kMaxFrames);
            uint32_t frames[MaterialLayer::kMaxFrames];
            std::fill(std::begin(frames), std::end(frames), fallback);
            for (size_t f = 0; f < frameCount; ++f) frames[f] = slotOf(layer.frames[f], TextureUsage::Colour);
            PackLayer(layer, frames, static_cast<uint32_t>(frameCount), useLightmap != 0, &packed[i * kStandardLayerVec4s]);
        }
        out.layerBase = blocks->Acquire(packed.data(), out.layerCount * kStandardLayerVec4s);
    }
    if (blocks && s.deformWave.function != MaterialWave::Function::None) {
        const LayerValue packed[kStandardDeformVec4s] = {
            {s.deformWave.base, s.deformWave.amplitude, s.deformWave.phase, s.deformWave.frequency},
            {std::bit_cast<float>(uint32_t(s.deformWave.function)), s.deformSpread, 0.0f, 0.0f}};
        out.deformBase = blocks->Acquire(packed, kStandardDeformVec4s);
    }
    if (out.layerCount || useLightmap || out.blendMode == 2 || out.blendMode >= 4) out.textureChannels |= kStandardUnlit;
    const bool cutOut = out.opacity < out.opacityMask && out.opacity < 1.0f && out.opacityMask > 0.0f;
    if (out.blendMode == 0 && !(out.textureChannels & kStandardUnlit) && !useEmissive && !cutOut) {
        out.textureChannels |= kStandardCommon;
    }
    return complete;
}

bool StandardMaterialAnimates(const MaterialUBO& material, const RenderParameterBlocks& blocks)
{
    if (material.deformBase != 0) return true;
    for (uint32_t i = 0; i < material.layerCount && material.layerBase != 0; ++i) {
        const LayerValue* layer = blocks.Data() + material.layerBase + i * kStandardLayerVec4s; // PackLayer
        const uint32_t frames = std::bit_cast<uint32_t>(layer[0][2]), waves = std::bit_cast<uint32_t>(layer[0][3]);
        if (waves != 0 || (frames > 1 && layer[5][3] > 0.0f) || layer[6][2] != 0.0f || layer[6][3] != 0.0f ||
            layer[7][0] != 0.0f || layer[7][1] != 0.0f) return true;
    }
    return false;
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

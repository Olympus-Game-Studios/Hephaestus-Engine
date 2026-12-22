#pragma once

// The Standard renderer's material compiler (A4.4). It turns a material's universal semantics (UniversalMaterial)
// into the data the Standard surface shaders read: one MaterialUBO per material, stored in the persistent material
// registry. Everything Standard-specific about materials lives here: the GPU layout, texture slots, blend mode
// numbering and the slots a compiled Material Graph program samples. Pipelines and descriptors stay with the renderer.
// docs/universal-rendering/UNIVERSAL_MATERIALS_A4.md describes the contract.

#include "../Core/Math.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace Hephaestus {

struct UniversalMaterial;
struct CompiledMaterialShader;
enum class MaterialCoverage : uint8_t;

/// Raised whenever the same UniversalMaterial would compile to different data. Compiled data is never stored
/// outside the running renderer, so a new version only needs every entry rebuilt, which a renderer start does.
inline constexpr uint32_t kStandardMaterialCompilerVersion = 1;

/// One material as the Standard shaders read it (shaders/triangle.frag, material_common.glsl). The layout is part of
/// kMaterialShaderInterfaceVersion: compiled Material Graph programs read it too.
struct alignas(16) MaterialUBO {
    Vec3 albedo;
    float albedoPadding;
    float metallic;
    float metallicPadding0;
    float metallicPadding1;
    float metallicPadding2;
    Vec3 emissive;
    float emissivePadding;
    float roughness;
    float ao;
    float emissiveStrength;
    uint32_t useAlbedoTexture;
    uint32_t albedoTextureIndex;
    uint32_t useNormalTexture;
    uint32_t normalTextureIndex;
    uint32_t useRoughnessTexture;
    uint32_t roughnessTextureIndex;
    uint32_t useMetallicTexture;
    uint32_t metallicTextureIndex;
    uint32_t useAoTexture;
    uint32_t aoTextureIndex;
    uint32_t useWorldAlignedTexture;
    float worldTextureScale;
    float reflectionStrength;
    float specular;
    float opacity;
    float opacityMask;
    float refraction;
    uint32_t blendMode;       // StandardBlendMode
    uint32_t textureChannels; // roughness, metallic, AO map channel, 2 bits each
    uint32_t graphPadding[2];
    uint32_t graphTextureSlots[16]; // shaders/triangle.frag graphTextureSlots, read by compiled material graphs
};
static_assert(offsetof(MaterialUBO, graphTextureSlots) == 144);

/// The renderer's texture table, as the compiler sees it.
class StandardTextureSlots {
public:
    /// The slot drawn when a texture is missing or not loaded yet.
    virtual uint32_t DefaultSlot() const = 0;
    /// The slot of a texture (a portable asset path), loading it if needed; DefaultSlot() while it is not available.
    /// linear: data read as stored; otherwise sRGB colour, decoded when sampled.
    virtual uint32_t Slot(const std::string& path, bool linear) = 0;

protected:
    ~StandardTextureSlots() = default;
};

/// Standard's blend mode numbers (MaterialUBO::blendMode, translucent pipeline index): 0 opaque, 1 alpha blend,
/// 2 additive, 3 masked.
uint32_t StandardBlendMode(MaterialCoverage coverage);
inline bool IsStandardTranslucent(uint32_t blendMode) { return blendMode == 1 || blendMode == 2; }

/// Compiles material (null: the default material) for the Standard shaders. program: the Material Graph program the
/// material is drawn with, whose textures fill graphTextureSlots; null when it draws with the surface shader.
/// Returns false when a texture is not available yet: the data is usable, and compiled again once it loads.
bool CompileStandardMaterial(const UniversalMaterial* material, const CompiledMaterialShader* program,
                             StandardTextureSlots& textures, MaterialUBO& out);

/// Particles tint their material over their life: base colour times tint, opacity times alpha, and an opaque
/// material blends so that it can fade. Applied to the compiled data of the emitter's material.
void ApplyStandardParticleColor(MaterialUBO& material, const Vec3& tint, float alpha);

} // namespace Hephaestus

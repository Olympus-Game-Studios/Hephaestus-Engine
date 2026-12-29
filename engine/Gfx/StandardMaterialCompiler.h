#pragma once

// The Standard renderer's material compiler (A4.4). It turns a material's universal semantics (UniversalMaterial)
// into the data the Standard surface shaders read: one MaterialUBO per material, stored in the persistent material
// registry. Everything Standard-specific about materials lives here: the GPU layout, texture slots, blend mode
// numbering and the slots a compiled Material Graph program samples. Pipelines and descriptors stay with the renderer.
// docs/universal-rendering/UNIVERSAL_MATERIALS_A4.md describes the contract.

#include "../Assets/TextureFormat.h"
#include "../Core/Math.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Hephaestus {

struct UniversalMaterial;
struct CompiledMaterialShader;
class RenderParameterBlocks;
enum class MaterialCoverage : uint8_t;

/// Raised whenever the same UniversalMaterial would compile to different data. Compiled data is never stored
/// outside the running renderer, so a new version only needs every entry rebuilt, which a renderer start does.
inline constexpr uint32_t kStandardMaterialCompilerVersion = 5;

/// One material as the Standard shaders read it (shaders/triangle.frag, material_common.glsl). The layout is part of
/// kMaterialShaderInterfaceVersion: compiled Material Graph programs read it too.
struct alignas(16) MaterialUBO {
    Vec3 albedo;
    float albedoPadding;
    float metallic;
    uint32_t emissiveTextureIndex; // glow map; 0 (the default texture's slot): none
    float metallicPadding1;
    float metallicPadding2;
    Vec3 emissive;
    float emissiveLight;      // how much the glow lights nearby surfaces (EmissiveLights.h); no shader reads it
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
    uint32_t textureChannels; // roughness, metallic, AO map channel, 2 bits each; kStandardUnlit
    uint32_t graphParameterBase; // first vec4 of the material's graph parameter block (binding 9); 0: none
    uint32_t deformBase;      // first of the vertex deformation's two vec4s (triangle.vert); 0: none
    uint32_t graphTextureSlots[16]; // shaders/triangle.frag graphTextureSlots, read by compiled material graphs
    uint32_t surfaceDetail;       // bits below; the material alone leaves it 0, the draw list fills it per mesh
    uint32_t lightmapTextureIndex; // 0 (the default texture's slot): no lightmap
    uint32_t layerCount;
    uint32_t layerBase;           // first vec4 of the layers (kStandardLayerVec4s each) in the parameter blocks
};
// Compiled Material Graph programs hold these offsets: moving a field needs a new kMaterialShaderInterfaceVersion.
static_assert(offsetof(MaterialUBO, metallic) == 16 && offsetof(MaterialUBO, emissive) == 32);
static_assert(offsetof(MaterialUBO, roughness) == 48 && offsetof(MaterialUBO, useAlbedoTexture) == 60);
static_assert(offsetof(MaterialUBO, worldTextureScale) == 104 && offsetof(MaterialUBO, blendMode) == 128);
static_assert(offsetof(MaterialUBO, graphParameterBase) == 136);
static_assert(offsetof(MaterialUBO, graphTextureSlots) == 144 && offsetof(MaterialUBO, lightmapTextureIndex) == 212);
static_assert(offsetof(MaterialUBO, layerBase) == 220 && sizeof(MaterialUBO) == 224);

/// Bit of MaterialUBO::textureChannels: no dynamic light reaches the surface (layers, a lightmap, additive or multiply
/// blending), so triangle.frag draws it with unlitColor.
inline constexpr uint32_t kStandardUnlit = 0x100;

/// MaterialUBO::surfaceDetail: the low 16 bits hold the slot of the mesh's detail normals (DetailBake.h).
inline constexpr uint32_t kSurfaceDetailNormals = 0x10000; ///< draw with the map's normals (a simpler version is drawn)
inline constexpr uint32_t kSurfaceDetailBaked = 0x20000;   ///< the mesh has surface detail (the Levels view)
inline constexpr uint32_t kSurfaceDetailLevelShift = 18;   ///< the version drawn, 3 bits (the Levels view)

/// Vec4s a texture layer takes in the parameter blocks (shaders/material_layers.glsl).
inline constexpr uint32_t kStandardLayerVec4s = 10;
/// Vec4s a vertex deformation takes there (shaders/triangle.vert).
inline constexpr uint32_t kStandardDeformVec4s = 2;

/// The renderer's texture table, as the compiler sees it.
class StandardTextureSlots {
public:
    /// The slot drawn when a texture is missing or not loaded yet.
    virtual uint32_t DefaultSlot() const = 0;
    /// The slot of a texture (a portable asset path), loading it if needed; DefaultSlot() while it is not available.
    /// usage: Colour is sRGB, decoded when sampled; the others are data read as stored, prepared for what reads them
    /// (a TangentNormal may hold X and Y only).
    virtual uint32_t Slot(const std::string& path, TextureUsage usage) = 0;

protected:
    ~StandardTextureSlots() = default;
};

/// Standard's blend mode numbers (MaterialUBO::blendMode, translucent pipeline index): 0 opaque, 1 alpha blend,
/// 2 additive, 3 masked, 4 multiply, 5 multiply 2x.
uint32_t StandardBlendMode(MaterialCoverage coverage);
inline bool IsStandardTranslucent(uint32_t blendMode) { return blendMode != 0 && blendMode != 3; }

/// Whether the surface shader draws the material without its layer, lightmap, glow map, unlit, cut-out and blending code
/// (triangle.frag COMMON_SURFACE) and gives the same picture. Not for materials with a graph program.
inline bool IsStandardCommonSurface(const MaterialUBO& material)
{
    return material.blendMode == 0 && material.emissiveTextureIndex == 0 && (material.textureChannels & kStandardUnlit) == 0 &&
           (material.opacity >= material.opacityMask || material.opacity >= 1.0f || material.opacityMask <= 0.0f);
}

/// Compiles material (null: the default material) for the Standard shaders. program: the Material Graph bindings the
/// material is drawn with, whose textures fill graphTextureSlots; null when it draws with the surface shader.
/// graphParameterBase: where the renderer placed the program's parameter values (CompiledMaterialShader::parameters)
/// in its parameter block storage. Returns false when a texture is not available yet: the data is usable, and
/// compiled again once it loads. A program from before kLayeredMaterialShaderInterfaceVersion reaches only the first
/// kOldMaterialTextureSlots textures; later ones draw as the default.
/// blocks: where the material's layers and deformation go; the caller owns the references to out.layerBase and
/// out.deformBase. Null: drawn without them.
bool CompileStandardMaterial(const UniversalMaterial* material, const CompiledMaterialShader* program,
                             StandardTextureSlots& textures, MaterialUBO& out, uint32_t graphParameterBase = 0,
                             RenderParameterBlocks* blocks = nullptr);

/// The texture slots compiled layers read (vec4s: layerCount * kStandardLayerVec4s values of a block).
void ForEachStandardLayerTexture(const std::array<float, 4>* vec4s, uint32_t layerCount,
                                 const std::function<void(uint32_t slot)>& visit);

/// The program cannot draw what the material asks for: it is older than lightmaps, layers and multiply blending.
bool StandardProgramOutdated(const UniversalMaterial& material, const CompiledMaterialShader& program);

/// Particles tint their material over their life: base colour times tint, opacity times alpha, and an opaque
/// material blends so that it can fade. Applied to the compiled data of the emitter's material.
void ApplyStandardParticleColor(MaterialUBO& material, const Vec3& tint, float alpha);

/// Whether the material's layers or deformation change its picture on their own (waves, scrolling, animated frames), so
/// temporal accumulation must not hold on to it. blocks: the ones it was compiled with.
bool StandardMaterialAnimates(const MaterialUBO& material, const RenderParameterBlocks& blocks);

/// The values of a graph program's runtime parameters, in its block order (CompiledMaterialShader::parameters), as
/// Standard's parameter block holds them: one vec4 each. A value comes from the material's universal parameter
/// declared by the same graph node when there is one (the authored value), otherwise from the program's file (a
/// program compiled before the graph lost that parameter, or a material without universal semantics: an editor
/// preview).
void StandardGraphParameterValues(const UniversalMaterial* material, const CompiledMaterialShader& program,
                                  std::vector<std::array<float, 4>>& out);

} // namespace Hephaestus

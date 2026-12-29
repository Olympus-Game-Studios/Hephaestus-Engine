#pragma once

// Renderer-independent material semantics (A4.3). A UniversalMaterial says what a material means: reflectance,
// coverage, textures and how they are read, emission, extensions, and what evaluating it requires. It holds no
// pipelines, descriptors, shader programs, GPU layouts or Vulkan resources; each renderer compiles it into its own
// data (the Standard renderer's MaterialUBO from A4.4). Version 1 described what the Standard renderer drew when it was
// introduced, with its conventions made explicit; version 2 adds baked lightmaps, texture layers and multiply coverage; version 3 adds vertex deformation; docs/universal-rendering/UNIVERSAL_MATERIALS_A4.md lists them.
//
// Separate from the authored data (RenderMaterial, the .hematerial document), from identity and revision
// (MaterialStore) and from GPU storage (RenderMaterialRegistry). LowerMaterial turns authored data into it: pure,
// deterministic, no I/O.

#include "MaterialAsset.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace MaterialEditor {
struct MaterialGraphIR;
}

namespace Hephaestus {

/// Schema version of UniversalMaterial. Raised when a field's meaning changes or a field is added that older
/// consumers cannot ignore; lowering always produces the current version.
inline constexpr uint32_t kUniversalMaterialVersion = 4;

enum class MaterialColorSpace : uint8_t {
    Srgb,   ///< colour data, sRGB-encoded: decoded to linear when sampled
    Linear, ///< data (normals, masks, scalars), read as stored
};

/// Which channels of a texture a property reads.
enum class MaterialTextureRead : uint8_t { Rgba, Rgb, R, G, B, A };

enum class MaterialFilter : uint8_t {
    Anisotropic, ///< linear within and between mip levels, with anisotropic filtering at the renderer's level
};
enum class MaterialWrap : uint8_t {
    Repeat, ///< coordinates outside 0..1 tile
};
struct MaterialSampler {
    MaterialFilter filter = MaterialFilter::Anisotropic;
    MaterialWrap wrap = MaterialWrap::Repeat;
    bool operator==(const MaterialSampler&) const = default;
};

/// A texture reference and how it is read. The path is the authored portable asset key, never a resolved file or
/// a GPU resource.
struct MaterialTexture {
    std::string path;
    MaterialColorSpace colorSpace = MaterialColorSpace::Linear;
    MaterialTextureRead read = MaterialTextureRead::Rgb;
    MaterialSampler sampler;
    bool operator==(const MaterialTexture&) const = default;
};

enum class MaterialUvSource : uint8_t {
    Mesh0,        ///< the mesh's first UV set
    WorldAligned, ///< world-space projection on the surface's plane, in repeats per metre (see the design doc)
};
/// Where every texture of the material reads its coordinates. Version 1 has no per-texture tiling, offset or
/// rotation: the Standard renderer has none.
struct MaterialUv {
    MaterialUvSource source = MaterialUvSource::Mesh0;
    float worldScale = 1.0f; ///< WorldAligned: texture repeats per metre (1: one repeat per metre)
    bool operator==(const MaterialUv&) const = default;
};

enum class MaterialCoverage : uint8_t {
    Opaque,   ///< drawn where clamp(opacity) >= clamp(alphaCutoff); texture alpha ignored
    Masked,   ///< binary: drawn where clamp(opacity) * baseColor alpha >= clamp(alphaCutoff), then fully opaque
    Blended,  ///< alpha blending with clamp(opacity) * baseColor alpha, lit
    Additive, ///< added to what is behind, (baseColor + emission) * coverage, unlit
    Multiply,   ///< what is behind x baseColor, faded by coverage toward white, unlit
    Multiply2x, ///< what is behind x 2 x baseColor, faded by coverage toward mid grey, unlit
};

/// A linear RGB triple.
struct MaterialRgb {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    bool operator==(const MaterialRgb&) const = default;
};

/// Surface semantics, version 1. Factors are kept as authored, not clamped: the clamps below are part of how the
/// material is evaluated, so a factor above 1 can still scale a map (roughness 1.5 x map 0.5 = 0.75).
struct UniversalSurface {
    MaterialRgb baseColor{1.0f, 1.0f, 1.0f};        ///< linear reflectance; x texture rgb x vertex colour
    std::optional<MaterialTexture> baseColorTexture;  ///< sRGB, RGBA: alpha is coverage for Masked and Blended
    float metallic = 0.0f;                     ///< x texture channel, then clamped to 0..1
    std::optional<MaterialTexture> metallicTexture;
    float roughness = 0.5f;                    ///< perceptual; x texture channel, then clamped to 0.04..1; GGX alpha = r^2
    std::optional<MaterialTexture> roughnessTexture;
    float specular = 0.5f;                     ///< dielectric reflectance: F0 = 0.08 x clamp(specular, 0, 1)
    std::optional<MaterialTexture> normalTexture; ///< tangent space, linear RGB unpacked as x2-1 (see the design doc)
    float occlusion = 1.0f;                    ///< x texture channel; scales approximated indirect light only
    std::optional<MaterialTexture> occlusionTexture;
    MaterialRgb emissionColor{0.0f, 0.0f, 0.0f};    ///< linear; radiance = emissionColor x emissionIntensity
    std::optional<MaterialTexture> emissionTexture; ///< sRGB: x texture rgb
    float emissionIntensity = 0.0f;            ///< scene-linear units, added after lighting, before exposure
    MaterialCoverage coverage = MaterialCoverage::Opaque;
    float opacity = 1.0f;
    float alphaCutoff = 1.0f;                  ///< Opaque and Masked threshold (authored "opacityMask")
    MaterialUv uv;
    /// Baked lighting at the mesh's second UV set, sRGB: replaces every dynamic light, ambient and probe term.
    std::optional<MaterialTexture> lightmap;
    /// Texture layers (at most kMaxMaterialLayers) drawn over each other in order; when present they make the whole
    /// colour, lighting included. Their frames are sRGB. A layer reading a missing lightmap is white.
    std::vector<MaterialLayer> layers;
    /// Vertices pushed along their normals by the wave (metres), its phase offset by (x + y + z) * deformSpread. Drawing
    /// only: shadows, picking and outlines use the still mesh. Function None: still.
    MaterialWave deformWave;
    float deformSpread = 0.0f;
    bool operator==(const UniversalSurface&) const = default;
};

/// A namespaced, versioned addition to the surface. An extension adds meaning; it never changes what the surface
/// fields mean. A renderer that does not interpret an optional extension draws the surface without it (reported); a
/// required one makes the material unsupported by that renderer unless a fallback applies (MaterialCompatibility.h).
struct MaterialExtension {
    std::string id;          ///< "<namespace>.<name>", e.g. "standard.environmentReflection"
    uint32_t version = 1;
    bool required = false;
    nlohmann::json values = nlohmann::json::object();
    bool operator==(const MaterialExtension&) const = default;
};

/// A named value a material exposes for instances and runtime code to override. Flat materials have none: each of
/// their values is a surface field. A graph's parameter nodes that its outputs reach fill this when the graph is
/// lowered (A4.7). Renderer-independent: how a renderer stores the value (Standard: a vec4 in the material's parameter
/// block) is that renderer's business (docs/universal-rendering/MATERIAL_PARAMETER_ARCHITECTURE.md).
struct MaterialParameter {
    enum class Type : uint8_t { Float, Float2, MaterialRgb, Float4, Bool, Texture };
    std::string name;
    Type type = Type::Float;
    nlohmann::json value; ///< numbers or an array of them (Bool: 0 or 1); a portable texture key for Texture
    uint32_t node = 0;    ///< the declaring graph node's stable id: the parameter's identity in its material
    /// A Static Switch: the value chooses part of the graph when it is compiled, so changing it changes a renderer's
    /// program; every other parameter is a runtime value.
    bool compileTime = false;
    bool operator==(const MaterialParameter&) const = default;
};

/// What evaluating a material needs, derived when lowering (never authored).
enum class MaterialFeature : uint32_t {
    BaseColorTexture = 1u << 0,
    NormalMap = 1u << 1,
    ScalarMaps = 1u << 2,   ///< metallic, roughness or occlusion textures
    WorldAlignedUv = 1u << 3,
    Emission = 1u << 4,
    Masked = 1u << 5,
    Blended = 1u << 6,
    Additive = 1u << 7,
    MultiplyBlend = 1u << 8, ///< Multiply or Multiply2x coverage
    Lightmap = 1u << 9,
    Layers = 1u << 10,
    VertexDeform = 1u << 11,
    EmissionMap = 1u << 12,
    MaterialGraph = 1u << 16, ///< the surface comes from an authored node graph (see rendererSpecific)
};
constexpr uint32_t operator|(MaterialFeature a, MaterialFeature b) { return uint32_t(a) | uint32_t(b); }
constexpr uint32_t operator|(uint32_t a, MaterialFeature b) { return a | uint32_t(b); }

struct MaterialRequirements {
    uint32_t required = 0; ///< MaterialFeature bits without which the result changes what is visible or its colour
    uint32_t optional = 0; ///< bits a renderer may omit, reporting the degradation (shading detail only)
    /// Capabilities only particular renderers provide, as "<renderer>.<capability>" (e.g. "standard.glsl": a graph
    /// node whose body is Standard GLSL). Non-empty: the material is not portable.
    std::vector<std::string> rendererSpecific;
    /// Authored features that no renderer implements as authored, as "<area>.<what>" (e.g. "graph.Transform"): the
    /// material draws with documented legacy behaviour instead (MaterialGraphIR warnings). Non-empty: not portable.
    std::vector<std::string> unsupported;
    bool Has(MaterialFeature feature) const { return ((required | optional) & uint32_t(feature)) != 0; }
    bool operator==(const MaterialRequirements&) const = default;
};

/// What a renderer may draw instead when it cannot evaluate a material as authored (authored "compatibility":
/// {"fallback": ...}). Never applied silently: a compatibility result reports it (MaterialCompatibility.h).
enum class MaterialFallback : uint8_t {
    None,       ///< no substitute: the material is unsupported where it cannot be evaluated
    Surface,    ///< a graph material may be drawn with its surface values (the graph evaluated into flat values)
    Diagnostic, ///< draw the documented diagnostic material (DiagnosticMaterial()), visibly not the intended look
};

struct UniversalMaterial {
    uint32_t version = kUniversalMaterialVersion;
    int sourceFormatVersion = kMaterialAssetFormatVersion; ///< the .hematerial format it was lowered from
    UniversalSurface surface;
    std::vector<MaterialExtension> extensions;  ///< sorted by id
    std::vector<MaterialParameter> parameters;  ///< sorted by name
    MaterialRequirements requirements;
    MaterialFallback fallback = MaterialFallback::None;
    /// Authored data lowering does not interpret (unknown keys, malformed extensions), kept verbatim so that no
    /// consumer loses it: an object of key to value, or null when there is none (no allocation for the common case:
    /// records' own copies are lowered whenever their cache slot is rebuilt).
    nlohmann::json preserved;

    /// Every renderer that implements this version's semantics (and, for a graph, the graph operations) can draw it
    /// faithfully: no renderer-specific capability, no unsupported feature and no required extension. Portability says
    /// nothing about which renderers exist or what a device supports (MaterialCompatibility.h).
    bool Portable() const;
    const MaterialExtension* FindExtension(const std::string& id) const;
    bool operator==(const UniversalMaterial&) const = default;
};

/// Extensions lowering produces from Standard fields.
inline constexpr const char* kStandardEnvironmentReflection = "standard.environmentReflection"; ///< {"strength"}
inline constexpr const char* kStandardEmissiveLight = "standard.emissiveLight"; ///< {"strength"}
inline constexpr const char* kHephaestusRefraction = "hephaestus.refraction"; ///< {"value"}: reserved, unused
/// Renderer-specific capability: a graph node whose body is Standard GLSL (a plugin node), compiled into the material's
/// Standard program; no other renderer can evaluate it.
inline constexpr const char* kStandardGlsl = "standard.glsl";

/// The documented diagnostic material a renderer draws where an author chose MaterialFallback::Diagnostic: unlit-looking
/// magenta (emissive), opaque, no textures. Deliberately unlike any intended look.
const UniversalMaterial& DiagnosticMaterial();

/// Authored surface values to universal semantics. Diagnostics (optional) name what could not be represented as
/// is; nothing is dropped without one.
UniversalMaterial LowerMaterial(const RenderMaterial& authored, std::vector<std::string>* diagnostics = nullptr);
/// What a lowered graph adds to a material's requirements: MaterialGraph, standard.glsl for plugin (GLSL) nodes, and
/// "graph.<node type>" unsupported entries for operations no renderer implements as authored (and "graph.invalid").
/// LowerMaterialAsset applies it; an editor applies it to the graph being edited.
void ApplyMaterialGraphRequirements(const MaterialEditor::MaterialGraphIR& ir, MaterialRequirements& requirements);
/// The universal parameters a lowered graph declares (UniversalMaterial::parameters), sorted by name then node.
std::vector<MaterialParameter> GraphMaterialParameters(const MaterialEditor::MaterialGraphIR& ir);

/// The graph of a material document, as LowerMaterialAsset lowered it.
struct LoweredMaterialGraph {
    std::shared_ptr<const MaterialEditor::MaterialGraphIR> ir; ///< null: the document has no graph
    /// The graph's surface values alone would change its look (GraphNeedsCompiledShader): renderers that compile
    /// graphs need its program.
    bool needsProgram = false;
};

/// A whole material document: its values, plus its authored "extensions" and "compatibility", its graph and any keys
/// this build does not know (kept in preserved). A graph is parsed and lowered (MaterialGraphIR): its custom GLSL
/// nodes make the material renderer-specific and its unimplemented operations unsupported. graph (optional) receives
/// the lowered graph.
UniversalMaterial LowerMaterialAsset(const MaterialAssetDocument& document,
                                     std::vector<std::string>* diagnostics = nullptr,
                                     LoweredMaterialGraph* graph = nullptr);

} // namespace Hephaestus

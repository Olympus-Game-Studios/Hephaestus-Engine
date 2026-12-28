#pragma once

// Material compatibility (A4.6): whether a rendering family can evaluate a material correctly, and if not, exactly
// which property, graph node, extension or shader is responsible and what is drawn instead. Renderer-independent: a
// renderer describes what it implements (RendererProfile); the device, the mesh and the project configuration are
// described separately, because a renderer supporting a feature does not mean the device or project does.
// docs/universal-rendering/MATERIAL_COMPATIBILITY_ARCHITECTURE.md describes the contract.
//
// Evaluated when something changes (material load or reload, graph compilation, renderer, device or project
// configuration changes), never per frame: MaterialAssetLibrary keeps the result per asset version.

#include "MaterialGraphIR.h"
#include "UniversalMaterial.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Hephaestus {

/// Version of the capability contract below. Raised when a capability's meaning changes; profiles declare the
/// version they were written against, and a profile of another version is not evaluated.
inline constexpr uint32_t kRendererCapabilityContractVersion = 1;

/// What a renderer's material evaluation implements (renderer implementation capabilities).
enum class RendererCapability : uint32_t {
    SurfacePbr = 1u << 0,        ///< UniversalSurface v1: metallic-roughness GGX, specular, occlusion
    TextureSampling = 1u << 1,   ///< 2D textures with colour spaces and the material sampler
    NormalMapping = 1u << 2,     ///< tangent-space normal maps
    Emission = 1u << 3,
    AlphaMask = 1u << 4,         ///< Masked coverage (binary cutoff)
    AlphaBlend = 1u << 5,        ///< Blended coverage
    AdditiveBlend = 1u << 6,     ///< Additive coverage
    VertexColor = 1u << 7,       ///< base colour x the mesh's vertex colour
    MeshUv0 = 1u << 8,           ///< the mesh's first UV set
    WorldAlignedUv = 1u << 9,    ///< planar world-space texture projection
    TangentFrame = 1u << 10,     ///< a UV-aligned tangent frame (mesh tangents or derivatives)
    TextureFootprint = 1u << 11, ///< filtered sampling at a footprint (derivatives, ray cones or explicit level)
    Derivatives = 1u << 12,      ///< screen-space derivatives (raster)
    ScreenSpaceInputs = 1u << 13, ///< pixel coordinates
    SceneDepthColor = 1u << 14,  ///< the scene's depth or colour behind the surface
    WorldPosition = 1u << 15,
    GeometricNormal = 1u << 16,  ///< the interpolated surface normal before normal mapping
    ViewVector = 1u << 17,       ///< camera position or view direction
    Time = 1u << 18,
    ObjectPosition = 1u << 19,
    MaterialGraph = 1u << 20,    ///< evaluates MaterialGraphIR: the operations in RendererProfile::graphOps
    CustomShaderGlsl = 1u << 21, ///< Standard GLSL bodies of plugin graph nodes (renderer-specific shader extension)
    EnvironmentReflection = 1u << 22, ///< scales reflected environment light (standard.environmentReflection)
    Refraction = 1u << 23,       ///< refraction (hephaestus.refraction; reserved, no renderer implements it)
    MultiplyBlend = 1u << 24,    ///< Multiply and Multiply2x coverage
    BakedLightmap = 1u << 25,    ///< baked lighting at the mesh's second UV set
    TextureLayers = 1u << 26,    ///< UniversalSurface::layers
    VertexDeform = 1u << 27,     ///< UniversalSurface::deformWave
    EmissiveLight = 1u << 28,    ///< glowing surfaces light their surroundings (standard.emissiveLight)
};

/// Hardware and device capabilities a renderer or an extension may need.
enum class DeviceCapability : uint32_t {
    SamplerAnisotropy = 1u << 0,
    SampledImageArrayDynamicIndexing = 1u << 1,
    RayQuery = 1u << 2, ///< hardware ray queries
};

/// Mesh vertex data a material reads.
enum class MeshAttribute : uint32_t {
    Normal = 1u << 0,
    Uv0 = 1u << 1,
    Color = 1u << 2,
    Tangent = 1u << 3,
};

/// The active device's capabilities (DeviceCapability bits).
struct DeviceProfile {
    std::string name;
    uint32_t capabilities = 0;
};

/// An extension a renderer interprets, and the versions it understands.
struct RendererExtensionSupport {
    std::string id;
    uint32_t minVersion = 1;
    uint32_t maxVersion = 1;
};

/// The material shader programs a renderer draws with. Cooking ships the union of what a package's renderers use, so
/// renderers sharing a kind share its files.
enum class MaterialProgramKind : uint32_t {
    Raster = 1u << 0,    ///< the Standard surface shader
    RayTraced = 1u << 1, ///< the same with hardware ray queries (sun and probe visibility)
};

/// A versioned description of what a renderer implements. Only implemented renderers make compatibility claims; a
/// planned renderer's profile has implemented false, and results against it are Unverified.
struct RendererProfile {
    std::string id;   ///< stable, e.g. "standard.fidelity"
    std::string name; ///< for people
    uint32_t contractVersion = kRendererCapabilityContractVersion;
    bool implemented = false;
    uint32_t capabilities = 0; ///< RendererCapability bits
    uint64_t graphOps = 0;     ///< bit (1 << GraphOp) for every graph operation it evaluates
    std::vector<RendererExtensionSupport> extensions;
    uint32_t requiredDevice = 0; ///< DeviceCapability bits it cannot run without
    /// Capabilities available only on devices with a capability: (RendererCapability bits, DeviceCapability bits).
    std::vector<std::pair<uint32_t, uint32_t>> deviceDependent;
    uint32_t maxGraphTextures = 0;      ///< distinct textures one graph may sample; 0: no limit
    bool compiledGraphPrograms = false; ///< graphs draw through programs compiled when authored (.hemshader)
    std::vector<std::string> aliases;   ///< older ids that still name this renderer
    uint32_t materialPrograms = 0;      ///< MaterialProgramKind bits it draws with (its cooking target)
    bool editorFeatures = false;        ///< provides picking, gizmos, outlines and the other editor composition
    /// RendererQualitySettings it does not implement (their keys, see GraphicsSettings.h).
    std::vector<std::string> unsupportedSettings;
};

/// The project's material configuration: never changes the active renderer.
struct MaterialCompatibilityPolicy {
    /// Fallbacks and disabled optional features block packaging like unsupported features do.
    bool strict = false;
    uint32_t disabledCapabilities = 0; ///< RendererCapability bits the project's configuration turns off
};

/// When a renderer cannot honour an extension the material marked optional.
enum class ExtensionFallback : uint8_t {
    Ignore, ///< draw without it, reporting the loss
    Reject, ///< its meaning must not be dropped: unsupported even when the material marks it optional
};

/// A registered material extension: what it needs and what happens without it.
struct MaterialExtensionDescriptor {
    std::string id; ///< "<namespace>.<name>"
    uint32_t minVersion = 1;
    uint32_t maxVersion = 1; ///< the newest version this build understands
    uint32_t requiredRendererCapabilities = 0; ///< RendererCapability bits
    uint32_t requiredMaterialFeatures = 0;     ///< MaterialFeature bits without which it has no effect
    uint32_t requiredDevice = 0;               ///< DeviceCapability bits
    uint32_t optionalDevice = 0;               ///< DeviceCapability bits it degrades without
    ExtensionFallback fallback = ExtensionFallback::Ignore;
    std::string description;
};

/// Registers an extension (built-ins are registered already). False, and nothing changes, when the id is not
/// "<namespace>.<name>", already registered, or its version range is empty.
bool RegisterMaterialExtension(MaterialExtensionDescriptor descriptor);
/// Null for an id no one registered: such extensions are kept in the material and reported, never dropped.
const MaterialExtensionDescriptor* FindMaterialExtension(const std::string& id);

/// Standard Fidelity ("standard.fidelity", also "standard"): the default renderer.
const RendererProfile& StandardRendererProfile();
/// Standard Performance ("standard.performance"): the same materials, without hardware ray tracing.
const RendererProfile& StandardPerformanceRendererProfile();
/// Every renderer this build knows: the two Standard variants (implemented) and the planned families (not implemented,
/// no capabilities declared: Spectra Reference, Spectra Real-Time, Canvas).
const std::vector<RendererProfile>& KnownRendererProfiles();
/// By id or alias; null for an id nothing has.
const RendererProfile* FindRendererProfile(const std::string& id);
/// DeviceCapability bits as text, e.g. "hardware ray queries".
std::string DeviceCapabilityNames(uint32_t capabilities);

/// Ordered by severity: the overall level is the most severe issue's.
enum class CompatibilityLevel : uint8_t {
    Compatible,       ///< evaluated as authored
    RendererSpecific, ///< evaluated as authored through a capability only this renderer family provides (not portable)
    OptionalDisabled, ///< drawn without an optional feature or extension
    Fallback,         ///< drawn with a documented substitute (an approved fallback or kept legacy behaviour)
    Unsupported,      ///< a required feature cannot be evaluated and no fallback applies
    Invalid,          ///< the material itself is broken (a graph that does not lower)
    Unverified,       ///< the renderer is not implemented: nothing is proven
};

/// What an issue is about.
enum class CompatibilitySubject : uint8_t { Material, Property, GraphNode, Extension, Shader, Mesh, Device, Project };

struct CompatibilityIssue {
    CompatibilityLevel level = CompatibilityLevel::Compatible;
    CompatibilitySubject subject = CompatibilitySubject::Material;
    std::string name;     ///< property key, extension id, node type, capability or device feature
    uint32_t node = 0;    ///< graph node id for GraphNode and Shader issues
    std::string message;  ///< what the limitation is
    std::string fallback; ///< what is drawn instead; empty when nothing is substituted
    std::string suggestion; ///< what the author can change
    bool operator==(const CompatibilityIssue&) const = default;
};

struct MaterialCompatibility {
    std::string renderer;
    bool rendererImplemented = false;
    CompatibilityLevel level = CompatibilityLevel::Compatible;     ///< Unverified for a renderer not implemented
    CompatibilityLevel predicted = CompatibilityLevel::Compatible; ///< what evaluation found against the profile
    bool portable = true;        ///< UniversalMaterial::Portable: independent of any renderer's availability
    bool drawSurface = false;    ///< a graph material is drawn with its surface values
    bool drawDiagnostic = false; ///< the renderer draws DiagnosticMaterial() instead
    uint32_t meshAttributes = 0; ///< MeshAttribute bits the material reads
    std::vector<CompatibilityIssue> issues; ///< most severe first, then in evaluation order

    /// Unsupported features always block packaging, and so does an invalid graph nothing is substituted for; under a
    /// strict policy every fallback, disabled optional feature and invalid graph does. Unverified never does.
    bool Blocking(const MaterialCompatibilityPolicy& policy) const;
    bool operator==(const MaterialCompatibility&) const = default;
};

struct MaterialCompatibilityRequest {
    const UniversalMaterial* material = nullptr;            ///< required
    const MaterialEditor::MaterialGraphIR* graph = nullptr; ///< the lowered graph of a graph material
    const RendererProfile* renderer = nullptr;              ///< required
    const DeviceProfile* device = nullptr;                  ///< null: the device is not considered
    const uint32_t* meshAttributes = nullptr;               ///< MeshAttribute bits of a mesh it is drawn on; null: any
    MaterialCompatibilityPolicy policy;
    /// Renderers with compiled graph programs: the graph cannot be drawn by its surface values alone
    /// (GraphNeedsCompiledShader), and whether a compiled program for this renderer is available.
    bool graphNeedsProgram = false;
    bool programAvailable = false;
};

/// Pure and deterministic; microseconds. Never call it per frame.
MaterialCompatibility EvaluateMaterialCompatibility(const MaterialCompatibilityRequest& request);
/// A hash of everything in the request's material, graph and flags that evaluation reads: requirements, which
/// textures are present, the UV source, extensions, the fallback, the graph's operations, nodes, textures and
/// diagnostics. Plain values (colours, roughness, parameter values, texture paths, graph constants) are not part of
/// it, so a material whose key is unchanged needs no new evaluation against the same renderer, device and policy.
uint64_t CompatibilityInputKey(const MaterialCompatibilityRequest& request);

const char* CompatibilityLevelName(CompatibilityLevel level);
const char* CompatibilitySubjectName(CompatibilitySubject subject);
nlohmann::json CompatibilityToJson(const MaterialCompatibility& compatibility);
/// One line per issue, "<level> <subject> <name> [node n]: message (fallback) Suggestion": logs and tests.
std::string DescribeCompatibility(const MaterialCompatibility& compatibility);

} // namespace Hephaestus

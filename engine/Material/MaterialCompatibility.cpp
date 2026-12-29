#include "MaterialCompatibility.h"

#include <algorithm>
#include <deque>
#include <mutex>

namespace Hephaestus {
namespace {

using MaterialEditor::GraphNodeUse;
using MaterialEditor::GraphOp;
using MaterialEditor::GraphRequirement;
using MaterialEditor::NodeType;

constexpr uint32_t Bits(RendererCapability c) { return uint32_t(c); }
template <typename... Rest> constexpr uint32_t Bits(RendererCapability c, Rest... rest) { return uint32_t(c) | Bits(rest...); }

struct CapabilityName {
    RendererCapability capability;
    const char* name;
};
constexpr CapabilityName kCapabilityNames[] = {
    {RendererCapability::SurfacePbr, "physically based surface"},
    {RendererCapability::TextureSampling, "texture sampling"},
    {RendererCapability::NormalMapping, "normal mapping"},
    {RendererCapability::Emission, "emission"},
    {RendererCapability::AlphaMask, "alpha masking"},
    {RendererCapability::AlphaBlend, "alpha blending"},
    {RendererCapability::AdditiveBlend, "additive blending"},
    {RendererCapability::VertexColor, "vertex colour"},
    {RendererCapability::MeshUv0, "mesh UV0"},
    {RendererCapability::WorldAlignedUv, "world-aligned texture coordinates"},
    {RendererCapability::TangentFrame, "tangent frame"},
    {RendererCapability::TextureFootprint, "filtered texture footprint"},
    {RendererCapability::Derivatives, "screen-space derivatives"},
    {RendererCapability::ScreenSpaceInputs, "screen-space position"},
    {RendererCapability::SceneDepthColor, "scene depth and colour"},
    {RendererCapability::WorldPosition, "world position"},
    {RendererCapability::GeometricNormal, "geometric normal"},
    {RendererCapability::ViewVector, "view vector"},
    {RendererCapability::Time, "time"},
    {RendererCapability::ObjectPosition, "object position"},
    {RendererCapability::MaterialGraph, "material graphs"},
    {RendererCapability::CustomShaderGlsl, "custom GLSL"},
    {RendererCapability::EnvironmentReflection, "environment reflection"},
    {RendererCapability::EmissiveLight, "light from glowing surfaces"},
    {RendererCapability::Refraction, "refraction"},
    {RendererCapability::MultiplyBlend, "multiply blending"},
    {RendererCapability::BakedLightmap, "baked lightmaps"},
    {RendererCapability::TextureLayers, "texture layers"},
    {RendererCapability::VertexDeform, "vertex deformation"},
};

std::string NamesOf(uint32_t capabilities)
{
    std::string out;
    for (const CapabilityName& entry : kCapabilityNames) {
        if (!(capabilities & uint32_t(entry.capability))) continue;
        if (!out.empty()) out += ", ";
        out += entry.name;
    }
    return out;
}

/// Graph requirements and the renderer capability that provides each.
constexpr std::pair<GraphRequirement, RendererCapability> kGraphRequirementCapabilities[] = {
    {GraphRequirement::MeshUv0, RendererCapability::MeshUv0},
    {GraphRequirement::VertexColor, RendererCapability::VertexColor},
    {GraphRequirement::WorldPosition, RendererCapability::WorldPosition},
    {GraphRequirement::GeometricNormal, RendererCapability::GeometricNormal},
    {GraphRequirement::TextureFootprint, RendererCapability::TextureFootprint},
    {GraphRequirement::TangentFrame, RendererCapability::TangentFrame},
    {GraphRequirement::ViewVector, RendererCapability::ViewVector},
    {GraphRequirement::Time, RendererCapability::Time},
    {GraphRequirement::ObjectPosition, RendererCapability::ObjectPosition},
    {GraphRequirement::ScreenPosition, RendererCapability::ScreenSpaceInputs},
};

const char* OpName(GraphOp op)
{
    static const char* names[] = {
        "constant", "parameter", "texture", "material UV", "mesh UV0", "world-aligned UV", "convert", "swizzle",
        "sample", "add", "subtract", "multiply", "divide", "min", "max", "clamp", "saturate", "power", "abs",
        "one minus", "dot", "cross", "normalize", "length", "lerp", "append", "normal unpack", "multiply-add", "select",
        "step", "smooth step", "greater", "less", "approximately equal", "overlay", "screen", "height blend",
        "extension",
    };
    static_assert(std::size(names) == size_t(GraphOp::Extension) + 1);
    return names[size_t(op)];
}

/// A deque: registering never moves existing descriptors, so FindMaterialExtension's pointers stay valid.
std::deque<MaterialExtensionDescriptor>& ExtensionRegistry()
{
    static std::deque<MaterialExtensionDescriptor> registry = {
        {kStandardEnvironmentReflection, 1, 1, Bits(RendererCapability::EnvironmentReflection), 0, 0, 0,
         ExtensionFallback::Ignore, "Scales the environment light the surface reflects (Standard's probes and sky)."},
        {kStandardEmissiveLight, 1, 1, Bits(RendererCapability::EmissiveLight), 0, 0, 0, ExtensionFallback::Ignore,
         "Places a soft light at each mesh that glows with the material."},
        {kHephaestusRefraction, 1, 1, Bits(RendererCapability::Refraction), 0, 0, 0, ExtensionFallback::Ignore,
         "Reserved refraction amount; no renderer reads it yet."},
    };
    return registry;
}

std::mutex& ExtensionRegistryMutex()
{
    static std::mutex mutex;
    return mutex;
}

bool NamespacedId(const std::string& id)
{
    const size_t dot = id.find('.');
    return dot != std::string::npos && dot > 0 && dot + 1 < id.size();
}

RendererProfile MakeStandardProfile()
{
    RendererProfile p;
    p.id = "standard.fidelity";
    p.name = "Standard Fidelity";
    p.aliases = {"standard"}; // its id before Standard Performance existed
    p.implemented = true;
    p.capabilities = Bits(RendererCapability::SurfacePbr, RendererCapability::TextureSampling,
                          RendererCapability::NormalMapping, RendererCapability::Emission, RendererCapability::AlphaMask,
                          RendererCapability::AlphaBlend, RendererCapability::AdditiveBlend,
                          RendererCapability::VertexColor, RendererCapability::MeshUv0,
                          RendererCapability::WorldAlignedUv, RendererCapability::TangentFrame,
                          RendererCapability::TextureFootprint, RendererCapability::Derivatives,
                          RendererCapability::ScreenSpaceInputs, RendererCapability::WorldPosition,
                          RendererCapability::GeometricNormal, RendererCapability::ViewVector, RendererCapability::Time,
                          RendererCapability::ObjectPosition, RendererCapability::MaterialGraph,
                          RendererCapability::CustomShaderGlsl, RendererCapability::EnvironmentReflection,
                          RendererCapability::MultiplyBlend, RendererCapability::BakedLightmap,
                          RendererCapability::TextureLayers, RendererCapability::VertexDeform,
                          RendererCapability::EmissiveLight);
    for (size_t op = 0; op <= size_t(GraphOp::Extension); ++op) p.graphOps |= uint64_t(1) << op;
    p.extensions = {{kStandardEnvironmentReflection, 1, 1}, {kStandardEmissiveLight, 1, 1}};
    // VulkanDevice refuses to create a device without these.
    p.requiredDevice =
        uint32_t(DeviceCapability::SamplerAnisotropy) | uint32_t(DeviceCapability::SampledImageArrayDynamicIndexing);
    p.maxGraphTextures = 16; // MaterialUBO::graphTextureSlots
    p.compiledGraphPrograms = true;
    p.materialPrograms = uint32_t(MaterialProgramKind::Raster) | uint32_t(MaterialProgramKind::RayTraced);
    p.editorFeatures = true;
    return p;
}

RendererProfile MakeStandardPerformanceProfile()
{
    RendererProfile p = MakeStandardProfile(); // one surface shader: the material contract is the same
    p.id = "standard.performance";
    p.name = "Standard Performance";
    p.aliases.clear();
    p.materialPrograms = uint32_t(MaterialProgramKind::Raster);
    p.unsupportedSettings = {"rayTracing", "dynamicGi", "rayTracedReflections"};
    return p;
}

RendererProfile Planned(const char* id, const char* name)
{
    RendererProfile p;
    p.id = id;
    p.name = name;
    return p;
}

int Severity(CompatibilityLevel level) { return int(level); }

/// One evaluation: the request plus what it found.
struct Evaluation {
    const MaterialCompatibilityRequest& request;
    const RendererProfile& renderer;
    const UniversalMaterial& material;
    MaterialCompatibility result;
    uint32_t available = 0; // capabilities after project and device restrictions
    uint32_t byProject = 0; // capabilities the project turned off
    uint32_t byDevice = 0;  // capabilities the device lacks

    void issue(CompatibilityLevel level, CompatibilitySubject subject, std::string name, uint32_t node,
               std::string message, std::string fallback = {}, std::string suggestion = {})
    {
        result.issues.push_back({level, subject, std::move(name), node, std::move(message), std::move(fallback),
                                 std::move(suggestion)});
    }

    /// Who withholds a missing capability: the renderer, the project or the device.
    CompatibilitySubject withheldBy(uint32_t missing, CompatibilitySubject otherwise) const
    {
        if (missing & byProject) return CompatibilitySubject::Project;
        if (missing & byDevice) return CompatibilitySubject::Device;
        return otherwise;
    }
    std::string why(uint32_t missing) const
    {
        if (missing & byProject) return "the project's configuration turns off " + NamesOf(missing & byProject);
        if (missing & byDevice) return "this device cannot provide " + NamesOf(missing & byDevice);
        return renderer.name + " does not implement " + NamesOf(missing);
    }

    /// What a renderer that cannot evaluate part of a material draws: the author's fallback, or nothing.
    void cannotEvaluate(CompatibilitySubject subject, std::string name, uint32_t node, std::string message,
                        std::string suggestion, bool graph)
    {
        const MaterialFallback fallback = material.fallback;
        if (fallback == MaterialFallback::Diagnostic) {
            result.drawDiagnostic = true;
            issue(CompatibilityLevel::Fallback, subject, std::move(name), node, std::move(message),
                  "the diagnostic material (the author's fallback)", std::move(suggestion));
        } else if (fallback == MaterialFallback::Surface && graph) {
            result.drawSurface = true;
            issue(CompatibilityLevel::Fallback, subject, std::move(name), node, std::move(message),
                  "the material's surface values instead of its graph (the author's fallback)", std::move(suggestion));
        } else {
            issue(CompatibilityLevel::Unsupported, subject, std::move(name), node, std::move(message), {},
                  suggestion.empty() ? std::string(graph ? "Set a fallback (\"surface\" or \"diagnostic\") or remove it."
                                                         : "Set a \"diagnostic\" fallback or remove it.")
                                     : std::move(suggestion));
        }
    }

    /// Legacy substitute of renderers with compiled graph programs (Standard): a graph without a usable program is
    /// drawn with its surface values, or the diagnostic material where the author chose it.
    std::string substitute()
    {
        if (material.fallback == MaterialFallback::Diagnostic) {
            result.drawDiagnostic = true;
            return "the diagnostic material (the author's fallback)";
        }
        result.drawSurface = true;
        return "the material's surface values instead of its graph";
    }

    void device()
    {
        const DeviceProfile* device = request.device;
        if (!device) return;
        if (const uint32_t missing = renderer.requiredDevice & ~device->capabilities) {
            issue(CompatibilityLevel::Unsupported, CompatibilitySubject::Device, DeviceCapabilityNames(missing), 0,
                  renderer.name + " cannot run on " + (device->name.empty() ? "this device" : device->name) +
                      ": it lacks " + DeviceCapabilityNames(missing) + ".");
        }
    }

    void surface()
    {
        const UniversalSurface& s = material.surface;
        const MaterialRequirements& r = material.requirements;
        struct Feature {
            MaterialFeature feature;
            uint32_t capabilities;
            const char* property;
        };
        static const Feature features[] = {
            {MaterialFeature::BaseColorTexture, Bits(RendererCapability::TextureSampling), "albedoTexturePath"},
            {MaterialFeature::NormalMap, Bits(RendererCapability::TextureSampling, RendererCapability::NormalMapping),
             "normalTexturePath"},
            {MaterialFeature::ScalarMaps, Bits(RendererCapability::TextureSampling),
             "metallicTexturePath, roughnessTexturePath, aoTexturePath"},
            {MaterialFeature::WorldAlignedUv, Bits(RendererCapability::WorldAlignedUv), "useWorldAlignedTexture"},
            {MaterialFeature::Emission, Bits(RendererCapability::Emission), "emissive"},
            {MaterialFeature::EmissionMap, Bits(RendererCapability::TextureSampling), "emissiveTexturePath"},
            {MaterialFeature::Masked, Bits(RendererCapability::AlphaMask), "blendMode"},
            {MaterialFeature::Blended, Bits(RendererCapability::AlphaBlend), "blendMode"},
            {MaterialFeature::Additive, Bits(RendererCapability::AdditiveBlend), "blendMode"},
            {MaterialFeature::MultiplyBlend, Bits(RendererCapability::MultiplyBlend), "blendMode"},
            {MaterialFeature::Lightmap, Bits(RendererCapability::TextureSampling, RendererCapability::BakedLightmap),
             "lightmapTexturePath"},
            {MaterialFeature::Layers, Bits(RendererCapability::TextureSampling, RendererCapability::TextureLayers), "layers"},
            {MaterialFeature::VertexDeform, Bits(RendererCapability::VertexDeform), "deform"},
        };
        if (const uint32_t missing = Bits(RendererCapability::SurfacePbr) & ~available) {
            cannotEvaluate(withheldBy(missing, CompatibilitySubject::Material), "surface", 0,
                           "The surface cannot be evaluated: " + why(missing) + ".", {}, false);
        }
        for (const Feature& f : features) {
            const bool required = (r.required & uint32_t(f.feature)) != 0;
            const bool optional = (r.optional & uint32_t(f.feature)) != 0;
            if (!required && !optional) continue;
            const uint32_t missing = f.capabilities & ~available;
            if (!missing) continue;
            const CompatibilitySubject subject = withheldBy(missing, CompatibilitySubject::Property);
            if (required) {
                cannotEvaluate(subject, f.property, 0, std::string(f.property) + " needs " + NamesOf(missing) + ": " +
                                                           why(missing) + ".", {}, false);
            } else {
                issue(CompatibilityLevel::OptionalDisabled, subject, f.property, 0,
                      std::string(f.property) + " is drawn without: " + why(missing) + ".",
                      "the surface without " + std::string(f.property));
            }
        }
        // Base colour is multiplied by the vertex colour; a renderer without it draws the untinted colour.
        if (const uint32_t missing = Bits(RendererCapability::VertexColor) & ~available) {
            issue(CompatibilityLevel::OptionalDisabled, withheldBy(missing, CompatibilitySubject::Mesh), "vertex colour",
                  0, "Base colour is not multiplied by the mesh's vertex colour: " + why(missing) + ".",
                  "base colour without vertex colour");
        }
        result.meshAttributes |= uint32_t(MeshAttribute::Normal) | uint32_t(MeshAttribute::Color);
        const bool textured = s.baseColorTexture || s.normalTexture || s.metallicTexture || s.roughnessTexture ||
                              s.occlusionTexture || s.emissionTexture;
        if (textured && s.uv.source == MaterialUvSource::Mesh0) result.meshAttributes |= uint32_t(MeshAttribute::Uv0);
    }

    void extensions()
    {
        for (const MaterialExtension& extension : material.extensions) {
            MaterialExtensionDescriptor descriptor;
            const MaterialExtensionDescriptor* known = nullptr;
            {
                std::lock_guard lock(ExtensionRegistryMutex());
                for (const MaterialExtensionDescriptor& d : ExtensionRegistry()) {
                    if (d.id == extension.id) {
                        descriptor = d;
                        known = &descriptor;
                        break;
                    }
                }
            }
            const std::string& id = extension.id;
            const bool required = extension.required || (known && known->fallback == ExtensionFallback::Reject);
            const auto lacking = [&](CompatibilitySubject subject, const std::string& message) {
                if (required) {
                    cannotEvaluate(subject, id, 0, message, "Remove the extension or mark it optional.",
                                   material.requirements.Has(MaterialFeature::MaterialGraph));
                } else {
                    issue(CompatibilityLevel::OptionalDisabled, subject, id, 0, message,
                          "the material without " + id + " (kept in the file)");
                }
            };
            if (!known) {
                lacking(CompatibilitySubject::Extension,
                        "Extension " + id + " is not known to this build: it is kept in the file but not interpreted.");
                continue;
            }
            if (extension.version < known->minVersion || extension.version > known->maxVersion) {
                lacking(CompatibilitySubject::Extension,
                        "Extension " + id + " version " + std::to_string(extension.version) +
                            " is not understood (this build reads versions " + std::to_string(known->minVersion) +
                            "–" + std::to_string(known->maxVersion) + "); it is kept in the file.");
                continue;
            }
            const auto support = std::find_if(renderer.extensions.begin(), renderer.extensions.end(),
                                              [&](const RendererExtensionSupport& e) { return e.id == id; });
            const uint32_t missingCapabilities = known->requiredRendererCapabilities & ~available;
            if (support == renderer.extensions.end() || missingCapabilities) {
                lacking(withheldBy(missingCapabilities, CompatibilitySubject::Extension),
                        "Extension " + id + " is not interpreted: " +
                            (missingCapabilities ? why(missingCapabilities)
                                                 : renderer.name + " does not implement it") + ".");
                continue;
            }
            if (extension.version < support->minVersion || extension.version > support->maxVersion) {
                lacking(CompatibilitySubject::Extension, "Extension " + id + " version " +
                                                             std::to_string(extension.version) + " is not interpreted by " +
                                                             renderer.name + ".");
                continue;
            }
            if (request.device) {
                if (const uint32_t missing = known->requiredDevice & ~request.device->capabilities) {
                    lacking(CompatibilitySubject::Device,
                            "Extension " + id + " needs " + DeviceCapabilityNames(missing) + ", which this device lacks.");
                    continue;
                }
                if (const uint32_t missing = known->optionalDevice & ~request.device->capabilities) {
                    issue(CompatibilityLevel::OptionalDisabled, CompatibilitySubject::Device, id, 0,
                          "Extension " + id + " is reduced on this device: it lacks " + DeviceCapabilityNames(missing) + ".");
                }
            }
            const uint32_t features = material.requirements.required | material.requirements.optional;
            if (known->requiredMaterialFeatures & ~features) {
                issue(CompatibilityLevel::OptionalDisabled, CompatibilitySubject::Extension, id, 0,
                      "Extension " + id + " has no effect on this material: it lacks a feature the extension needs.");
                continue;
            }
            // "standard.fidelity" and "standard.performance" share the "standard." extensions.
            const std::string family = renderer.id.substr(0, renderer.id.find('.')) + ".";
            if (required && id.rfind(family, 0) == 0) {
                issue(CompatibilityLevel::RendererSpecific, CompatibilitySubject::Extension, id, 0,
                      "Extension " + id + " is required and only renderers like " + renderer.name + " interpret it.");
            }
        }
    }

    void graph()
    {
        if (!material.requirements.Has(MaterialFeature::MaterialGraph)) return;
        if (const uint32_t missing = Bits(RendererCapability::MaterialGraph) & ~available) {
            cannotEvaluate(withheldBy(missing, CompatibilitySubject::Material), "graph", 0,
                           "The material graph cannot be evaluated: " + why(missing) + ".", {}, true);
            return;
        }
        const MaterialEditor::MaterialGraphIR* ir = request.graph;
        if (!ir) {
            issue(CompatibilityLevel::Invalid, CompatibilitySubject::Material, "graph", 0,
                  "The material graph was not lowered, so it cannot be checked.");
            return;
        }
        const bool compiled = renderer.compiledGraphPrograms;
        const auto nodeUse = [&](uint32_t node) -> const GraphNodeUse* {
            const auto it = std::find_if(ir->nodes.begin(), ir->nodes.end(),
                                         [&](const GraphNodeUse& u) { return u.node == node; });
            return it != ir->nodes.end() ? &*it : nullptr;
        };
        const auto typeOf = [&](uint32_t node) {
            const GraphNodeUse* use = nodeUse(node);
            return use ? use->typeName : std::string("graph");
        };

        // Plugin nodes this process has no definition for, and graphs that do not lower.
        for (const GraphNodeUse& use : ir->nodes) {
            if (use.type != NodeType::Unknown) continue;
            if (compiled && request.programAvailable && (available & Bits(RendererCapability::CustomShaderGlsl))) {
                issue(CompatibilityLevel::RendererSpecific, CompatibilitySubject::Shader, use.typeName, use.node,
                      "The plugin providing " + use.typeName + " is not loaded here: the graph is drawn by its compiled " +
                          renderer.name + " program, which cannot be checked or rebuilt without the plugin.");
            } else if (compiled) {
                issue(CompatibilityLevel::Fallback, CompatibilitySubject::Shader, use.typeName, use.node,
                      "The plugin providing " + use.typeName + " is not loaded and no compiled program exists.",
                      substitute(), "Enable the plugin and save the material in the Material Editor.");
            } else {
                cannotEvaluate(CompatibilitySubject::Shader, use.typeName, use.node,
                               use.typeName + " is a plugin node whose plugin is not loaded.", {}, true);
            }
        }
        bool invalid = false;
        for (const MaterialEditor::GraphDiagnostic& error : ir->errors) {
            const GraphNodeUse* use = nodeUse(error.node);
            if (use && use->type == NodeType::Unknown) continue; // reported above
            invalid = true;
            issue(CompatibilityLevel::Invalid, error.node ? CompatibilitySubject::GraphNode : CompatibilitySubject::Material,
                  typeOf(error.node), error.node, error.message, compiled ? substitute() : std::string(),
                  "Fix the graph in the Material Editor.");
        }
        if (invalid) return; // nothing below is meaningful for a graph that does not lower

        // Operations, inputs and custom code the renderer cannot evaluate, per node.
        std::vector<uint32_t> reported;
        const auto once = [&](uint32_t node) {
            if (std::find(reported.begin(), reported.end(), node) != reported.end()) return false;
            reported.push_back(node);
            return true;
        };
        for (const MaterialEditor::GraphValue& value : ir->values) {
            if (value.op == GraphOp::Extension) continue; // custom code: below
            if (renderer.graphOps & (uint64_t(1) << size_t(value.op))) continue;
            if (!once(value.node)) continue;
            cannotEvaluate(CompatibilitySubject::GraphNode, typeOf(value.node), value.node,
                           typeOf(value.node) + " uses the " + OpName(value.op) + " operation, which " + renderer.name +
                               " does not evaluate.",
                           {}, true);
        }
        for (const GraphNodeUse& use : ir->nodes) {
            uint32_t missing = 0;
            for (const auto& [requirement, capability] : kGraphRequirementCapabilities) {
                if (use.requirements & uint32_t(requirement)) missing |= uint32_t(capability) & ~available;
            }
            if (missing && once(use.node)) {
                cannotEvaluate(withheldBy(missing, CompatibilitySubject::GraphNode), use.typeName, use.node,
                               use.typeName + " needs " + NamesOf(missing) + ": " + why(missing) + ".", {}, true);
            }
            if (use.type == NodeType::Custom) {
                if (available & Bits(RendererCapability::CustomShaderGlsl)) {
                    issue(CompatibilityLevel::RendererSpecific, CompatibilitySubject::Shader, use.typeName, use.node,
                          use.typeName + " is Standard GLSL: only the Standard renderers evaluate it, and it is never "
                                         "translated for another renderer.",
                          {}, "Build it from core nodes to make the material portable.");
                } else if (once(use.node)) {
                    cannotEvaluate(CompatibilitySubject::Shader, use.typeName, use.node,
                                   use.typeName + " is Standard GLSL, which " + renderer.name +
                                       " cannot evaluate (custom GLSL is never translated).",
                                   {}, true);
                }
            }
        }
        if (renderer.maxGraphTextures && ir->textures.size() > renderer.maxGraphTextures) {
            cannotEvaluate(CompatibilitySubject::Material, "graph", 0,
                           "The graph samples " + std::to_string(ir->textures.size()) + " textures; " + renderer.name +
                               " allows " + std::to_string(renderer.maxGraphTextures) + ".",
                           "Reuse textures or pack channels.", true);
        }
        // Authored data no compiler honours as authored: the documented legacy behaviour is kept.
        for (const MaterialEditor::GraphDiagnostic& warning : ir->warnings) {
            issue(CompatibilityLevel::Fallback, CompatibilitySubject::GraphNode, typeOf(warning.node), warning.node,
                  warning.message, "the existing behaviour, kept for compatibility", warning.suggestion);
        }
        if (compiled && request.graphNeedsProgram && !request.programAvailable) {
            issue(CompatibilityLevel::Fallback, CompatibilitySubject::Material, "graph", 0,
                  "The graph has no compiled " + renderer.name + " program.", substitute(),
                  "Open and save the material in the Material Editor to compile it.");
        }
        for (const GraphNodeUse& use : ir->nodes) {
            if (use.requirements & uint32_t(GraphRequirement::MeshUv0)) result.meshAttributes |= uint32_t(MeshAttribute::Uv0);
            if (use.requirements & uint32_t(GraphRequirement::VertexColor)) result.meshAttributes |= uint32_t(MeshAttribute::Color);
        }
    }

    void mesh()
    {
        if (!request.meshAttributes) return;
        const uint32_t has = *request.meshAttributes;
        if ((result.meshAttributes & uint32_t(MeshAttribute::Uv0)) && !(has & uint32_t(MeshAttribute::Uv0))) {
            issue(CompatibilityLevel::Fallback, CompatibilitySubject::Mesh, "uv0", 0,
                  "The mesh has no UV0 coordinates, which the material's textures read.",
                  "every texture read at coordinate (0, 0)", "Add UVs to the mesh or use world-aligned textures.");
        }
    }
};

} // namespace

bool RegisterMaterialExtension(MaterialExtensionDescriptor descriptor)
{
    if (!NamespacedId(descriptor.id) || descriptor.minVersion == 0 || descriptor.minVersion > descriptor.maxVersion) {
        return false;
    }
    std::lock_guard lock(ExtensionRegistryMutex());
    auto& registry = ExtensionRegistry();
    if (std::any_of(registry.begin(), registry.end(),
                    [&](const MaterialExtensionDescriptor& d) { return d.id == descriptor.id; })) {
        return false;
    }
    registry.push_back(std::move(descriptor));
    return true;
}

const MaterialExtensionDescriptor* FindMaterialExtension(const std::string& id)
{
    std::lock_guard lock(ExtensionRegistryMutex());
    const auto& registry = ExtensionRegistry();
    const auto it = std::find_if(registry.begin(), registry.end(),
                                 [&](const MaterialExtensionDescriptor& d) { return d.id == id; });
    return it != registry.end() ? &*it : nullptr;
}

std::string DeviceCapabilityNames(uint32_t capabilities)
{
    static const std::pair<DeviceCapability, const char*> names[] = {
        {DeviceCapability::SamplerAnisotropy, "sampler anisotropy"},
        {DeviceCapability::SampledImageArrayDynamicIndexing, "dynamic indexing of sampled image arrays"},
        {DeviceCapability::RayQuery, "hardware ray queries"},
    };
    std::string out;
    for (const auto& [capability, name] : names) {
        if (!(capabilities & uint32_t(capability))) continue;
        if (!out.empty()) out += ", ";
        out += name;
    }
    return out;
}

const RendererProfile& StandardRendererProfile()
{
    return KnownRendererProfiles().front();
}

const RendererProfile& StandardPerformanceRendererProfile()
{
    return KnownRendererProfiles()[1];
}

const std::vector<RendererProfile>& KnownRendererProfiles()
{
    static const std::vector<RendererProfile> profiles = {
        MakeStandardProfile(),
        MakeStandardPerformanceProfile(),
        Planned("spectra.reference", "Spectra Reference"),
        Planned("spectra.realtime", "Spectra Real-Time"),
        Planned("canvas", "Canvas"),
    };
    return profiles;
}

const RendererProfile* FindRendererProfile(const std::string& id)
{
    const auto& profiles = KnownRendererProfiles();
    const auto it = std::find_if(profiles.begin(), profiles.end(), [&](const RendererProfile& p) {
        return p.id == id || std::find(p.aliases.begin(), p.aliases.end(), id) != p.aliases.end();
    });
    return it != profiles.end() ? &*it : nullptr;
}

bool MaterialCompatibility::Blocking(const MaterialCompatibilityPolicy& policy) const
{
    if (level == CompatibilityLevel::Unverified) return false;
    const bool substituted = drawSurface || drawDiagnostic;
    return std::any_of(issues.begin(), issues.end(), [&](const CompatibilityIssue& issue) {
        switch (issue.level) {
        case CompatibilityLevel::Unsupported: return true;
        case CompatibilityLevel::Invalid: return policy.strict || !substituted;
        case CompatibilityLevel::OptionalDisabled:
        case CompatibilityLevel::Fallback: return policy.strict;
        default: return false;
        }
    });
}

uint64_t CompatibilityInputKey(const MaterialCompatibilityRequest& request)
{
    std::string key;
    const auto put = [&key](uint64_t value) { key.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    const auto text = [&key, &put](const std::string& value) {
        put(value.size());
        key += value;
    };
    const UniversalMaterial& m = *request.material;
    const UniversalSurface& s = m.surface;
    put(m.requirements.required);
    put(m.requirements.optional);
    for (const std::string& entry : m.requirements.rendererSpecific) text(entry);
    put(0);
    for (const std::string& entry : m.requirements.unsupported) text(entry);
    put(uint64_t(s.baseColorTexture.has_value()) | uint64_t(s.normalTexture.has_value()) << 1 |
        uint64_t(s.metallicTexture.has_value()) << 2 | uint64_t(s.roughnessTexture.has_value()) << 3 |
        uint64_t(s.occlusionTexture.has_value()) << 4 | uint64_t(s.emissionTexture.has_value()) << 5 | uint64_t(s.uv.source) << 8 | uint64_t(m.fallback) << 16 |
        uint64_t(m.Portable()) << 24 | uint64_t(request.graphNeedsProgram) << 25 |
        uint64_t(request.programAvailable) << 26 | uint64_t(request.meshAttributes != nullptr) << 27);
    if (request.meshAttributes) put(*request.meshAttributes);
    for (const MaterialExtension& extension : m.extensions) {
        text(extension.id);
        put(uint64_t(extension.version) << 1 | uint64_t(extension.required));
    }
    if (const MaterialEditor::MaterialGraphIR* ir = request.graph) {
        put(uint64_t(ir->ok) | uint64_t(ir->portability) << 8 | uint64_t(ir->requirements) << 16);
        for (const MaterialEditor::GraphValue& value : ir->values) {
            put(uint64_t(value.op) | uint64_t(value.type) << 8 | uint64_t(uint32_t(value.node)) << 32);
            for (const int32_t arg : value.args) put(uint32_t(arg));
            text(value.swizzle);
        }
        for (const int32_t output : ir->outputs) put(uint32_t(output));
        for (const MaterialEditor::GraphNodeUse& use : ir->nodes) {
            put(uint64_t(uint32_t(use.node)) | uint64_t(use.type) << 32 | uint64_t(use.portability) << 48);
            put(use.requirements);
            text(use.typeName);
        }
        put(ir->textures.size());
        for (const MaterialEditor::GraphExtension& extension : ir->extensions) {
            text(extension.definition.owner);
            text(extension.definition.typeName);
        }
        for (const auto* list : {&ir->errors, &ir->warnings}) {
            put(list->size());
            for (const MaterialEditor::GraphDiagnostic& diagnostic : *list) {
                put(uint32_t(diagnostic.node));
                text(diagnostic.message);
                text(diagnostic.suggestion);
            }
        }
    }
    uint64_t hash = 14695981039346656037ull; // FNV-1a
    for (const unsigned char byte : key) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return hash;
}

MaterialCompatibility EvaluateMaterialCompatibility(const MaterialCompatibilityRequest& request)
{
    const RendererProfile& renderer = *request.renderer;
    Evaluation e{request, renderer, *request.material, {}};
    e.result.renderer = renderer.id;
    e.result.rendererImplemented = renderer.implemented;
    e.result.portable = request.material->Portable();

    if (renderer.contractVersion != kRendererCapabilityContractVersion) {
        e.issue(CompatibilityLevel::Unverified, CompatibilitySubject::Material, renderer.id, 0,
                renderer.name + " declares capability contract version " + std::to_string(renderer.contractVersion) +
                    "; this build evaluates version " + std::to_string(kRendererCapabilityContractVersion) + ".");
        e.result.level = e.result.predicted = CompatibilityLevel::Unverified;
        return std::move(e.result);
    }
    if (!renderer.implemented && renderer.capabilities == 0) {
        e.issue(CompatibilityLevel::Unverified, CompatibilitySubject::Material, renderer.id, 0,
                renderer.name + " is not implemented: compatibility with it cannot be determined.");
        e.result.level = e.result.predicted = CompatibilityLevel::Unverified;
        return std::move(e.result);
    }

    e.byProject = renderer.capabilities & request.policy.disabledCapabilities;
    e.available = renderer.capabilities & ~request.policy.disabledCapabilities;
    if (request.device) {
        for (const auto& [capabilities, needs] : renderer.deviceDependent) {
            if ((request.device->capabilities & needs) != needs) e.byDevice |= capabilities & e.available;
        }
        e.available &= ~e.byDevice;
    }

    e.device();
    e.surface();
    e.extensions();
    e.graph();
    e.mesh();

    auto& issues = e.result.issues;
    std::stable_sort(issues.begin(), issues.end(), [](const CompatibilityIssue& a, const CompatibilityIssue& b) {
        return Severity(a.level) > Severity(b.level);
    });
    e.result.predicted = issues.empty() ? CompatibilityLevel::Compatible : issues.front().level;
    e.result.level = renderer.implemented ? e.result.predicted : CompatibilityLevel::Unverified;
    return std::move(e.result);
}

const char* CompatibilityLevelName(CompatibilityLevel level)
{
    switch (level) {
    case CompatibilityLevel::Compatible: return "compatible";
    case CompatibilityLevel::RendererSpecific: return "renderer-specific";
    case CompatibilityLevel::OptionalDisabled: return "optional feature disabled";
    case CompatibilityLevel::Fallback: return "fallback";
    case CompatibilityLevel::Unsupported: return "unsupported";
    case CompatibilityLevel::Invalid: return "invalid";
    case CompatibilityLevel::Unverified: return "unverified";
    }
    return "unknown";
}

const char* CompatibilitySubjectName(CompatibilitySubject subject)
{
    switch (subject) {
    case CompatibilitySubject::Material: return "material";
    case CompatibilitySubject::Property: return "property";
    case CompatibilitySubject::GraphNode: return "node";
    case CompatibilitySubject::Extension: return "extension";
    case CompatibilitySubject::Shader: return "shader";
    case CompatibilitySubject::Mesh: return "mesh";
    case CompatibilitySubject::Device: return "device";
    case CompatibilitySubject::Project: return "project";
    }
    return "unknown";
}

nlohmann::json CompatibilityToJson(const MaterialCompatibility& c)
{
    nlohmann::json issues = nlohmann::json::array();
    for (const CompatibilityIssue& i : c.issues) {
        nlohmann::json entry = {{"level", CompatibilityLevelName(i.level)},
                                {"subject", CompatibilitySubjectName(i.subject)},
                                {"name", i.name},
                                {"message", i.message}};
        if (i.node) entry["node"] = i.node;
        if (!i.fallback.empty()) entry["fallback"] = i.fallback;
        if (!i.suggestion.empty()) entry["suggestion"] = i.suggestion;
        issues.push_back(std::move(entry));
    }
    nlohmann::json mesh = nlohmann::json::array();
    static const std::pair<MeshAttribute, const char*> attributes[] = {
        {MeshAttribute::Normal, "normal"}, {MeshAttribute::Uv0, "uv0"}, {MeshAttribute::Color, "color"},
        {MeshAttribute::Tangent, "tangent"}};
    for (const auto& [attribute, name] : attributes) {
        if (c.meshAttributes & uint32_t(attribute)) mesh.push_back(name);
    }
    nlohmann::json out = {{"renderer", c.renderer},
                          {"rendererImplemented", c.rendererImplemented},
                          {"level", CompatibilityLevelName(c.level)},
                          {"portable", c.portable},
                          {"meshAttributes", std::move(mesh)},
                          {"issues", std::move(issues)}};
    if (c.predicted != c.level) out["predicted"] = CompatibilityLevelName(c.predicted);
    if (c.drawSurface) out["drawsSurfaceValues"] = true;
    if (c.drawDiagnostic) out["drawsDiagnosticMaterial"] = true;
    return out;
}

std::string DescribeCompatibility(const MaterialCompatibility& c)
{
    std::string out;
    for (const CompatibilityIssue& i : c.issues) {
        out += std::string(CompatibilityLevelName(i.level)) + " " + CompatibilitySubjectName(i.subject) + " " + i.name;
        if (i.node) out += " [node " + std::to_string(i.node) + "]";
        out += ": " + i.message;
        if (!i.fallback.empty()) out += " (drawn with " + i.fallback + ")";
        if (!i.suggestion.empty()) out += " " + i.suggestion;
        out += '\n';
    }
    return out;
}

} // namespace Hephaestus

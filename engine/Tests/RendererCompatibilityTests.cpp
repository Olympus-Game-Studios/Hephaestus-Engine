// Material compatibility (A4.6): the renderer capability contract, requirement evaluation against synthetic
// renderer, device, mesh and project profiles, extensions, fallbacks, graph classification and cached results.
// Synthetic profiles stand in for renderers that do not exist; nothing here claims Spectra or Canvas support.

#include "Material/MaterialAsset.h"
#include "Material/MaterialAssetLibrary.h"
#include "Material/MaterialCompatibility.h"
#include "Material/MaterialGraph.h"
#include "Material/MaterialGraphIR.h"
#include "Material/MaterialNodeDefinitions.h"
#include "Material/MaterialStore.h"
#include "Material/UniversalMaterial.h"
#include "UI/MaterialEditor/MaterialAssetSerializer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

using namespace Hephaestus;
using namespace MaterialEditor;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

constexpr uint32_t Cap(RendererCapability c) { return uint32_t(c); }

MaterialCompatibility Evaluate(const UniversalMaterial& material, const RendererProfile& renderer,
                               const MaterialGraphIR* graph = nullptr, const DeviceProfile* device = nullptr,
                               const uint32_t* mesh = nullptr, MaterialCompatibilityPolicy policy = {},
                               bool needsProgram = false, bool programAvailable = true)
{
    MaterialCompatibilityRequest request;
    request.material = &material;
    request.graph = graph;
    request.renderer = &renderer;
    request.device = device;
    request.meshAttributes = mesh;
    request.policy = policy;
    request.graphNeedsProgram = needsProgram;
    request.programAvailable = programAvailable;
    return EvaluateMaterialCompatibility(request);
}

const CompatibilityIssue* FindIssue(const MaterialCompatibility& c, const std::string& name)
{
    const auto it = std::find_if(c.issues.begin(), c.issues.end(), [&](const CompatibilityIssue& i) { return i.name == name; });
    return it != c.issues.end() ? &*it : nullptr;
}

/// A synthetic implemented renderer: Standard minus the given capabilities.
RendererProfile Without(uint32_t capabilities, const char* id = "test.renderer")
{
    RendererProfile p = StandardRendererProfile();
    p.id = id;
    p.name = "Test Renderer";
    p.capabilities &= ~capabilities;
    return p;
}

/// A graph material: the IR and the UniversalMaterial requirements it implies.
struct GraphMaterial {
    Graph graph;
    std::shared_ptr<const MaterialGraphIR> ir;
    UniversalMaterial material;
    void Lower()
    {
        ir = std::make_shared<MaterialGraphIR>(LowerMaterialGraph(graph));
        material = LowerMaterial(MaterialComponent{});
        ApplyMaterialGraphRequirements(*ir, material.requirements);
    }
};

void Link(Graph& graph, NodeID from, int output, NodeID to, int input)
{
    const Node* source = graph.FindNode(from);
    const Node* target = graph.FindNode(to);
    CHECK(source && target && graph.CreateLink(source->outputs[size_t(output)], target->inputs[size_t(input)]));
}

// ── the contract ──────────────────────────────────────────────────────────────────────────────────────────────────

void CapabilityDeclarations()
{
    const RendererProfile& standard = StandardRendererProfile();
    CHECK(standard.id == "standard.fidelity" && standard.implemented && standard.contractVersion == kRendererCapabilityContractVersion);
    // What Standard implements, and what it does not.
    for (RendererCapability c : {RendererCapability::SurfacePbr, RendererCapability::TextureSampling,
                                 RendererCapability::NormalMapping, RendererCapability::Emission,
                                 RendererCapability::AlphaMask, RendererCapability::AlphaBlend,
                                 RendererCapability::VertexColor, RendererCapability::MeshUv0,
                                 RendererCapability::TangentFrame, RendererCapability::Derivatives,
                                 RendererCapability::ScreenSpaceInputs, RendererCapability::MaterialGraph,
                                 RendererCapability::CustomShaderGlsl}) {
        CHECK(standard.capabilities & Cap(c));
    }
    CHECK(!(standard.capabilities & Cap(RendererCapability::SceneDepthColor)));
    CHECK(!(standard.capabilities & Cap(RendererCapability::Refraction)));
    CHECK(standard.compiledGraphPrograms && standard.maxGraphTextures == 16);

    // Planned renderers are listed but declare nothing, and are never reported compatible.
    CHECK(KnownRendererProfiles().size() == 5);
    for (const char* id : {"spectra.reference", "spectra.realtime", "canvas"}) {
        const RendererProfile* p = FindRendererProfile(id);
        CHECK(p && !p->implemented && p->capabilities == 0 && p->graphOps == 0);
        const MaterialCompatibility c = Evaluate(LowerMaterial(MaterialComponent{}), *p);
        CHECK(c.level == CompatibilityLevel::Unverified && c.predicted == CompatibilityLevel::Unverified && !c.Blocking({true}));
    }
    CHECK(!FindRendererProfile("nope"));

    // A profile declaring another contract version is not evaluated.
    RendererProfile future = Without(0);
    future.contractVersion = kRendererCapabilityContractVersion + 1;
    CHECK(Evaluate(LowerMaterial(MaterialComponent{}), future).level == CompatibilityLevel::Unverified);

    // A synthetic Spectra-like profile with capabilities but not implemented: its prediction is visible, its level
    // stays Unverified.
    RendererProfile planned = Without(Cap(RendererCapability::Derivatives) | Cap(RendererCapability::ScreenSpaceInputs), "test.pathtracer");
    planned.implemented = false;
    const MaterialCompatibility predicted = Evaluate(LowerMaterial(MaterialComponent{}), planned);
    CHECK(predicted.predicted == CompatibilityLevel::Compatible && predicted.level == CompatibilityLevel::Unverified);
}

// ── surface requirements ──────────────────────────────────────────────────────────────────────────────────────────

void RequirementEvaluation()
{
    UniversalMaterial flat = LowerMaterial(MaterialComponent{});
    const MaterialCompatibility plain = Evaluate(flat, StandardRendererProfile());
    CHECK(plain.level == CompatibilityLevel::Compatible && plain.issues.empty() && plain.portable);

    // Required emission on a renderer without it: unsupported, naming the property.
    UniversalMaterial glowing = flat;
    glowing.requirements.required |= uint32_t(MaterialFeature::Emission);
    const MaterialCompatibility noEmission = Evaluate(glowing, Without(Cap(RendererCapability::Emission)));
    CHECK(noEmission.level == CompatibilityLevel::Unsupported && noEmission.Blocking({}));
    const CompatibilityIssue* emissive = FindIssue(noEmission, "emissive");
    CHECK(emissive && emissive->subject == CompatibilitySubject::Property && !emissive->suggestion.empty());

    // The same feature optional: drawn without it, reported, blocking only under a strict policy.
    UniversalMaterial normalMapped = flat;
    normalMapped.requirements.optional |= uint32_t(MaterialFeature::NormalMap);
    const MaterialCompatibility noNormals = Evaluate(normalMapped, Without(Cap(RendererCapability::NormalMapping)));
    CHECK(noNormals.level == CompatibilityLevel::OptionalDisabled && !noNormals.Blocking({}) && noNormals.Blocking({true}));
    CHECK(FindIssue(noNormals, "normalTexturePath") && !FindIssue(noNormals, "normalTexturePath")->fallback.empty());

    // The author's diagnostic fallback replaces "unsupported" with a reported substitute.
    glowing.fallback = MaterialFallback::Diagnostic;
    const MaterialCompatibility diagnostic = Evaluate(glowing, Without(Cap(RendererCapability::Emission)));
    CHECK(diagnostic.level == CompatibilityLevel::Fallback && diagnostic.drawDiagnostic && !diagnostic.Blocking({}));
    CHECK(diagnostic.Blocking({true}));

    // Project configuration withholds a capability the renderer has: the project is named as the cause.
    MaterialCompatibilityPolicy noBlend;
    noBlend.disabledCapabilities = Cap(RendererCapability::AlphaBlend);
    UniversalMaterial blended = flat;
    blended.requirements.required |= uint32_t(MaterialFeature::Blended);
    const MaterialCompatibility project = Evaluate(blended, StandardRendererProfile(), nullptr, nullptr, nullptr, noBlend);
    CHECK(project.level == CompatibilityLevel::Unsupported && FindIssue(project, "blendMode") &&
          FindIssue(project, "blendMode")->subject == CompatibilitySubject::Project);

    // Vertex colour is optional for flat materials.
    const MaterialCompatibility noVertexColor = Evaluate(flat, Without(Cap(RendererCapability::VertexColor)));
    CHECK(noVertexColor.level == CompatibilityLevel::OptionalDisabled && FindIssue(noVertexColor, "vertex colour"));

    // The diagnostic material itself is a plain, portable, Standard-compatible material.
    CHECK(Evaluate(DiagnosticMaterial(), StandardRendererProfile()).level == CompatibilityLevel::Compatible);
    CHECK(DiagnosticMaterial().Portable());
}

void HardwareRestrictions()
{
    // Standard needs anisotropy and dynamic indexing: a device without them cannot run it.
    DeviceProfile weak{"Weak GPU", uint32_t(DeviceCapability::SampledImageArrayDynamicIndexing)};
    const MaterialCompatibility c = Evaluate(LowerMaterial(MaterialComponent{}), StandardRendererProfile(), nullptr, &weak);
    CHECK(c.level == CompatibilityLevel::Unsupported && c.issues.front().subject == CompatibilitySubject::Device);

    // A capability the renderer has only on capable devices is withheld by the device and attributed to it.
    RendererProfile deviceBound = Without(0);
    deviceBound.requiredDevice = 0;
    deviceBound.deviceDependent = {{Cap(RendererCapability::Emission), uint32_t(DeviceCapability::RayQuery)}};
    UniversalMaterial glowing = LowerMaterial(MaterialComponent{});
    glowing.requirements.required |= uint32_t(MaterialFeature::Emission);
    DeviceProfile noRt{"No RT", 0};
    DeviceProfile rt{"RT", uint32_t(DeviceCapability::RayQuery)};
    const MaterialCompatibility without = Evaluate(glowing, deviceBound, nullptr, &noRt);
    CHECK(without.level == CompatibilityLevel::Unsupported && FindIssue(without, "emissive")->subject == CompatibilitySubject::Device);
    CHECK(Evaluate(glowing, deviceBound, nullptr, &rt).level == CompatibilityLevel::Compatible);
    CHECK(Evaluate(glowing, deviceBound).level == CompatibilityLevel::Compatible); // device not considered
}

void MeshInputs()
{
    UniversalMaterial textured = LowerMaterial(MaterialComponent{});
    textured.surface.baseColorTexture = MaterialTexture{"textures/a.png"};
    textured.requirements.required |= uint32_t(MaterialFeature::BaseColorTexture);
    const MaterialCompatibility any = Evaluate(textured, StandardRendererProfile());
    CHECK(any.level == CompatibilityLevel::Compatible && (any.meshAttributes & uint32_t(MeshAttribute::Uv0)));
    const uint32_t noUv = uint32_t(MeshAttribute::Normal);
    const MaterialCompatibility bare = Evaluate(textured, StandardRendererProfile(), nullptr, nullptr, &noUv);
    CHECK(bare.level == CompatibilityLevel::Fallback && FindIssue(bare, "uv0") &&
          FindIssue(bare, "uv0")->subject == CompatibilitySubject::Mesh);
    // World-aligned UVs read no mesh UVs.
    textured.surface.uv.source = MaterialUvSource::WorldAligned;
    CHECK(Evaluate(textured, StandardRendererProfile(), nullptr, nullptr, &noUv).level == CompatibilityLevel::Compatible);
}

// ── extensions ────────────────────────────────────────────────────────────────────────────────────────────────────

void Extensions()
{
    UniversalMaterial m = LowerMaterial(MaterialComponent{});
    CHECK(FindMaterialExtension(kStandardEnvironmentReflection) && FindMaterialExtension("hephaestus.refraction"));
    CHECK(!RegisterMaterialExtension({"nonamespace"}));                  // ids are namespaced
    CHECK(!RegisterMaterialExtension({kStandardEnvironmentReflection})); // and unique
    MaterialExtensionDescriptor bad{"fake.bad"};
    bad.minVersion = 3;
    bad.maxVersion = 2;
    CHECK(!RegisterMaterialExtension(bad));

    MaterialExtensionDescriptor sheen{"fake.sheen"};
    sheen.minVersion = 1;
    sheen.maxVersion = 2;
    sheen.requiredRendererCapabilities = Cap(RendererCapability::SurfacePbr);
    sheen.optionalDevice = uint32_t(DeviceCapability::RayQuery);
    CHECK(RegisterMaterialExtension(sheen));
    MaterialExtensionDescriptor strict{"fake.strict"};
    strict.fallback = ExtensionFallback::Reject;
    CHECK(RegisterMaterialExtension(strict));
    MaterialExtensionDescriptor needsRt{"fake.rt"};
    needsRt.requiredDevice = uint32_t(DeviceCapability::RayQuery);
    CHECK(RegisterMaterialExtension(needsRt));

    RendererProfile r = Without(0);
    r.extensions.push_back({"fake.sheen", 1, 1});
    r.extensions.push_back({"fake.strict", 1, 1});
    r.extensions.push_back({"fake.rt", 1, 1});

    const auto with = [&](MaterialExtension e) {
        UniversalMaterial copy = m;
        copy.extensions = {std::move(e)};
        return copy;
    };
    // Unknown: optional is reported and drawn without it; required is unsupported.
    CHECK(Evaluate(with({"vendor.unknown"}), r).level == CompatibilityLevel::OptionalDisabled);
    const MaterialCompatibility unknownRequired = Evaluate(with({"vendor.unknown", 1, true}), r);
    CHECK(unknownRequired.level == CompatibilityLevel::Unsupported && unknownRequired.issues.front().name == "vendor.unknown" &&
          unknownRequired.issues.front().subject == CompatibilitySubject::Extension);
    // Versions: newer than this build reads, and newer than the renderer interprets.
    CHECK(Evaluate(with({"fake.sheen", 3, true}), r).level == CompatibilityLevel::Unsupported);
    CHECK(Evaluate(with({"fake.sheen", 2, true}), r).level == CompatibilityLevel::Unsupported);
    CHECK(Evaluate(with({"fake.sheen", 2, false}), r).level == CompatibilityLevel::OptionalDisabled);
    CHECK(Evaluate(with({"fake.sheen", 1, true}), r).level == CompatibilityLevel::Compatible);
    // Not implemented by the renderer.
    CHECK(Evaluate(with({"fake.sheen", 1, true}), Without(0)).level == CompatibilityLevel::Unsupported);
    // Reject fallback: unsupported where not implemented even when marked optional.
    CHECK(Evaluate(with({"fake.strict", 1, false}), Without(0)).level == CompatibilityLevel::Unsupported);
    // Hardware: optional device features reduce, required ones withhold.
    DeviceProfile noRt{"No RT", StandardRendererProfile().requiredDevice};
    const MaterialCompatibility reduced = Evaluate(with({"fake.sheen", 1, true}), r, nullptr, &noRt);
    CHECK(reduced.level == CompatibilityLevel::OptionalDisabled && FindIssue(reduced, "fake.sheen")->subject == CompatibilitySubject::Device);
    CHECK(Evaluate(with({"fake.rt", 1, true}), r, nullptr, &noRt).level == CompatibilityLevel::Unsupported);
    CHECK(Evaluate(with({"fake.rt", 1, false}), r, nullptr, &noRt).level == CompatibilityLevel::OptionalDisabled);
    // Standard's own extension, required: interpreted, but only by Standard.
    const MaterialCompatibility reflection = Evaluate(with({kStandardEnvironmentReflection, 1, true}), StandardRendererProfile());
    CHECK(reflection.level == CompatibilityLevel::RendererSpecific && !reflection.Blocking({true}));
    CHECK(Evaluate(with({kStandardEnvironmentReflection, 1, true}), StandardPerformanceRendererProfile()).level ==
          CompatibilityLevel::RendererSpecific);
    // Refraction is reserved: no renderer implements it.
    CHECK(Evaluate(with({"hephaestus.refraction", 1, true}), StandardRendererProfile()).level == CompatibilityLevel::Unsupported);
}

/// Unknown extensions and keys survive load, edit and save in the Material Editor's serializer.
void UnknownExtensionPreservation(const fs::path& root)
{
    const fs::path file = root / "assets" / "Preserve.hematerial";
    {
        std::ofstream out(file);
        out << R"({"name":"Preserve","roughness":0.5,
                   "extensions":{"vendor.sparkle":{"version":7,"required":true,"values":{"x":[1,2]}}},
                   "compatibility":{"fallback":"diagnostic"},
                   "studio.notes":"kept"})";
    }
    MaterialComponent material;
    std::string name;
    Graph graph;
    std::string error;
    CHECK(LoadMaterialAssetCompat(file, material, name, graph, error));
    material.roughness = 0.25f;
    CHECK(SaveMaterialAssetCompat(file, material, name, graph, nullptr, error));
    const json saved = json::parse(std::ifstream(file));
    CHECK(saved["extensions"]["vendor.sparkle"]["version"] == 7 && saved["extensions"]["vendor.sparkle"]["values"]["x"][1] == 2);
    CHECK(saved["studio.notes"] == "kept" && saved["compatibility"]["fallback"] == "diagnostic");
    CHECK(std::abs(saved["roughness"].get<float>() - 0.25f) < 1e-5f);

    MaterialAssetDocument document;
    CHECK(ReadMaterialAsset(file, document, error));
    const UniversalMaterial u = LowerMaterialAsset(document);
    CHECK(u.fallback == MaterialFallback::Diagnostic && u.FindExtension("vendor.sparkle") && !u.Portable());
    const MaterialCompatibility c = Evaluate(u, StandardRendererProfile());
    CHECK(c.level == CompatibilityLevel::Fallback && c.drawDiagnostic && FindIssue(c, "vendor.sparkle"));
}

// ── graphs ────────────────────────────────────────────────────────────────────────────────────────────────────────

void GraphCompatibility()
{
    // Core nodes only: portable and compatible.
    {
        GraphMaterial g;
        const NodeID out = g.graph.CreateNode(NodeType::MaterialOutput).id;
        const NodeID color = g.graph.CreateNode(NodeType::ConstantVec3).id;
        Link(g.graph, color, 0, out, 0);
        g.Lower();
        CHECK(g.material.Portable() && g.material.requirements.Has(MaterialFeature::MaterialGraph));
        const MaterialCompatibility c = Evaluate(g.material, StandardRendererProfile(), g.ir.get());
        CHECK(c.level == CompatibilityLevel::Compatible && c.portable);
        // A renderer without graphs cannot draw it; the author's surface fallback makes that a reported substitute.
        const RendererProfile noGraphs = Without(Cap(RendererCapability::MaterialGraph));
        CHECK(Evaluate(g.material, noGraphs, g.ir.get()).level == CompatibilityLevel::Unsupported);
        g.material.fallback = MaterialFallback::Surface;
        const MaterialCompatibility surface = Evaluate(g.material, noGraphs, g.ir.get());
        CHECK(surface.level == CompatibilityLevel::Fallback && surface.drawSurface);
        // A graph op the renderer does not evaluate is named with its node.
        RendererProfile noConstants = Without(0);
        noConstants.graphOps &= ~(uint64_t(1) << size_t(GraphOp::Constant));
        g.material.fallback = MaterialFallback::None;
        const MaterialCompatibility op = Evaluate(g.material, noConstants, g.ir.get());
        CHECK(op.level == CompatibilityLevel::Unsupported && op.issues.front().node == color &&
              op.issues.front().subject == CompatibilitySubject::GraphNode);
    }
    // Transform: legacy pass-through, explicitly classified and attributed to the node.
    {
        GraphMaterial g;
        const NodeID out = g.graph.CreateNode(NodeType::MaterialOutput).id;
        const NodeID color = g.graph.CreateNode(NodeType::ConstantVec3).id;
        const NodeID transform = g.graph.CreateNode(NodeType::Transform).id;
        Link(g.graph, color, 0, transform, 0);
        Link(g.graph, transform, 0, out, 0);
        g.Lower();
        CHECK(!g.material.Portable() && g.material.requirements.unsupported == std::vector<std::string>{"graph.Transform"});
        const MaterialCompatibility c = Evaluate(g.material, StandardRendererProfile(), g.ir.get());
        CHECK(c.level == CompatibilityLevel::Fallback && !c.Blocking({}) && c.Blocking({true}));
        const CompatibilityIssue* issue = FindIssue(c, "Transform");
        CHECK(issue && issue->node == transform && issue->message.find("not implemented") != std::string::npos &&
              !issue->suggestion.empty() && !issue->fallback.empty());
    }
    // Refraction on the output: ignored, reported on the output node.
    {
        GraphMaterial g;
        const NodeID out = g.graph.CreateNode(NodeType::MaterialOutput).id;
        const NodeID value = g.graph.CreateNode(NodeType::ConstantFloat).id;
        Link(g.graph, value, 0, out, 10);
        g.Lower();
        const MaterialCompatibility c = Evaluate(g.material, StandardRendererProfile(), g.ir.get());
        CHECK(c.level == CompatibilityLevel::Fallback && FindIssue(c, "MaterialOutput") &&
              FindIssue(c, "MaterialOutput")->node == out);
    }
    // A graph that does not lower: invalid, drawn with its surface values on Standard (the kept legacy behaviour).
    {
        GraphMaterial g;
        g.graph.CreateNode(NodeType::Abs);
        g.Lower();
        const MaterialCompatibility c = Evaluate(g.material, StandardRendererProfile(), g.ir.get());
        CHECK(c.level == CompatibilityLevel::Invalid && c.drawSurface && !c.Blocking({}) && c.Blocking({true}));
        CHECK(Evaluate(g.material, StandardRendererProfile(), nullptr).level == CompatibilityLevel::Invalid);
    }
    // A graph whose program is missing: reported substitute.
    {
        GraphMaterial g;
        const NodeID out = g.graph.CreateNode(NodeType::MaterialOutput).id;
        const NodeID color = g.graph.CreateNode(NodeType::ConstantVec3).id;
        Link(g.graph, color, 0, out, 0);
        g.Lower();
        const MaterialCompatibility c =
            Evaluate(g.material, StandardRendererProfile(), g.ir.get(), nullptr, nullptr, {}, true, false);
        CHECK(c.level == CompatibilityLevel::Fallback && c.drawSurface && FindIssue(c, "graph"));
        g.material.fallback = MaterialFallback::Diagnostic;
        CHECK(Evaluate(g.material, StandardRendererProfile(), g.ir.get(), nullptr, nullptr, {}, true, false).drawDiagnostic);
    }
    // Mesh inputs a graph reads: a requirement the renderer lacks names the node that needs it.
    {
        GraphMaterial g;
        const NodeID out = g.graph.CreateNode(NodeType::MaterialOutput).id;
        const NodeID uv = g.graph.CreateNode(NodeType::TexCoord).id;
        Link(g.graph, uv, 0, out, 1); // UV.x drives metallic
        g.Lower();
        const auto use = std::find_if(g.ir->nodes.begin(), g.ir->nodes.end(), [](const GraphNodeUse& u) {
            return u.requirements & uint32_t(GraphRequirement::MeshUv0);
        });
        CHECK(use != g.ir->nodes.end());
        const MaterialCompatibility c = Evaluate(g.material, Without(Cap(RendererCapability::MeshUv0)), g.ir.get());
        CHECK(c.level == CompatibilityLevel::Unsupported && use != g.ir->nodes.end() && c.issues.front().node == use->node);
        CHECK(Evaluate(g.material, StandardRendererProfile(), g.ir.get()).meshAttributes & uint32_t(MeshAttribute::Uv0));
    }
}

void CustomGlsl()
{
    CustomNodeDefinition definition;
    definition.owner = "RendererCompatibilityTests";
    definition.typeName = "TestGlow";
    definition.displayName = "Test Glow";
    definition.outputs = {{"Result", ValueType::Float3, "vec3(1.0)"}};
    std::string error;
    CHECK(RegisterCustomNode(definition, error));

    GraphMaterial g;
    const NodeID out = g.graph.CreateNode(NodeType::MaterialOutput).id;
    Node* glow = g.graph.CreateNodeOfType("TestGlow");
    CHECK(glow);
    const NodeID glowId = glow ? glow->id : 0;
    if (glow) Link(g.graph, glowId, 0, out, 0);
    g.Lower();
    // Custom GLSL is supported by Standard and never claimed portable.
    CHECK(!g.material.Portable() && g.material.requirements.rendererSpecific == std::vector<std::string>{kStandardGlsl});
    const MaterialCompatibility standard = Evaluate(g.material, StandardRendererProfile(), g.ir.get());
    CHECK(standard.level == CompatibilityLevel::RendererSpecific && !standard.portable && !standard.Blocking({true}));
    CHECK(FindIssue(standard, "TestGlow") && FindIssue(standard, "TestGlow")->node == glowId &&
          FindIssue(standard, "TestGlow")->subject == CompatibilitySubject::Shader);
    // A renderer without Standard GLSL cannot evaluate it.
    CHECK(Evaluate(g.material, Without(Cap(RendererCapability::CustomShaderGlsl)), g.ir.get()).level ==
          CompatibilityLevel::Unsupported);
    UnregisterCustomNodes("RendererCompatibilityTests");

    // Without the plugin, the node is unknown: the compiled program still draws it (renderer-specific), and without
    // a program the surface substitute is reported.
    Graph reloaded = g.graph;
    if (Node* node = reloaded.FindNode(glowId)) node->type = NodeType::Unknown; // as loading without the plugin
    const MaterialGraphIR unknownIr = LowerMaterialGraph(reloaded);
    UniversalMaterial unknown = LowerMaterial(MaterialComponent{});
    ApplyMaterialGraphRequirements(unknownIr, unknown.requirements);
    CHECK(unknown.requirements.rendererSpecific == std::vector<std::string>{kStandardGlsl});
    CHECK(Evaluate(unknown, StandardRendererProfile(), &unknownIr, nullptr, nullptr, {}, true, true).level ==
          CompatibilityLevel::RendererSpecific);
    const MaterialCompatibility missing = Evaluate(unknown, StandardRendererProfile(), &unknownIr, nullptr, nullptr, {}, true, false);
    CHECK(missing.level == CompatibilityLevel::Fallback && missing.drawSurface);
}

// ── caching and reporting ─────────────────────────────────────────────────────────────────────────────────────────

void CachedResults(const fs::path& root)
{
    const fs::path file = root / "assets" / "Cached.hematerial";
    const auto write = [&](const char* text) {
        std::ofstream(file) << text;
    };
    write(R"({"name":"Cached","emissive":[1,0,0],"emissiveStrength":2})");
    MaterialAssetLibrary library(std::make_shared<MaterialStore>());
    library.SetProjectRoot(root.string());
    const MaterialAssetLibrary::Asset* asset = library.Load("assets/Cached.hematerial");
    CHECK(asset && asset->compatibility.level == CompatibilityLevel::Compatible && !asset->graph.ir);

    // A target change re-evaluates loaded assets (a synthetic renderer passed as a temporary).
    library.SetCompatibilityTarget(Without(Cap(RendererCapability::Emission)), std::nullopt, {});
    CHECK(asset->compatibility.level == CompatibilityLevel::Unsupported && asset->compatibility.renderer == "test.renderer");
    library.SetCompatibilityTarget(StandardRendererProfile(), std::nullopt, {});
    CHECK(asset->compatibility.level == CompatibilityLevel::Compatible);

    // An unchanged file is not evaluated again; a changed one is.
    MaterialAssetLibrary::LoadResult result{};
    library.Load("assets/Cached.hematerial", &result);
    CHECK(result == MaterialAssetLibrary::LoadResult::Unchanged);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    write(R"({"name":"Cached","extensions":{"vendor.x":{"required":true}}})");
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(2));
    asset = library.Load("assets/Cached.hematerial", &result);
    CHECK(result == MaterialAssetLibrary::LoadResult::Reloaded && asset->compatibility.level == CompatibilityLevel::Unsupported);

    // A4.7: a value-only edit (same requirements, extensions and graph structure) keeps the result without evaluating.
    const MaterialAssetLibrary::EvaluationStats before = library.GetEvaluationStats();
    write(R"({"name":"Cached","albedo":[0.2,0.4,0.6],"roughness":0.9,"extensions":{"vendor.x":{"required":true}}})");
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(4));
    asset = library.Load("assets/Cached.hematerial", &result);
    const MaterialAssetLibrary::EvaluationStats after = library.GetEvaluationStats();
    CHECK(result == MaterialAssetLibrary::LoadResult::Reloaded && asset->compatibility.level == CompatibilityLevel::Unsupported);
    CHECK(after.evaluated == before.evaluated && after.kept == before.kept + 1);
}

/// CompatibilityInputKey changes with what evaluation reads (requirements, extensions, graph structure, mesh) and not
/// with values.
void InputKey()
{
    const auto key = [](const UniversalMaterial& m, const MaterialGraphIR* graph = nullptr, const uint32_t* mesh = nullptr) {
        MaterialCompatibilityRequest request;
        request.material = &m;
        request.graph = graph;
        request.meshAttributes = mesh;
        return CompatibilityInputKey(request);
    };
    UniversalMaterial m = LowerMaterial(MaterialComponent{});
    const uint64_t base = key(m);
    UniversalMaterial valueEdit = m;
    valueEdit.surface.baseColor = {0.1f, 0.2f, 0.3f};
    valueEdit.surface.roughness = 0.9f;
    CHECK(key(valueEdit) == base);
    UniversalMaterial extended = m;
    extended.extensions = {{"vendor.x", 1, true}};
    CHECK(key(extended) != base);
    UniversalMaterial required = m;
    required.requirements.required |= uint32_t(MaterialFeature::Emission);
    CHECK(key(required) != base);
    const uint32_t mesh = 0;
    CHECK(key(m, nullptr, &mesh) != base);

    GraphMaterial g;
    Node& output = g.graph.CreateNode(NodeType::MaterialOutput);
    const NodeID outputId = output.id;
    Node& parameter = g.graph.CreateNode(NodeType::FloatParameter);
    const NodeID parameterId = parameter.id;
    parameter.scalar = 0.25f;
    Link(g.graph, parameterId, 0, outputId, 2);
    g.Lower();
    const uint64_t graphKey = key(g.material, g.ir.get());
    g.graph.FindNode(parameterId)->scalar = 0.75f;
    g.Lower();
    CHECK(key(g.material, g.ir.get()) == graphKey); // a runtime parameter value
    Node& constant = g.graph.CreateNode(NodeType::ConstantFloat);
    const NodeID constantId = constant.id;
    Link(g.graph, constantId, 0, outputId, 1);
    g.Lower();
    CHECK(key(g.material, g.ir.get()) != graphKey); // structure
}

void Reporting()
{
    UniversalMaterial m = LowerMaterial(MaterialComponent{});
    m.extensions = {{"vendor.unknown", 1, true}};
    const MaterialCompatibility c = Evaluate(m, StandardRendererProfile());
    const json j = CompatibilityToJson(c);
    CHECK(j["level"] == "unsupported" && j["renderer"] == "standard.fidelity" && j["issues"].size() == 1 &&
          j["issues"][0]["name"] == "vendor.unknown" && j["issues"][0]["subject"] == "extension");
    const std::string text = DescribeCompatibility(c);
    CHECK(text.find("vendor.unknown") != std::string::npos);
    // Evaluation is deterministic: the same input gives the same result.
    CHECK(Evaluate(m, StandardRendererProfile()) == c);
}

/// Evaluation runs on events, not per frame; this bounds its cost so a regression is visible.
void EvaluationCost()
{
    UniversalMaterial m = LowerMaterial(MaterialComponent{});
    m.requirements.required |= MaterialFeature::BaseColorTexture | MaterialFeature::Emission;
    m.extensions = {{kStandardEnvironmentReflection, 1, false}};
    constexpr int kRuns = 20000;
    const auto start = std::chrono::steady_clock::now();
    size_t issues = 0;
    for (int i = 0; i < kRuns; ++i) issues += Evaluate(m, StandardRendererProfile()).issues.size();
    const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / kRuns;
    std::cout << "flat material evaluation: " << us << " us (" << issues << " issues)\n";
    CHECK(us < 200.0);
}

/// RendererCompatibilityTests <project>: what A4.6 adds to loading every material of a project (graph parsing,
/// lowering and compatibility evaluation, once per file version) and what the cached results hold.
int ProjectCost(const fs::path& project)
{
    std::vector<MaterialAssetDocument> documents;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(project / "assets", ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (it->path().extension() != ".hematerial") continue;
        MaterialAssetDocument document;
        std::string error;
        if (ReadMaterialAsset(it->path(), document, error)) documents.push_back(std::move(document));
    }
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point a) { return std::chrono::duration<double, std::milli>(Clock::now() - a).count(); };
    constexpr int kRuns = 20;
    size_t sink = 0;
    auto start = Clock::now();
    for (int r = 0; r < kRuns; ++r) {
        for (const MaterialAssetDocument& d : documents) sink += LowerMaterial(d.material).extensions.size();
    }
    const double values = ms(start) / kRuns;
    size_t graphs = 0, bytes = 0;
    start = Clock::now();
    for (int r = 0; r < kRuns; ++r) {
        for (const MaterialAssetDocument& d : documents) {
            LoweredMaterialGraph graph;
            const UniversalMaterial u = LowerMaterialAsset(d, nullptr, &graph);
            const MaterialCompatibility c = Evaluate(u, StandardRendererProfile(), graph.ir.get(), nullptr, nullptr, {},
                                                     graph.needsProgram, true);
            sink += c.issues.size();
            if (r == 0) {
                bytes += sizeof(MaterialCompatibility) + sizeof(LoweredMaterialGraph);
                for (const CompatibilityIssue& i : c.issues) {
                    bytes += sizeof(i) + i.name.capacity() + i.message.capacity() + i.fallback.capacity() + i.suggestion.capacity();
                }
                if (graph.ir) {
                    ++graphs;
                    const MaterialGraphIR& ir = *graph.ir;
                    bytes += sizeof(ir) + ir.values.capacity() * sizeof(GraphValue) +
                             ir.parameters.capacity() * sizeof(GraphParameter) + ir.textures.capacity() * sizeof(GraphTextureRef) +
                             ir.extensions.capacity() * sizeof(GraphExtension) + ir.nodes.capacity() * sizeof(GraphNodeUse) +
                             (ir.errors.capacity() + ir.warnings.capacity()) * sizeof(GraphDiagnostic);
                }
            }
        }
    }
    const double full = ms(start) / kRuns;
    std::cout << documents.size() << " materials (" << graphs << " graphs): values-only lowering " << values
              << " ms, lowering + graph IR + Standard evaluation " << full << " ms, added " << (full - values) * 1000.0 / documents.size()
              << " us per material; cached IR + results ~" << bytes / 1024 << " KiB (" << sink << ")\n";
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc > 1) return ProjectCost(argv[1]);
    const fs::path root = fs::temp_directory_path() / "heph_renderer_compatibility_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "assets");

    CapabilityDeclarations();
    RequirementEvaluation();
    HardwareRestrictions();
    MeshInputs();
    Extensions();
    UnknownExtensionPreservation(root);
    GraphCompatibility();
    CustomGlsl();
    CachedResults(root);
    InputKey();
    Reporting();
    EvaluationCost();

    fs::remove_all(root, ec);
    if (g_failures) {
        std::cerr << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "[PASS] RendererCompatibilityTests\n";
    return 0;
}

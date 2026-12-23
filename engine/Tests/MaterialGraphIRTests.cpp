// Material graph IR (A4.5): validation, determinism, classification, parameters, requirements, and the IR-based
// Standard compiler checked against the generator it replaced (MaterialShaderGeneratorLegacy.cpp).

#include "../UI/MaterialEditor/MaterialAssetSerializer.h"
#include "../UI/MaterialEditor/MaterialGraphEvaluator.h"
#include "../UI/MaterialEditor/MaterialGraphIR.h"
#include "../UI/MaterialEditor/MaterialNodeDefinitions.h"
#include "../UI/MaterialEditor/MaterialShaderCompiler.h"
#include "../UI/MaterialEditor/MaterialShaderGenerator.h"
#include "Assets/CompiledMaterialShader.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <string>

namespace MaterialEditor {
MaterialShaderGenerationResult GenerateMaterialShaderLegacy(const Graph& graph);
}

using namespace MaterialEditor;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;

bool Check(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        ++g_failures;
    }
    return condition;
}

bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// ---------------------------------------------------------------------------------------------------------------
// Comparing generated GLSL by meaning: every temporary is substituted into the surface statements that read it, and
// texture slots become the texture they hold, so the order temporaries were emitted in and their numbering do not
// matter (the legacy generator's order depended on the C++ compiler's argument evaluation order).

struct Canonical {
    bool ok = false;
    std::vector<std::string> statements;
    std::multiset<std::string> declarations;
    std::set<std::string> samplers;
    bool tooLarge = false;
};

Canonical Canonicalize(const MaterialShaderGenerationResult& generated)
{
    Canonical out;
    out.ok = generated.ok;
    std::map<std::string, std::string> temps;
    std::vector<std::string> statements;
    std::string line;
    std::istringstream body(generated.body);
    static const std::regex temp(R"(^\s*\w+ (matNode_\d+) = (.*);$)");
    while (std::getline(body, line)) {
        std::smatch match;
        if (std::regex_match(line, match, temp)) {
            temps[match[1]] = match[2];
        } else {
            statements.push_back(line.substr(line.find_first_not_of(' ')));
        }
    }
    std::map<std::string, std::string> expanded;
    static const std::regex reference(R"(matNode_\d+)");
    std::function<std::string(const std::string&)> expand = [&](const std::string& text) -> std::string {
        std::string result;
        auto begin = std::sregex_iterator(text.begin(), text.end(), reference);
        size_t last = 0;
        for (auto it = begin; it != std::sregex_iterator(); ++it) {
            result.append(text, last, size_t(it->position()) - last);
            const std::string name = it->str();
            auto known = expanded.find(name);
            if (known == expanded.end()) {
                known = expanded.emplace(name, expand(temps[name])).first;
            }
            result += known->second;
            last = size_t(it->position() + it->length());
            if (result.size() > (1u << 22)) {
                out.tooLarge = true;
                return result;
            }
        }
        result.append(text, last, std::string::npos);
        return result;
    };
    static const std::regex slot(R"(material\.graphTextureSlots\[(\d+)\]\[(\d+)\])");
    for (const std::string& statement : statements) {
        std::string text = expand(statement);
        std::string resolved;
        size_t last = 0;
        for (auto it = std::sregex_iterator(text.begin(), text.end(), slot); it != std::sregex_iterator(); ++it) {
            resolved.append(text, last, size_t(it->position()) - last);
            const size_t index = std::stoul((*it)[1]) * 4 + std::stoul((*it)[2]);
            const GeneratedSamplerBinding& binding = generated.samplers.at(index);
            resolved += "T{" + binding.resourcePath + (binding.linear ? "|linear}" : "}");
            last = size_t(it->position() + it->length());
        }
        resolved.append(text, last, std::string::npos);
        out.statements.push_back(std::move(resolved));
    }
    std::istringstream declarations(generated.declarations);
    while (std::getline(declarations, line)) out.declarations.insert(line);
    for (const GeneratedSamplerBinding& binding : generated.samplers) {
        out.samplers.insert(binding.resourcePath + (binding.linear ? "|linear" : ""));
    }
    return out;
}

struct Comparison {
    int graphs = 0;
    int compiled = 0;
    int failedBoth = 0;
    int skipped = 0;
    int mismatches = 0;
};

void CompareWithLegacy(const Graph& graph, const std::string& label, Comparison& stats)
{
    ++stats.graphs;
    const Canonical legacy = Canonicalize(GenerateMaterialShaderLegacy(graph));
    const Canonical current = Canonicalize(GenerateMaterialShader(graph));
    if (legacy.tooLarge || current.tooLarge) {
        ++stats.skipped;
        return;
    }
    if (legacy.ok != current.ok) {
        ++stats.mismatches;
        Check(false, label + ": legacy " + (legacy.ok ? "compiles" : "fails") + ", IR " + (current.ok ? "compiles" : "fails"));
        return;
    }
    if (!legacy.ok) {
        ++stats.failedBoth;
        return;
    }
    ++stats.compiled;
    if (legacy.statements != current.statements || legacy.declarations != current.declarations ||
        legacy.samplers != current.samplers) {
        ++stats.mismatches;
        if (stats.mismatches <= 5) {
            std::string detail;
            for (size_t i = 0; i < std::max(legacy.statements.size(), current.statements.size()); ++i) {
                const std::string a = i < legacy.statements.size() ? legacy.statements[i] : "<none>";
                const std::string b = i < current.statements.size() ? current.statements[i] : "<none>";
                if (a != b) detail += "\n  legacy: " + a.substr(0, 400) + "\n  IR:     " + b.substr(0, 400);
            }
            Check(false, label + ": Standard GLSL differs from the legacy generator" + detail);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------

Node& Add(Graph& graph, NodeType type) { return graph.CreateNode(type); }

void Link(Graph& graph, NodeID from, int output, NodeID to, int input)
{
    const Node* source = graph.FindNode(from);
    const Node* target = graph.FindNode(to);
    Check(source && target && size_t(output) < source->outputs.size() && size_t(input) < target->inputs.size() &&
              graph.CreateLink(source->outputs[size_t(output)], target->inputs[size_t(input)]),
          "link " + std::to_string(from) + "." + std::to_string(output) + " -> " + std::to_string(to) + "." +
              std::to_string(input));
}

const std::vector<NodeType>& FuzzTypes()
{
    static const std::vector<NodeType> types = [] {
        std::vector<NodeType> all;
        for (int t = int(NodeType::ConstantFloat); t < int(NodeType::Custom); ++t) all.push_back(NodeType(t));
        return all;
    }();
    return types;
}

void RegisterTestNode()
{
    CustomNodeDefinition definition;
    definition.owner = "MaterialGraphIRTests";
    definition.typeName = "TestPulse";
    definition.displayName = "Test Pulse";
    definition.functions = "float testPulse(float x) { return fract(x); }";
    definition.inputs = {{"Value", ValueType::Float1, ""}, {"Scale", ValueType::Float1, "{time}"}};
    definition.outputs = {{"Result", ValueType::Float1, "testPulse({0} * {1})"},
                          {"Screen", ValueType::Float2, "{screenPos}.xy * {0}"}};
    std::string error;
    Check(RegisterCustomNode(definition, error), "register test custom node: " + error);
}

/// A random graph over every core node type and the test plugin node; links go from earlier to later nodes, with
/// an occasional link back (a cycle when it closes one).
Graph RandomGraph(std::mt19937& rng)
{
    Graph graph;
    const NodeID output = Add(graph, NodeType::MaterialOutput).id;
    std::uniform_int_distribution<int> countDist(1, 12);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    static const float scalars[] = {0.0f, 0.5f, 1.0f, 2.5f, -1.0f, 0.25f};
    static const char* paths[] = {"textures/a.png", "textures/b.png", "textures/c.png", ""};
    static const char* operations[] = {">", "<", "==", ""};
    const auto pick = [&](size_t n) { return size_t(std::uniform_int_distribution<size_t>(0, n - 1)(rng)); };
    std::vector<NodeID> nodes;
    const int count = countDist(rng);
    for (int i = 0; i < count; ++i) {
        Node* node = unit(rng) < 0.08f ? graph.CreateNodeOfType("TestPulse")
                                       : &graph.CreateNode(FuzzTypes()[pick(FuzzTypes().size())]);
        node->scalar = scalars[pick(std::size(scalars))];
        node->color = {scalars[pick(6)], scalars[pick(6)], scalars[pick(6)]};
        node->boolValue = unit(rng) < 0.5f;
        node->maskR = unit(rng) < 0.6f;
        node->maskG = unit(rng) < 0.5f;
        node->maskB = unit(rng) < 0.4f;
        node->maskA = unit(rng) < 0.3f;
        node->operation = operations[pick(4)];
        node->resourcePath = paths[pick(4)];
        node->worldAlignedScale = scalars[pick(6)];
        node->parameterName = "p" + std::to_string(i);
        nodes.push_back(node->id);
    }
    const auto connectFrom = [&](size_t sourceLimit, PinID input) {
        for (int attempt = 0; attempt < 4 && sourceLimit > 0; ++attempt) {
            const Node* source = graph.FindNode(nodes[pick(sourceLimit)]);
            if (!source || source->outputs.empty()) continue;
            const PinID pin = source->outputs[pick(source->outputs.size())];
            if (graph.CanConnect(pin, input)) {
                graph.CreateLink(pin, input);
                return;
            }
        }
    };
    for (size_t i = 0; i < nodes.size(); ++i) {
        const std::vector<PinID> inputs = graph.FindNode(nodes[i])->inputs;
        for (const PinID input : inputs) {
            if (unit(rng) < 0.03f) connectFrom(nodes.size(), input); // may close a cycle
            else if (unit(rng) < 0.7f) connectFrom(i, input);
        }
    }
    const std::vector<PinID> outputs = graph.FindNode(output)->inputs;
    for (const PinID input : outputs) {
        if (unit(rng) < 0.5f) connectFrom(nodes.size(), input);
    }
    return graph;
}

/// One graph per node type and output pin, wired into every output its type fits.
void TestEveryNodeMatchesLegacy(Comparison& stats)
{
    for (const NodeType type : FuzzTypes()) {
        const NodeDefinition& definition = GetNodeDefinition(type);
        for (size_t pin = 0; pin < definition.outputs.size(); ++pin) {
            for (int variant = 0; variant < 2; ++variant) {
                Graph graph;
                const NodeID output = Add(graph, NodeType::MaterialOutput).id;
                Node& node = graph.CreateNode(type);
                node.resourcePath = "textures/a.png";
                node.boolValue = variant == 1;
                node.operation = variant == 1 ? "==" : "<";
                const NodeID id = node.id;
                if (variant == 1) {
                    // every input fed by a texture sample so operands carry coverage and vectors
                    const NodeID sample = Add(graph, NodeType::TextureSample).id;
                    graph.FindNode(sample)->resourcePath = "textures/b.png";
                    const Node* target = graph.FindNode(id);
                    for (size_t input = 0; input < target->inputs.size(); ++input) {
                        const Node* source = graph.FindNode(sample);
                        for (const PinID out : source->outputs) {
                            if (graph.CanConnect(out, target->inputs[input])) {
                                graph.CreateLink(out, target->inputs[input]);
                                break;
                            }
                        }
                    }
                }
                const Node* source = graph.FindNode(id);
                const Node* sink = graph.FindNode(output);
                for (const PinID input : sink->inputs) {
                    if (graph.CanConnect(source->outputs[pin], input)) graph.CreateLink(source->outputs[pin], input);
                }
                CompareWithLegacy(graph, std::string(NodeTypeName(type)) + " pin " + std::to_string(pin) +
                                             (variant ? " fed" : ""), stats);
            }
        }
    }
}

void TestRandomGraphsMatchLegacy(Comparison& stats, int count)
{
    std::mt19937 rng(0xA45u);
    for (int i = 0; i < count; ++i) {
        const Graph graph = RandomGraph(rng);
        CompareWithLegacy(graph, "random graph " + std::to_string(i), stats);
    }
}

void TestProjectGraphsMatchLegacy(const fs::path& root, Comparison& stats)
{
    for (const char* folder : {"assets", "Projects", "samples", "build/rendering-baseline/project"}) {
        std::error_code ec;
        if (!fs::is_directory(root / folder, ec)) continue;
        for (auto it = fs::recursive_directory_iterator(root / folder, fs::directory_options::skip_permission_denied, ec);
             it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (ec || it->path().extension() != ".hematerial") continue;
            MaterialComponent material;
            Graph graph;
            std::string name;
            std::string error;
            if (!LoadMaterialAssetCompat(it->path(), material, name, graph, error) || !graph.HasSourceGraph() ||
                graph.IsLegacyMode()) {
                continue;
            }
            CompareWithLegacy(graph, it->path().generic_string(), stats);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------

struct Tiled {
    Graph graph;
    NodeID output, sample, tiling, roughness, unused;
};

/// TexCoord -> Tiling -> TextureSample -> Base Color, a Float parameter into Roughness, and one unconnected node.
Tiled BuildTiled(bool reversedCreation)
{
    Tiled t;
    if (reversedCreation) {
        t.unused = Add(t.graph, NodeType::Abs).id;
        t.roughness = Add(t.graph, NodeType::FloatParameter).id;
        t.sample = Add(t.graph, NodeType::TextureSample).id;
        t.tiling = Add(t.graph, NodeType::TextureTilingOffset).id;
        t.output = Add(t.graph, NodeType::MaterialOutput).id;
    } else {
        t.output = Add(t.graph, NodeType::MaterialOutput).id;
        t.tiling = Add(t.graph, NodeType::TextureTilingOffset).id;
        t.sample = Add(t.graph, NodeType::TextureSample).id;
        t.roughness = Add(t.graph, NodeType::FloatParameter).id;
        t.unused = Add(t.graph, NodeType::Abs).id;
    }
    const NodeID uv = Add(t.graph, NodeType::TexCoord).id;
    const NodeID scale = Add(t.graph, NodeType::Vector2Parameter).id;
    t.graph.FindNode(scale)->color = {4.0f, 2.0f, 0.0f};
    t.graph.FindNode(scale)->parameterName = "Tiling";
    t.graph.FindNode(t.sample)->resourcePath = "textures/bricks.png";
    t.graph.FindNode(t.roughness)->scalar = 0.7f;
    t.graph.FindNode(t.roughness)->parameterName = "Roughness";
    Link(t.graph, uv, 0, t.tiling, 0);
    Link(t.graph, scale, 0, t.tiling, 1);
    Link(t.graph, t.tiling, 0, t.sample, 0);
    Link(t.graph, t.sample, 1, t.output, 0);
    Link(t.graph, t.roughness, 0, t.output, 2);
    return t;
}

void TestDeterminismAndIdentity()
{
    const Tiled a = BuildTiled(false);
    const Tiled b = BuildTiled(true);
    const MaterialGraphIR irA = LowerMaterialGraph(a.graph);
    const MaterialGraphIR irB = LowerMaterialGraph(b.graph);
    Check(irA.ok && irB.ok, "tiled graph lowers");
    Check(DescribeMaterialGraphIR(irA) == DescribeMaterialGraphIR(irB),
          "the IR does not depend on node ids or creation order:\n" + DescribeMaterialGraphIR(irA) + "---\n" +
              DescribeMaterialGraphIR(irB));
    const std::string sourceA = BuildMaterialGraphSource(GenerateMaterialShader(irA));
    Check(sourceA == BuildMaterialGraphSource(GenerateMaterialShader(irB)), "same topology, same Standard source");
    Check(DescribeMaterialGraphIR(LowerMaterialGraph(a.graph)) == DescribeMaterialGraphIR(irA), "lowering is repeatable");

    // dead-node elimination: the unconnected Abs is not lowered
    const bool hasAbs = std::any_of(irA.values.begin(), irA.values.end(),
                                    [](const GraphValue& v) { return v.op == GraphOp::Abs; });
    Check(!hasAbs, "unconnected nodes are not part of the IR");

    // stable parameter references: by node id, with the authored name and kind
    Check(irA.parameters.size() == 2, "two parameters reached");
    const auto roughness = std::find_if(irA.parameters.begin(), irA.parameters.end(),
                                        [&](const GraphParameter& p) { return p.node == a.roughness; });
    Check(roughness != irA.parameters.end() && roughness->name == "Roughness" &&
              roughness->kind == NodeType::FloatParameter && roughness->value[0] == 0.7f,
          "Roughness parameter keeps its node id, name, kind and value");
    Check(irA.textures.size() == 1 && irA.textures[0].path == "textures/bricks.png" && !irA.textures[0].linear,
          "one colour texture reference");
    Check(irA.outputs[size_t(SurfaceOutput::BaseColor)] >= 0 && irA.outputs[size_t(SurfaceOutput::Roughness)] >= 0 &&
              irA.outputs[size_t(SurfaceOutput::Metallic)] < 0,
          "connected outputs only");

    // invalidation: what changes the Standard program, and what only changes its bindings
    Tiled moved = BuildTiled(false);
    moved.graph.FindNode(moved.sample)->posX = 300.0f;
    moved.graph.FindNode(moved.unused)->scalar = 9.0f;
    Check(BuildMaterialGraphSource(GenerateMaterialShader(moved.graph)) == sourceA,
          "moving nodes and editing unconnected ones keeps the program");
    Tiled retextured = BuildTiled(false);
    retextured.graph.FindNode(retextured.sample)->resourcePath = "textures/tiles.png";
    const MaterialShaderGenerationResult retexturedShader = GenerateMaterialShader(retextured.graph);
    Check(BuildMaterialGraphSource(retexturedShader) == sourceA && retexturedShader.samplers.size() == 1 &&
              retexturedShader.samplers[0].resourcePath == "textures/tiles.png",
          "a texture change keeps the program and changes only its texture list");
    Tiled reparametered = BuildTiled(false);
    reparametered.graph.FindNode(reparametered.roughness)->scalar = 0.2f;
    Check(BuildMaterialGraphSource(GenerateMaterialShader(reparametered.graph)) != sourceA,
          "Standard bakes parameters: a parameter change changes the program");
    Tiled rewired = BuildTiled(false);
    Link(rewired.graph, rewired.sample, 2, rewired.output, 1);
    Check(BuildMaterialGraphSource(GenerateMaterialShader(rewired.graph)) != sourceA, "a topology change changes the program");
}

void TestValidation()
{
    {
        Graph graph;
        Add(graph, NodeType::Abs);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(!ir.ok && !ir.errors.empty() && Contains(ir.errors[0], "MaterialOutput"), "a graph needs a Material Output");
    }
    {
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        const NodeID a = Add(graph, NodeType::Add).id;
        const NodeID b = Add(graph, NodeType::Saturate).id;
        Link(graph, a, 0, b, 0);
        Link(graph, b, 0, a, 0);
        Link(graph, a, 0, output, 2);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(!ir.ok && Contains(DescribeMaterialGraphIR(ir), "cycle"), "cycles are rejected");
        Check(!GenerateMaterialShader(graph).ok, "a cycle does not compile");
    }
    {
        // a texture into a number: kept by loading as an orphan link, rejected by lowering
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        const NodeID texture = Add(graph, NodeType::TextureObject).id;
        const NodeID saturate = Add(graph, NodeType::Saturate).id;
        Check(!graph.CanConnect(graph.FindNode(texture)->outputs[0], graph.FindNode(saturate)->inputs[0]),
              "the editor refuses a texture into a number");
        graph.CreateLinkWithID(100, graph.FindNode(texture)->outputs[0], graph.FindNode(saturate)->inputs[0]);
        Link(graph, saturate, 0, output, 1);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(!ir.ok && Contains(DescribeMaterialGraphIR(ir), "needs a number"), "texture into a number is an error");
    }
    {
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        const NodeID sample = Add(graph, NodeType::TextureSampleFromObject).id;
        Link(graph, sample, 1, output, 0);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(!ir.ok && Contains(DescribeMaterialGraphIR(ir), "Texture Object"), "sampling needs a texture object");
    }
    {
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        Node& unknown = graph.CreateNodeWithID(50, NodeType::Unknown, "Mystery");
        unknown.serializedType = "MysteryNode"; // as loading a node of a type this build does not know sets it
        graph.SetPinIDsForNode(unknown.id, {}, {500});
        graph.CreateLinkWithID(101, 500, graph.FindNode(output)->inputs[1]);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(!ir.ok && Contains(DescribeMaterialGraphIR(ir), "MysteryNode"),
              "an unknown node is named in the error:\n" + DescribeMaterialGraphIR(ir));
    }
    {
        // Standard's limit: 16 textures. The IR has none.
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        NodeID last = 0;
        for (int i = 0; i < 17; ++i) {
            const NodeID sample = Add(graph, NodeType::TextureSample).id;
            graph.FindNode(sample)->resourcePath = "t" + std::to_string(i) + ".png";
            if (last) {
                const NodeID add = Add(graph, NodeType::Add).id;
                Link(graph, last, 0, add, 0);
                Link(graph, sample, 2, add, 1);
                last = add;
            } else {
                last = sample;
            }
        }
        Link(graph, last, 0, output, 1);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(ir.ok && ir.textures.size() == 17, "the IR keeps every texture");
        const MaterialShaderGenerationResult generated = GenerateMaterialShader(ir);
        Check(!generated.ok && Contains(generated.diagnostics.back(), "at most 16"), "Standard refuses a 17th texture");
    }
}

void TestClassificationAndRequirements()
{
    for (int t = int(NodeType::MaterialOutput); t <= int(NodeType::Unknown); ++t) {
        const GraphPortability portability = NodePortability(NodeType(t));
        Check(std::string(GraphPortabilityName(portability)) != "", "every node type is classified");
    }
    Check(NodePortability(NodeType::Multiply) == GraphPortability::Portable, "math is portable");
    Check(NodePortability(NodeType::StaticSwitchParameter) == GraphPortability::Portable, "static switch is portable");
    Check(NodePortability(NodeType::TextureSample) == GraphPortability::PortableWithRequirements, "sampling has requirements");
    Check(NodePortability(NodeType::Custom) == GraphPortability::RendererSpecific, "plugin GLSL is renderer-specific");
    Check(NodePortability(NodeType::Transform) == GraphPortability::Unsupported, "Transform is incomplete");

    {
        // constants only: portable, no requirements
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        const NodeID value = Add(graph, NodeType::ConstantFloat).id;
        Link(graph, value, 0, output, 2);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(ir.portability == GraphPortability::Portable && ir.requirements == 0, "a constant roughness is portable");
    }
    {
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        const NodeID normal = Add(graph, NodeType::NormalTextureSample).id;
        const NodeID world = Add(graph, NodeType::WorldAlignedTexture).id;
        Link(graph, normal, 0, output, 4);
        Link(graph, world, 0, output, 0);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        const uint32_t expected = GraphRequirement::TangentFrame | GraphRequirement::WorldPosition |
                                  GraphRequirement::GeometricNormal | GraphRequirement::TextureFootprint |
                                  GraphRequirement::VertexColor | GraphRequirement::MeshUv0;
        Check(ir.requirements == expected, "normal map and world-aligned requirements: " + std::to_string(ir.requirements));
        Check(ir.portability == GraphPortability::PortableWithRequirements, "portable with requirements");
    }
    {
        // a UV computed from constants needs no mesh UVs
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        const NodeID append = Add(graph, NodeType::AppendVector).id;
        const NodeID sample = Add(graph, NodeType::TextureSample).id;
        Link(graph, append, 0, sample, 0);
        Link(graph, sample, 2, output, 1);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(ir.requirements == uint32_t(GraphRequirement::TextureFootprint), "sampling at a constant UV");
    }
    {
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        Node* pulse = graph.CreateNodeOfType("TestPulse");
        Check(pulse != nullptr, "test plugin node exists");
        const NodeID id = pulse->id;
        const NodeID transform = Add(graph, NodeType::Transform).id;
        const NodeID refraction = Add(graph, NodeType::ConstantFloat).id;
        Link(graph, id, 1, output, 1);
        Link(graph, id, 0, transform, 0);
        Link(graph, transform, 0, output, 3);
        Link(graph, refraction, 0, output, 10);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(ir.ok, "plugin graph lowers");
        Check((ir.requirements & uint32_t(GraphRequirement::Time)) && (ir.requirements & uint32_t(GraphRequirement::ScreenPosition)),
              "placeholders become requirements");
        Check(ir.portability == GraphPortability::Unsupported, "Transform and Refraction make it unsupported as authored");
        Check(ir.warnings.size() == 2 && Contains(ir.warnings[0] + ir.warnings[1], "Transform") &&
                  Contains(ir.warnings[0] + ir.warnings[1], "Refraction"),
              "nothing ignored silently: Transform and Refraction warn");
        Check(ir.extensions.size() == 2 && ir.extensions[0].definition.owner == "MaterialGraphIRTests" &&
                  ir.extensions[0].definition.functions == "float testPulse(float x) { return fract(x); }",
              "plugin source and owner are kept");
        const MaterialShaderGenerationResult generated = GenerateMaterialShader(ir);
        Check(generated.ok && Contains(generated.declarations, "testPulse") && Contains(generated.body, "ubo.time") &&
                  Contains(generated.body, "gl_FragCoord"),
              "Standard expands the plugin GLSL");
    }
    {
        // static switch: resolved when compiling, still a named parameter
        Graph graph;
        const NodeID output = Add(graph, NodeType::MaterialOutput).id;
        Node& sw = graph.CreateNode(NodeType::StaticSwitchParameter);
        sw.boolValue = true;
        sw.parameterName = "UseB";
        const NodeID id = sw.id;
        const NodeID a = Add(graph, NodeType::ConstantFloat).id;
        const NodeID b = Add(graph, NodeType::Abs).id;
        Link(graph, a, 0, id, 0);
        Link(graph, b, 0, id, 1);
        Link(graph, id, 0, output, 2);
        const MaterialGraphIR ir = LowerMaterialGraph(graph);
        Check(ir.parameters.size() == 1 && ir.parameters[0].name == "UseB" && ir.parameters[0].value[0] == 1.0f,
              "static switch recorded as a parameter");
        Check(std::any_of(ir.values.begin(), ir.values.end(), [](const GraphValue& v) { return v.op == GraphOp::Abs; }),
              "the selected input is lowered");
    }
}

double MicrosecondsPer(int rounds, const std::function<void()>& work)
{
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < rounds; ++i) work();
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / rounds;
}

/// Sixteen tiled texture layers blended by parameters, with roughness, metallic and a normal map: a large graph.
Graph BuildLayered()
{
    Graph graph;
    const NodeID output = Add(graph, NodeType::MaterialOutput).id;
    const NodeID uv = Add(graph, NodeType::TexCoord).id;
    NodeID color = 0;
    NodeID rough = 0;
    for (int i = 0; i < 14; ++i) {
        const NodeID tiling = Add(graph, NodeType::TextureTilingOffset).id;
        const NodeID scale = Add(graph, NodeType::Vector2Parameter).id;
        graph.FindNode(scale)->color = {float(i + 1), float(i + 2), 0.0f};
        graph.FindNode(scale)->parameterName = "Tiling" + std::to_string(i);
        Link(graph, uv, 0, tiling, 0);
        Link(graph, scale, 0, tiling, 1);
        const NodeID sample = Add(graph, NodeType::TextureSample).id;
        graph.FindNode(sample)->resourcePath = "textures/layer" + std::to_string(i) + ".png";
        Link(graph, tiling, 0, sample, 0);
        if (!color) {
            color = sample;
            rough = sample;
            continue;
        }
        const NodeID weight = Add(graph, NodeType::FloatParameter).id;
        graph.FindNode(weight)->scalar = 0.5f;
        graph.FindNode(weight)->parameterName = "Weight" + std::to_string(i);
        const NodeID blend = Add(graph, NodeType::HeightBlend).id;
        Link(graph, color, i == 1 ? 1 : 0, blend, 0);
        Link(graph, sample, 1, blend, 1);
        Link(graph, weight, 0, blend, 2);
        color = blend;
        const NodeID mul = Add(graph, NodeType::Multiply).id;
        Link(graph, rough, i == 1 ? 2 : 0, mul, 0);
        Link(graph, sample, 2, mul, 1);
        rough = mul;
    }
    const NodeID normal = Add(graph, NodeType::NormalTextureSample).id;
    graph.FindNode(normal)->resourcePath = "textures/normal.png";
    const NodeID metal = Add(graph, NodeType::MetallicTextureSample).id;
    graph.FindNode(metal)->resourcePath = "textures/metal.png";
    Link(graph, color, 0, output, 0);
    Link(graph, rough, 0, output, 2);
    Link(graph, metal, 0, output, 1);
    Link(graph, normal, 0, output, 4);
    return graph;
}

void Bench(const fs::path& root)
{
    const Tiled simple = BuildTiled(false);
    const Graph layered = BuildLayered();
    std::mt19937 rng(7);
    Graph complex;
    size_t best = 0;
    for (int i = 0; i < 400; ++i) { // the largest compiling graph of a few hundred random ones
        Graph candidate = RandomGraph(rng);
        const MaterialGraphIR ir = LowerMaterialGraph(candidate);
        if (ir.ok && ir.values.size() > best) {
            best = ir.values.size();
            complex = std::move(candidate);
        }
    }
    const fs::path shaders = root / "shaders";
    const bool compile = MaterialShaderCompilerAvailable() && fs::exists(shaders / "triangle.frag");
    if (compile) CompileMaterialGraph(simple.graph, shaders); // glslang's one-time start-up is not a graph's cost
    for (const auto& [label, graph] : {std::pair<const char*, const Graph*>{"simple", &simple.graph},
                                       {"random", &complex}, {"layered", &layered}}) {
        const MaterialGraphIR ir = LowerMaterialGraph(*graph);
        volatile size_t sink = 0;
        const double lower = MicrosecondsPer(2000, [&] { sink = sink + LowerMaterialGraph(*graph).values.size(); });
        const double emit = MicrosecondsPer(2000, [&] { sink = sink + GenerateMaterialShader(ir).body.size(); });
        const double legacy = MicrosecondsPer(2000, [&] { sink = sink + GenerateMaterialShaderLegacy(*graph).body.size(); });
        const double hash = MicrosecondsPer(2000, [&] {
            sink = sink + Hephaestus::HashMaterialShaderSource(BuildMaterialGraphSource(GenerateMaterialShader(*graph)));
        });
        std::cout << "[Bench] " << label << " graph (" << graph->GetNodes().size() << " nodes, " << ir.values.size()
                  << " IR values): lower " << lower << " us, Standard GLSL " << emit << " us, legacy generator "
                  << legacy << " us, lower+GLSL+hash " << hash << " us\n";
        if (compile) {
            const MaterialShaderGenerationResult generated = GenerateMaterialShader(ir);
            MaterialShaderCompileResult compiled;
            const double glslang = MicrosecondsPer(3, [&] { compiled = CompileMaterialShader(generated, shaders); });
            Check(compiled.ok, std::string(label) + " graph compiles with glslang");
            std::cout << "[Bench] " << label << " graph: glslang raster + ray-traced builds " << glslang / 1000.0
                      << " ms, SPIR-V " << compiled.shader.spirv.size() * 4 << " + "
                      << compiled.shader.spirvRayTraced.size() * 4 << " bytes, " << ir.textures.size() << " textures\n";
        }
    }
}


// ---------------------------------------------------------------------------------------------------------------
// --write-validation <project>: graph validation materials for the A4.5 runtime checks. One material per node type
// (its inputs fed by textures and parameters, its output wired to the surface) and composite cases (layered, masked,
// blended, additive, emissive), saved with the IR compiler as <project>/assets/materials/a45/<name>.hematerial and its
// .hemshader. The same programs compiled from the legacy generator go to <project>/a45_legacy and the IR ones to
// <project>/a45_ir, so the renderer can draw both from the same scene.

const char* kChecker = "assets/textures/a45/checker.png"; // colour, alpha stripes
const char* kNoise = "assets/textures/a45/noise.png";     // grey
const char* kNormal = "assets/textures/a45/normal.png";   // tangent-space bumps

struct ValidationMaterial {
    std::string name;
    Graph graph;
    MaterialComponent values;
};

NodeID Sample(Graph& graph, const char* path, NodeType type = NodeType::TextureSample)
{
    Node& node = graph.CreateNode(type);
    node.resourcePath = path;
    return node.id;
}

NodeID Tiled(Graph& graph, const char* path, float tiling)
{
    const NodeID uv = Add(graph, NodeType::TexCoord).id;
    const NodeID tile = Add(graph, NodeType::TextureTilingOffset).id;
    Node& scale = graph.CreateNode(NodeType::Vector2Parameter);
    scale.color = {tiling, tiling, 0.0f};
    scale.parameterName = "Tiling";
    Link(graph, uv, 0, tile, 0);
    Link(graph, scale.id, 0, tile, 1);
    const NodeID sample = Sample(graph, path);
    Link(graph, tile, 0, sample, 0);
    return sample;
}

/// The first output pin of `from` that fits `input` of `to`, linked; false when none does.
bool LinkAny(Graph& graph, NodeID from, NodeID to, size_t input)
{
    const Node* source = graph.FindNode(from);
    const Node* target = graph.FindNode(to);
    for (const PinID out : source->outputs) {
        if (graph.CanConnect(out, target->inputs[input])) {
            graph.CreateLink(out, target->inputs[input]);
            return true;
        }
    }
    return false;
}

ValidationMaterial NodeMaterial(NodeType type)
{
    ValidationMaterial m;
    m.name = "Node_" + std::string(NodeTypeName(type));
    Graph& graph = m.graph;
    const NodeID output = Add(graph, NodeType::MaterialOutput).id;
    Node& node = graph.CreateNode(type);
    const NodeID id = node.id;
    node.resourcePath = type == NodeType::NormalTextureSample ? kNormal : kChecker;
    node.boolValue = true;
    node.scalar = 0.8f;
    node.color = {0.9f, 0.4f, 0.2f};
    node.operation = ">";
    node.worldAlignedScale = 0.5f;
    node.parameterName = "Value";
    node.maskR = true;
    node.maskG = false;
    node.maskB = true;
    node.maskA = false;
    // inputs: checker, noise, a constant, a parameter
    const NodeType defaults[] = {NodeType::TextureSample, NodeType::TextureSample, NodeType::ConstantFloat, NodeType::FloatParameter};
    const size_t inputs = graph.FindNode(id)->inputs.size();
    for (size_t i = 0; i < inputs; ++i) {
        const Pin* pin = graph.FindPin(graph.FindNode(id)->inputs[i]);
        NodeID source;
        if (pin->valueType == ValueType::Sampler2D) {
            Node& object = graph.CreateNode(NodeType::TextureObject);
            object.resourcePath = kChecker;
            source = object.id;
        } else if (pin->valueType == ValueType::Float2) {
            source = Add(graph, NodeType::TexCoord).id;
        } else if (defaults[std::min<size_t>(i, 3)] == NodeType::TextureSample) {
            source = Tiled(graph, i == 0 ? kChecker : kNoise, i == 0 ? 2.0f : 3.0f);
        } else {
            Node& value = graph.CreateNode(defaults[std::min<size_t>(i, 3)]);
            value.scalar = i == 2 ? 0.35f : 0.65f;
            value.parameterName = "Input" + std::to_string(i);
            source = value.id;
        }
        LinkAny(graph, source, id, i);
    }
    // the node's first output to the surface, through a sample when it is a UV or a texture
    NodeID result = id;
    const ValueType outType = graph.FindPin(graph.FindNode(id)->outputs[0])->valueType;
    if (outType == ValueType::Float2) {
        result = Sample(graph, kChecker);
        Link(graph, id, 0, result, 0);
    } else if (outType == ValueType::Sampler2D) {
        result = Add(graph, NodeType::TextureSampleFromObject).id;
        Link(graph, id, 0, result, 0);
    }
    if (type == NodeType::NormalTextureSample || type == NodeType::NormalUnpack) {
        Link(graph, result, 0, output, 4);
        Link(graph, Tiled(graph, kChecker, 1.0f), 1, output, 0);
    } else if (type == NodeType::RoughnessTextureSample || type == NodeType::MetallicTextureSample ||
               type == NodeType::AoTextureSample) {
        const NodeID inverted = Add(graph, NodeType::OneMinus).id;
        Link(graph, result, 0, inverted, 0);
        Link(graph, inverted, 0, output, type == NodeType::MetallicTextureSample ? 1 : type == NodeType::AoTextureSample ? 6 : 2);
        Link(graph, Tiled(graph, kChecker, 1.0f), 1, output, 0);
    } else {
        // Base Color; a scalar result also drives roughness so the surface shows it in both
        const NodeID saturate = Add(graph, NodeType::Saturate).id;
        LinkAny(graph, result, output, 0);
        if (LinkAny(graph, result, saturate, 0)) Link(graph, saturate, 0, output, 2);
    }
    m.values.roughness = 0.6f;
    return m;
}

std::vector<ValidationMaterial> ValidationMaterials()
{
    std::vector<ValidationMaterial> all;
    for (const NodeType type : FuzzTypes()) all.push_back(NodeMaterial(type));
    {
        ValidationMaterial m{"Layered", BuildLayered(), {}};
        // the layered graph's texture names do not exist in the project: use the real ones
        int i = 0;
        for (const Node& node : m.graph.GetNodes()) {
            Node* edit = m.graph.FindNode(node.id);
            if (!edit->resourcePath.empty()) edit->resourcePath = (i++ % 3 == 0) ? kChecker : (i % 3 == 1 ? kNoise : kChecker);
            if (edit->type == NodeType::NormalTextureSample) edit->resourcePath = kNormal;
        }
        all.push_back(std::move(m));
    }
    const auto coverage = [&](const char* name, MaterialBlendMode mode, int pin) {
        ValidationMaterial m;
        m.name = name;
        m.values.blendMode = mode;
        m.values.opacityMask = 0.5f;
        const NodeID output = Add(m.graph, NodeType::MaterialOutput).id;
        const NodeID color = Tiled(m.graph, kChecker, 2.0f);
        Link(m.graph, color, 1, m.graph.FindNode(output)->id, 0); // its alpha is the Base Color's coverage
        const NodeID noise = Tiled(m.graph, kNoise, 1.0f);
        const NodeID shaped = Add(m.graph, NodeType::SmoothStep).id;
        Link(m.graph, noise, 2, shaped, 2);
        Link(m.graph, shaped, 0, output, pin);
        if (mode == MaterialBlendMode::Additive || pin == 3) {
            Link(m.graph, color, 1, output, 3);
        }
        return m;
    };
    all.push_back(coverage("Masked", MaterialBlendMode::Masked, 8));
    all.push_back(coverage("MaskedClip", MaterialBlendMode::Opaque, 9));
    all.push_back(coverage("Blended", MaterialBlendMode::AlphaBlend, 8));
    all.push_back(coverage("Additive", MaterialBlendMode::Additive, 8));
    {
        ValidationMaterial m = coverage("Emissive", MaterialBlendMode::Opaque, 7);
        m.values.emissiveStrength = 2.0f;
        all.push_back(std::move(m));
    }
    for (ValidationMaterial& m : all) {
        m.graph.SetHasSourceGraph(true);
        m.graph.SetLegacyMode(false);
        m.graph.SetGraphEditingEnabled(true);
    }
    return all;
}

int WriteValidation(const fs::path& project)
{
    const fs::path shaders = fs::current_path() / "shaders";
    const fs::path materials = project / "assets/materials/a45";
    fs::create_directories(materials);
    fs::create_directories(project / "a45_legacy");
    fs::create_directories(project / "a45_ir");
    int written = 0;
    for (const ValidationMaterial& m : ValidationMaterials()) {
        const fs::path path = materials / (m.name + ".hematerial");
        MaterialComponent values = m.values;
        std::string error;
        EvaluateGraph(m.graph, values, error); // the flat values beside the graph, as the editor saves them
        values.blendMode = m.values.blendMode;
        values.opacityMask = m.values.opacityMask;
        values.emissiveStrength = m.values.emissiveStrength;
        std::vector<std::string> diagnostics;
        if (!Check(SaveMaterialAssetCompat(path, values, m.name, m.graph, {}, error, &diagnostics), m.name + ": " + error)) continue;
        const MaterialGraphIR ir = LowerMaterialGraph(m.graph);
        const bool own = GraphNeedsCompiledShader(m.graph);
        const fs::path compiled = Hephaestus::CompiledMaterialShaderPath(path);
        Check(!own || fs::exists(compiled), m.name + ": compiled program written");
        if (own) {
            fs::copy_file(compiled, project / "a45_ir" / compiled.filename(), fs::copy_options::overwrite_existing);
            const MaterialShaderCompileResult legacy = CompileMaterialShader(GenerateMaterialShaderLegacy(m.graph), shaders);
            Check(legacy.ok, m.name + ": legacy program compiles");
            Check(Hephaestus::WriteCompiledMaterialShader(project / "a45_legacy" / compiled.filename(), legacy.shader, error),
                  m.name + ": " + error);
        }
        std::cout << m.name << ": " << (own ? "own program" : "standard shader") << ", " << ir.values.size()
                  << " values, " << GraphPortabilityName(ir.portability) << ", requirements " << ir.requirements;
        for (const std::string& d : diagnostics) std::cout << " [" << d << "]";
        std::cout << "\n";
        ++written;
    }
    std::cout << written << " validation materials in " << materials.generic_string() << "\n";
    return g_failures ? 1 : 0;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc > 2 && std::string(argv[1]) == "--write-validation") {
        return WriteValidation(argv[2]); // run from the repository root (shaders/)
    }
    const fs::path root = argc > 1 ? fs::path(argv[1]) : fs::current_path();
    RegisterTestNode();

    TestValidation();
    TestDeterminismAndIdentity();
    TestClassificationAndRequirements();

    Comparison stats;
    TestEveryNodeMatchesLegacy(stats);
    const int perNode = stats.graphs;
    TestRandomGraphsMatchLegacy(stats, 5000);
    const int random = stats.graphs - perNode;
    TestProjectGraphsMatchLegacy(root, stats);
    CompareWithLegacy(BuildTiled(false).graph, "tiled", stats);
    CompareWithLegacy(BuildLayered(), "layered", stats);
    std::cout << "[Legacy] " << stats.graphs << " graphs (" << perNode << " per-node, " << random << " random, "
              << stats.graphs - perNode - random - 2 << " project assets, tiled, layered): " << stats.compiled << " compiled, "
              << stats.failedBoth << " rejected by both, " << stats.skipped << " too large to expand, "
              << stats.mismatches << " mismatches\n";
    Check(stats.mismatches == 0, "the IR-based Standard compiler matches the legacy generator");
    Check(stats.compiled > 1000, "enough compiling graphs compared");

    Bench(root);
    UnregisterCustomNodes("MaterialGraphIRTests");
    if (g_failures) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "MaterialGraphIRTests passed\n";
    return 0;
}

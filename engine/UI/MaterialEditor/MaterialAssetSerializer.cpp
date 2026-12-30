#include "MaterialAssetSerializer.h"
#include "../../Material/MaterialGraphEvaluator.h"
#include "../../Material/MaterialNodeDefinitions.h"
#include "MaterialShaderCompiler.h"
#include "../../Assets/AssetPathPolicy.h"
#include "../../Material/MaterialAsset.h"

#include <algorithm>
#include <unordered_set>

#include <nlohmann/json.hpp>
#include "../../Scene/MaterialLayersJson.h"

namespace MaterialEditor {
namespace {

using json = nlohmann::json;

std::string NodeTypeToString(NodeType type) {
    return std::string(NodeTypeName(type));
}

void MergeUnknownInto(json& destination, const json& unknown) {
    if (!unknown.is_object()) {
        return;
    }
    for (auto it = unknown.begin(); it != unknown.end(); ++it) {
        destination[it.key()] = it.value();
    }
}

} // namespace

bool LoadMaterialAssetCompat(const std::filesystem::path& path,
                             MaterialComponent& outMaterial,
                             std::string& outDisplayName,
                             Graph& outGraph,
                             std::string& outError) {
    outMaterial = MaterialComponent();
    outDisplayName = path.stem().string();
    outGraph.Clear();

    Hephaestus::MaterialAssetDocument document;
    if (!Hephaestus::ReadMaterialAsset(path, document, outError)) {
        return false;
    }
    outMaterial = document.material;
    outDisplayName = document.name;
    std::vector<std::string> warnings = std::move(document.warnings);
    const bool hasGraph = document.Graph() != nullptr;
    outGraph.SetOriginalRootJson(std::move(document.root));

    if (!hasGraph) {
        outGraph.SetHasSourceGraph(false);
        outGraph.SetLegacyMode(true);
        outGraph.SetGraphEditingEnabled(false);
        outGraph.SetLoadWarnings(std::move(warnings));
        outError.clear();
        return true;
    }

    outGraph.SetHasSourceGraph(true);
    const json& graphObj = outGraph.GetOriginalRootJson()["graph"];

    const bool graphValid = ParseMaterialGraph(graphObj, outGraph, warnings);

    outGraph.SetLegacyMode(!graphValid);
    outGraph.SetGraphEditingEnabled(graphValid);
    outGraph.SetLoadWarnings(std::move(warnings));

    outError.clear();
    return true;
}

bool SaveMaterialAssetCompat(const std::filesystem::path& path,
                             const MaterialComponent& material,
                             const std::string& displayName,
                             const Graph& graph,
                             const NodePositionProvider& nodePositionProvider,
                             std::string& outError,
                             std::vector<std::string>* shaderDiagnostics) {
    json root = graph.HasOriginalRootJson() ? graph.GetOriginalRootJson() : json::object();
    if (!root.is_object()) {
        root = json::object();
    }

    Hephaestus::StoreMaterialAssetValues(material, displayName, root);

    if (!(graph.IsLegacyMode() && !graph.IsGraphEditingEnabled())) {
        json graphJson = (root.contains("graph") && root["graph"].is_object()) ? root["graph"] : json::object();
        MergeUnknownInto(graphJson, graph.GetGraphUnknownFields());

        json nodes = json::array();
        for (const Node& node : graph.GetNodes()) {
            json nodeJson = json::object();
            MergeUnknownInto(nodeJson, node.unknownFields);

            const std::string typeString =
                ((node.type == NodeType::Unknown || node.type == NodeType::Custom) && !node.serializedType.empty())
                    ? node.serializedType
                    : NodeTypeToString(node.type);

            nodeJson["id"] = node.id;
            nodeJson["type"] = typeString;
            nodeJson["displayName"] = node.displayName;
            nodeJson["scalar"] = node.scalar;
            nodeJson["color"] = { node.color.x, node.color.y, node.color.z };
            nodeJson["resourcePath"] = Hephaestus::AssetPathPolicy::ToPortableKey({}, node.resourcePath);
            nodeJson["worldAlignedScale"] = node.worldAlignedScale;
            if (!node.parameterName.empty()) nodeJson["parameterName"] = node.parameterName;
            if (!node.operation.empty()) nodeJson["operation"] = node.operation;
            if (!node.sourceSpace.empty()) nodeJson["sourceSpace"] = node.sourceSpace;
            if (!node.targetSpace.empty()) nodeJson["targetSpace"] = node.targetSpace;
            nodeJson["boolValue"] = node.boolValue;
            nodeJson["maskR"] = node.maskR;
            nodeJson["maskG"] = node.maskG;
            nodeJson["maskB"] = node.maskB;
            nodeJson["maskA"] = node.maskA;

            float posX = node.posX;
            float posY = node.posY;
            if (nodePositionProvider) {
                float editorX = 0.0f;
                float editorY = 0.0f;
                if (nodePositionProvider(node.id, editorX, editorY)) {
                    posX = editorX;
                    posY = editorY;
                }
            }
            nodeJson["posX"] = posX;
            nodeJson["posY"] = posY;

            nodeJson["inputPins"] = node.inputs;
            nodeJson["outputPins"] = node.outputs;

            nodes.push_back(std::move(nodeJson));
        }

        json links = json::array();
        for (const Link& link : graph.GetLinks()) {
            if (link.orphan && graph.ShouldCleanOrphansOnSave()) {
                continue;
            }

            json linkJson = json::object();
            MergeUnknownInto(linkJson, link.unknownFields);

            linkJson["id"] = link.id;
            if (link.directionRepairedInMemory && !graph.ShouldApplyGraphRepairsOnSave()) {
                linkJson["startPin"] = link.originalStartPin;
                linkJson["endPin"] = link.originalEndPin;
            } else {
                linkJson["startPin"] = link.startPin;
                linkJson["endPin"] = link.endPin;
            }

            links.push_back(std::move(linkJson));
        }

        graphJson["nodes"] = std::move(nodes);
        graphJson["links"] = std::move(links);
        root["graph"] = std::move(graphJson);
    }

    if (!Hephaestus::WriteMaterialAssetFile(path, root, outError)) {
        return false;
    }

    std::vector<std::string> diagnostics;
    const std::filesystem::path shaderPath = Hephaestus::CompiledMaterialShaderPath(path);
    bool keepShader = false;
    const auto missingNode = std::find_if(graph.GetNodes().begin(), graph.GetNodes().end(),
                                          [](const Node& node) { return node.type == NodeType::Unknown; });
    if (missingNode != graph.GetNodes().end()) {
        keepShader = true;
        diagnostics.push_back("Kept the last compiled shader: the " + missingNode->serializedType +
                              " node's plugin is not loaded, so the graph cannot be compiled.");
    } else if (graph.HasSourceGraph() && !graph.IsLegacyMode() && GraphNeedsCompiledShader(graph)) {
        // A save that changes only parameter values or textures keeps the program it replaces: no shader compile.
        Hephaestus::CompiledMaterialShader previous;
        std::string readError;
        const bool hasPrevious = Hephaestus::ReadCompiledMaterialShader(shaderPath, previous, readError);
        MaterialShaderCompileResult compiled =
            CompileMaterialGraph(graph, FindMaterialShaderSourceDirectory(), hasPrevious ? &previous : nullptr);
        diagnostics = std::move(compiled.diagnostics);
        std::string writeError;
        if (compiled.ok && Hephaestus::WriteCompiledMaterialShader(shaderPath, compiled.shader, writeError)) {
            keepShader = true;
        } else if (!writeError.empty()) {
            diagnostics.push_back(writeError);
        }
    }
    if (!keepShader) {
        std::error_code ec;
        std::filesystem::remove(shaderPath, ec);
    }
    if (shaderDiagnostics) {
        *shaderDiagnostics = std::move(diagnostics);
    }

    outError.clear();
    return true;
}

void BuildMinimalGraphFromLegacyPbr(const MaterialComponent& material, Graph& graph) {
    const bool hadOriginalRoot = graph.HasOriginalRootJson();
    json originalRoot = graph.GetOriginalRootJson();
    graph.Clear();
    if (hadOriginalRoot) {
        graph.SetOriginalRootJson(std::move(originalRoot));
    }
    graph.SetLegacyMode(false);
    graph.SetGraphEditingEnabled(true);
    graph.SetHasSourceGraph(true);

    constexpr float kRowHeight = 120.0f;
    constexpr float kInputX = 160.0f;
    constexpr float kSampleX = -80.0f;
    const MaterialComponent defaults;

    // CreateNode may reallocate the node list, so keep copies of pin ids rather than node references.
    Node& outputNode = graph.CreateNode(NodeType::MaterialOutput);
    const NodeID outputId = outputNode.id;
    const std::vector<PinID> outputInputs = outputNode.inputs;
    float rowY = 0.0f;

    auto place = [](Node& node, float x, float y) {
        node.posX = x;
        node.posY = y;
    };
    auto link = [&](PinID from, size_t outputSlot) {
        if (from != 0 && outputSlot < outputInputs.size()) {
            graph.CreateLink(from, outputInputs[outputSlot]);
        }
    };
    auto scalarNode = [&](float value, float x, float y) {
        Node& node = graph.CreateNode(NodeType::ConstantFloat);
        node.scalar = value;
        place(node, x, y);
        return node.outputs.empty() ? PinID{0} : node.outputs[0];
    };
    auto colorNode = [&](const Vec3& value, float x, float y) {
        Node& node = graph.CreateNode(NodeType::ConstantVec3);
        node.color = Float3{value.x, value.y, value.z};
        place(node, x, y);
        return node.outputs.empty() ? PinID{0} : node.outputs[0];
    };
    auto multiply = [&](PinID a, PinID b, float x, float y) {
        Node& node = graph.CreateNode(NodeType::Multiply);
        place(node, x, y);
        const std::vector<PinID> inputs = node.inputs;
        const PinID result = node.outputs.empty() ? PinID{0} : node.outputs[0];
        if (inputs.size() >= 2) {
            graph.CreateLink(a, inputs[0]);
            graph.CreateLink(b, inputs[1]);
        }
        return result;
    };
    auto sample = [&](NodeType type, const std::string& path, bool scalar, uint32_t channel, float y) {
        const bool worldAligned = material.useWorldAlignedTexture;
        const bool split = scalar && channel != 0;
        Node& node = graph.CreateNode(worldAligned ? NodeType::WorldAlignedTexture
                                      : split      ? NodeType::TextureSample
                                                   : type);
        node.resourcePath = path;
        node.worldAlignedScale = material.worldTextureScale;
        node.boolValue = scalar || type == NodeType::NormalTextureSample;
        place(node, split ? kSampleX - 220.0f : kSampleX, y);
        const std::vector<PinID> outputs = node.outputs;
        if (outputs.empty()) {
            return PinID{0};
        }
        if (!split) {
            return worldAligned && scalar && outputs.size() > 1 ? outputs[1] : outputs[0];
        }
        Node& breakNode = graph.CreateNode(NodeType::BreakVector);
        place(breakNode, kSampleX, y);
        const std::vector<PinID> breakInputs = breakNode.inputs;
        const std::vector<PinID> breakOutputs = breakNode.outputs;
        if (breakInputs.empty() || channel >= breakOutputs.size()) {
            return PinID{0};
        }
        graph.CreateLink(outputs[0], breakInputs[0]);
        return breakOutputs[channel];
    };
    auto mapTimes = [&](NodeType type, const std::string& path, uint32_t channel, float factor, size_t outputSlot) {
        PinID map = sample(type, path, true, channel, rowY);
        if (factor != 1.0f) {
            map = multiply(map, scalarNode(factor, kSampleX, rowY + kRowHeight * 0.5f), kInputX, rowY);
            rowY += kRowHeight * 0.5f;
        }
        link(map, outputSlot);
        rowY += kRowHeight;
    };

    if (material.useAlbedoTexture && !material.albedoTexturePath.empty()) {
        PinID color = sample(NodeType::AlbedoTextureSample, material.albedoTexturePath, false, 0, rowY);
        const Vec3& tint = material.albedo;
        if (tint.x != 1.0f || tint.y != 1.0f || tint.z != 1.0f) {
            color = multiply(color, colorNode(tint, kSampleX, rowY + kRowHeight * 0.5f), kInputX, rowY);
            rowY += kRowHeight * 0.5f;
        }
        link(color, 0);
    } else {
        link(colorNode(material.albedo, kInputX, rowY), 0);
    }
    rowY += kRowHeight;

    if (material.useMetallicTexture && !material.metallicTexturePath.empty()) {
        mapTimes(NodeType::MetallicTextureSample, material.metallicTexturePath, material.metallicChannel,
                 material.metallic, 1);
    } else {
        link(scalarNode(material.metallic, kInputX, rowY), 1);
        rowY += kRowHeight;
    }

    link(scalarNode(material.roughness, kInputX, rowY), 2);
    rowY += kRowHeight;
    if (material.useRoughnessTexture && !material.roughnessTexturePath.empty()) {
        link(sample(NodeType::RoughnessTextureSample, material.roughnessTexturePath, true, material.roughnessChannel,
                    rowY), 5);
        rowY += kRowHeight;
    }

    if (material.emissive.x != 0.0f || material.emissive.y != 0.0f || material.emissive.z != 0.0f) {
        link(colorNode(material.emissive, kInputX, rowY), 3);
        rowY += kRowHeight;
    }

    if (material.useNormalTexture && !material.normalTexturePath.empty()) {
        link(sample(NodeType::NormalTextureSample, material.normalTexturePath, false, 0, rowY), 4);
        rowY += kRowHeight;
    }

    if (material.useAoTexture && !material.aoTexturePath.empty()) {
        mapTimes(NodeType::AoTextureSample, material.aoTexturePath, material.aoChannel, material.ao, 6);
    } else if (material.ao != defaults.ao) {
        link(scalarNode(material.ao, kInputX, rowY), 6);
        rowY += kRowHeight;
    }

    link(scalarNode(material.specular, kInputX, rowY), 7);
    rowY += kRowHeight;
    link(scalarNode(material.opacity, kInputX, rowY), 8);
    rowY += kRowHeight;
    if (material.opacityMask != defaults.opacityMask || material.blendMode == MaterialBlendMode::Masked) {
        link(scalarNode(material.opacityMask, kInputX, rowY), 9);
        rowY += kRowHeight;
    }
    if (material.refraction != defaults.refraction) {
        link(scalarNode(material.refraction, kInputX, rowY), 10);
        rowY += kRowHeight;
    }

    if (Node* output = graph.FindNode(outputId)) {
        place(*output, 480.0f, std::max(0.0f, rowY * 0.5f - 200.0f));
    }
    graph.UpdateNextIDs();
}

} // namespace MaterialEditor

#include "MaterialGraph.h"
#include "MaterialNodeDefinitions.h"

#include <unordered_map>
#include <unordered_set>

namespace MaterialEditor {
namespace {

void ApplyNodeDefaults(Node& node) {
    switch (node.type) {
    case NodeType::ConstantFloat:
    case NodeType::FloatParameter:
    case NodeType::BoolParameter:
    case NodeType::StaticSwitchParameter:
        node.scalar = 0.5f;
        break;
    case NodeType::ConstantVec3:
    case NodeType::ColorParameter:
        node.color = Float3{1.0f, 1.0f, 1.0f};
        break;
    case NodeType::Clamp:
        node.scalar = 1.0f;
        break;
    case NodeType::Compare:
        node.operation = ">";
        break;
    case NodeType::Transform:
        node.sourceSpace = "World";
        node.targetSpace = "Local";
        break;
    case NodeType::TextureParameter:
        node.parameterName = "Texture";
        break;
    case NodeType::Vector2Parameter:
        node.parameterName = "Vector2";
        break;
    default:
        break;
    }
}

} // namespace

Graph::Graph()
    : m_NextNodeID(1)
    , m_NextPinID(1)
    , m_NextLinkID(1) {}

Node& Graph::CreateNode(NodeType type, std::string displayName) {
    return AddNode(m_NextNodeID++, type, std::move(displayName), {});
}

Node* Graph::CreateNodeOfType(std::string_view typeName) {
    NodeType type = NodeType::Unknown;
    if (TryNodeTypeName(typeName, type) && type != NodeType::Unknown && type != NodeType::Custom) {
        return &CreateNode(type);
    }
    if (FindCustomNode(typeName)) {
        return &AddNode(m_NextNodeID++, NodeType::Custom, {}, std::string(typeName));
    }
    return nullptr;
}

Node& Graph::AddNode(NodeID id, NodeType type, std::string displayName, std::string customType) {
    Node node;
    node.id = id;
    node.type = type;
    node.serializedType = type == NodeType::Unknown ? "Unknown" : type == NodeType::Custom ? std::move(customType) : "";
    node.displayName = displayName.empty() ? std::string(GetNodeDefinition(node).displayName) : std::move(displayName);
    ApplyNodeDefaults(node);
    m_Nodes.push_back(std::move(node));
    Node& stored = m_Nodes.back();
    AttachDefaultPins(stored);
    return stored;
}

bool Graph::RemoveNode(NodeID id) {
    auto nodeIt = std::find_if(m_Nodes.begin(), m_Nodes.end(), [id](const Node& n) { return n.id == id; });
    if (nodeIt == m_Nodes.end()) {
        return false;
    }

    for (PinID pinID : nodeIt->inputs) {
        RemoveLinksForPin(pinID);
    }
    for (PinID pinID : nodeIt->outputs) {
        RemoveLinksForPin(pinID);
    }

    m_Pins.erase(std::remove_if(m_Pins.begin(), m_Pins.end(), [id](const Pin& p) { return p.node == id; }), m_Pins.end());
    m_Nodes.erase(nodeIt);
    return true;
}

Pin* Graph::FindPin(PinID id) {
    auto it = std::find_if(m_Pins.begin(), m_Pins.end(), [id](const Pin& p) { return p.id == id; });
    return it != m_Pins.end() ? &(*it) : nullptr;
}

const Pin* Graph::FindPin(PinID id) const {
    auto it = std::find_if(m_Pins.begin(), m_Pins.end(), [id](const Pin& p) { return p.id == id; });
    return it != m_Pins.end() ? &(*it) : nullptr;
}

Node* Graph::FindNode(NodeID id) {
    auto it = std::find_if(m_Nodes.begin(), m_Nodes.end(), [id](const Node& n) { return n.id == id; });
    return it != m_Nodes.end() ? &(*it) : nullptr;
}

const Node* Graph::FindNode(NodeID id) const {
    auto it = std::find_if(m_Nodes.begin(), m_Nodes.end(), [id](const Node& n) { return n.id == id; });
    return it != m_Nodes.end() ? &(*it) : nullptr;
}

Link* Graph::FindLink(LinkID id) {
    auto it = std::find_if(m_Links.begin(), m_Links.end(), [id](const Link& l) { return l.id == id; });
    return it != m_Links.end() ? &(*it) : nullptr;
}

const Link* Graph::FindLink(LinkID id) const {
    auto it = std::find_if(m_Links.begin(), m_Links.end(), [id](const Link& l) { return l.id == id; });
    return it != m_Links.end() ? &(*it) : nullptr;
}

Link* Graph::CreateLink(PinID from, PinID to) {
    Pin* startPin = FindPin(from);
    Pin* endPin = FindPin(to);
    if (!startPin || !endPin) {
        return nullptr;
    }
    if (startPin->kind != PinKind::Output || endPin->kind != PinKind::Input) {
        return nullptr;
    }
    if (!ArePinTypesCompatible(startPin->valueType, endPin->valueType)) {
        return nullptr;
    }

    for (const Link& link : m_Links) {
        if (link.startPin == from && link.endPin == to) {
            return nullptr;
        }
    }

    m_Links.erase(std::remove_if(m_Links.begin(), m_Links.end(), [to](const Link& link) { return link.endPin == to; }), m_Links.end());

    Link link;
    link.id = m_NextLinkID++;
    link.startPin = from;
    link.endPin = to;
    m_Links.push_back(link);
    return &m_Links.back();
}

bool Graph::CanConnect(PinID from, PinID to) const {
    const Pin* startPin = FindPin(from);
    const Pin* endPin = FindPin(to);
    if (!startPin || !endPin) {
        return false;
    }
    if (startPin->kind != PinKind::Output || endPin->kind != PinKind::Input) {
        return false;
    }
    return ArePinTypesCompatible(startPin->valueType, endPin->valueType);
}

bool Graph::RemoveLink(LinkID id) {
    auto it = std::find_if(m_Links.begin(), m_Links.end(), [id](const Link& l) { return l.id == id; });
    if (it == m_Links.end()) {
        return false;
    }
    m_Links.erase(it);
    return true;
}

PinID Graph::FindInputSource(PinID inputPin) const {
    auto it = std::find_if(m_Links.begin(), m_Links.end(), [inputPin](const Link& link) {
        return link.endPin == inputPin;
    });
    return it != m_Links.end() ? it->startPin : 0;
}

void Graph::Clear() {
    m_Nodes.clear();
    m_Pins.clear();
    m_Links.clear();
    m_NextNodeID = 1;
    m_NextPinID = 1;
    m_NextLinkID = 1;
    m_LegacyMode = false;
    m_GraphEditingEnabled = true;
    m_HasSourceGraph = false;
    m_ApplyGraphRepairsOnSave = false;
    m_CleanOrphansOnSave = false;
    m_LoadWarnings.clear();
    m_GraphUnknownFields = nlohmann::json::object();
    ClearOriginalRootJson();
}

void Graph::AttachDefaultPins(Node& node) {
    node.inputs.clear();
    node.outputs.clear();

    const NodeDefinition& definition = GetNodeDefinition(node);
    for (const PinDefinition& pin : definition.inputs) {
        AddPin(node, PinKind::Input, pin.valueType, std::string(pin.name));
    }
    for (const PinDefinition& pin : definition.outputs) {
        AddPin(node, PinKind::Output, pin.valueType, std::string(pin.name));
    }
}

Pin& Graph::AddPin(Node& owner, PinKind kind, ValueType valueType, std::string name) {
    Pin pin;
    pin.id = m_NextPinID++;
    pin.node = owner.id;
    pin.name = std::move(name);
    pin.kind = kind;
    pin.valueType = valueType;
    m_Pins.push_back(std::move(pin));
    Pin& stored = m_Pins.back();
    if (kind == PinKind::Input) {
        owner.inputs.push_back(stored.id);
    } else {
        owner.outputs.push_back(stored.id);
    }
    return stored;
}

void Graph::RemoveLinksForPin(PinID id) {
    m_Links.erase(std::remove_if(m_Links.begin(), m_Links.end(), [id](const Link& link) {
        return link.startPin == id || link.endPin == id;
    }), m_Links.end());
}

Node& Graph::CreateNodeWithID(NodeID id, NodeType type, std::string displayName, std::string customType) {
    return AddNode(id, type, std::move(displayName), std::move(customType));
}

void Graph::SetPinIDsForNode(NodeID nodeId, const std::vector<PinID>& inputPinIds, const std::vector<PinID>& outputPinIds) {
    Node* node = FindNode(nodeId);
    if (!node) return;

    if (node->type == NodeType::Unknown) {
        for (PinID pinId : node->inputs) {
            m_Pins.erase(std::remove_if(m_Pins.begin(), m_Pins.end(), [pinId](const Pin& pin) {
                return pin.id == pinId;
            }), m_Pins.end());
        }
        for (PinID pinId : node->outputs) {
            m_Pins.erase(std::remove_if(m_Pins.begin(), m_Pins.end(), [pinId](const Pin& pin) {
                return pin.id == pinId;
            }), m_Pins.end());
        }
        node->inputs.clear();
        node->outputs.clear();

        for (size_t i = 0; i < inputPinIds.size(); ++i) {
            Pin pin;
            pin.id = inputPinIds[i];
            pin.node = nodeId;
            pin.kind = PinKind::Input;
            pin.valueType = ValueType::Float1;
            pin.name = "In " + std::to_string(static_cast<int>(i) + 1);
            m_Pins.push_back(std::move(pin));
            node->inputs.push_back(inputPinIds[i]);
        }
        for (size_t i = 0; i < outputPinIds.size(); ++i) {
            Pin pin;
            pin.id = outputPinIds[i];
            pin.node = nodeId;
            pin.kind = PinKind::Output;
            pin.valueType = ValueType::Float1;
            pin.name = "Out " + std::to_string(static_cast<int>(i) + 1);
            m_Pins.push_back(std::move(pin));
            node->outputs.push_back(outputPinIds[i]);
        }
        return;
    }

    // Build a mapping from old (auto-allocated) IDs to new (serialized) IDs.
    // We must collect all mappings first before modifying any IDs to avoid
    // mid-loop collisions where FindPin returns the wrong pin.
    std::unordered_map<PinID, PinID> idRemapping;

    for (size_t i = 0; i < inputPinIds.size() && i < node->inputs.size(); ++i) {
        idRemapping[node->inputs[i]] = inputPinIds[i];
    }
    for (size_t i = inputPinIds.size(); i < node->inputs.size(); ++i) {
        idRemapping[node->inputs[i]] = m_NextPinID++;
    }
    for (size_t i = 0; i < outputPinIds.size() && i < node->outputs.size(); ++i) {
        idRemapping[node->outputs[i]] = outputPinIds[i];
    }
    for (size_t i = outputPinIds.size(); i < node->outputs.size(); ++i) {
        idRemapping[node->outputs[i]] = m_NextPinID++;
    }

    // Apply remapping to pins belonging to this node only.
    // Using pin.node check avoids incorrectly modifying pins from other nodes
    // that may have already been remapped to IDs matching our old IDs.
    for (Pin& pin : m_Pins) {
        if (pin.node == nodeId) {
            auto it = idRemapping.find(pin.id);
            if (it != idRemapping.end()) {
                pin.id = it->second;
            }
        }
    }

    // Update node's input/output ID vectors
    for (size_t i = 0; i < node->inputs.size(); ++i) {
        auto it = idRemapping.find(node->inputs[i]);
        if (it != idRemapping.end()) {
            node->inputs[i] = it->second;
        }
    }
    for (size_t i = 0; i < node->outputs.size(); ++i) {
        auto it = idRemapping.find(node->outputs[i]);
        if (it != idRemapping.end()) {
            node->outputs[i] = it->second;
        }
    }
}

Link* Graph::CreateLinkWithID(LinkID id, PinID from, PinID to) {
    Pin* startPin = FindPin(from);
    Pin* endPin = FindPin(to);
    const PinID originalFrom = from;
    const PinID originalTo = to;

    bool orphan = (startPin == nullptr || endPin == nullptr);
    bool repaired = false;

    if (!orphan && startPin->kind == PinKind::Input && endPin->kind == PinKind::Output) {
        std::swap(from, to);
        std::swap(startPin, endPin);
        repaired = true;
    }

    if (!orphan) {
        if (startPin->kind != PinKind::Output || endPin->kind != PinKind::Input) {
            orphan = true;
        } else if (!ArePinTypesCompatible(startPin->valueType, endPin->valueType)) {
            orphan = true;
        }
    }

    if (!orphan) {
        // Remove any existing link to this input
        m_Links.erase(std::remove_if(m_Links.begin(), m_Links.end(), [to](const Link& link) { return link.endPin == to; }), m_Links.end());
    }

    Link link;
    link.id = id;
    link.startPin = from;
    link.endPin = to;
    link.orphan = orphan;
    link.directionRepairedInMemory = repaired;
    link.originalStartPin = originalFrom;
    link.originalEndPin = originalTo;
    m_Links.push_back(link);
    return &m_Links.back();
}

void Graph::UpdateNextIDs() {
    m_NextNodeID = 1;
    m_NextPinID = 1;
    m_NextLinkID = 1;
    
    for (const Node& node : m_Nodes) {
        if (node.id >= m_NextNodeID) {
            m_NextNodeID = node.id + 1;
        }
    }
    
    for (const Pin& pin : m_Pins) {
        if (pin.id >= m_NextPinID) {
            m_NextPinID = pin.id + 1;
        }
    }
    
    for (const Link& link : m_Links) {
        if (link.id >= m_NextLinkID) {
            m_NextLinkID = link.id + 1;
        }
    }
}

NodeID Graph::AllocateNodeID() {
    return m_NextNodeID++;
}

PinID Graph::AllocatePinID() {
    return m_NextPinID++;
}

LinkID Graph::AllocateLinkID() {
    return m_NextLinkID++;
}


namespace {

using json = nlohmann::json;

void ParseFloat3(const json& value, Float3& out) {
    if (!value.is_array() || value.size() < 3) {
        return;
    }
    if (value[0].is_number()) out.x = value[0].get<float>();
    if (value[1].is_number()) out.y = value[1].get<float>();
    if (value[2].is_number()) out.z = value[2].get<float>();
}

json ExtractUnknownObjectKeys(const json& objectValue, const std::unordered_set<std::string>& knownKeys) {
    json unknown = json::object();
    if (!objectValue.is_object()) {
        return unknown;
    }
    for (auto it = objectValue.begin(); it != objectValue.end(); ++it) {
        if (knownKeys.find(it.key()) == knownKeys.end()) {
            unknown[it.key()] = it.value();
        }
    }
    return unknown;
}

} // namespace

bool ParseMaterialGraph(const nlohmann::json& graphObject, Graph& graph, std::vector<std::string>& warnings) {
    static const std::unordered_set<std::string> graphKeys = {"nodes", "links"};
    graph.SetGraphUnknownFields(ExtractUnknownObjectKeys(graphObject, graphKeys));

    bool graphValid = true;

    int nextNodeId = 1;
    int nextLinkId = 1;

    if (graphObject.contains("nodes") && graphObject["nodes"].is_array()) {
        for (const json& nodeVal : graphObject["nodes"]) {
            if (!nodeVal.is_object()) {
                graphValid = false;
                warnings.emplace_back("Skipped non-object node entry.");
                continue;
            }

            NodeID nodeId = nextNodeId++;
            if (nodeVal.contains("id") && nodeVal["id"].is_number_integer()) {
                nodeId = nodeVal["id"].get<NodeID>();
                nextNodeId = std::max(nextNodeId, static_cast<int>(nodeId) + 1);
            }

            std::string typeString = "MaterialOutput";
            if (nodeVal.contains("type") && nodeVal["type"].is_string()) {
                typeString = nodeVal["type"].get<std::string>();
            }

            NodeType nodeType = NodeType::MaterialOutput;
            bool recognized = TryNodeTypeName(typeString, nodeType);
            if (!recognized && FindCustomNode(typeString)) {
                nodeType = NodeType::Custom;
                recognized = true;
            }
            if (!recognized) {
                nodeType = NodeType::Unknown;
                warnings.emplace_back("Encountered unknown node type: " + typeString +
                                      " (a plugin node whose plugin is not loaded is kept as it is)");
            }

            std::string displayName = recognized ? "" : typeString;
            if (nodeVal.contains("displayName") && nodeVal["displayName"].is_string()) {
                displayName = nodeVal["displayName"].get<std::string>();
            }

            Node& node = graph.CreateNodeWithID(nodeId, nodeType, displayName, typeString);
            node.serializedType = typeString;

            if (nodeVal.contains("scalar") && nodeVal["scalar"].is_number()) node.scalar = nodeVal["scalar"].get<float>();
            if (nodeVal.contains("color")) ParseFloat3(nodeVal["color"], node.color);
            if (nodeVal.contains("resourcePath") && nodeVal["resourcePath"].is_string()) node.resourcePath = nodeVal["resourcePath"].get<std::string>();
            if (nodeVal.contains("worldAlignedScale") && nodeVal["worldAlignedScale"].is_number()) node.worldAlignedScale = nodeVal["worldAlignedScale"].get<float>();
            if (nodeVal.contains("parameterName") && nodeVal["parameterName"].is_string()) node.parameterName = nodeVal["parameterName"].get<std::string>();
            if (nodeVal.contains("operation") && nodeVal["operation"].is_string()) node.operation = nodeVal["operation"].get<std::string>();
            if (nodeVal.contains("sourceSpace") && nodeVal["sourceSpace"].is_string()) node.sourceSpace = nodeVal["sourceSpace"].get<std::string>();
            if (nodeVal.contains("targetSpace") && nodeVal["targetSpace"].is_string()) node.targetSpace = nodeVal["targetSpace"].get<std::string>();
            if (nodeVal.contains("boolValue") && nodeVal["boolValue"].is_boolean()) node.boolValue = nodeVal["boolValue"].get<bool>();
            if (nodeVal.contains("maskR") && nodeVal["maskR"].is_boolean()) node.maskR = nodeVal["maskR"].get<bool>();
            if (nodeVal.contains("maskG") && nodeVal["maskG"].is_boolean()) node.maskG = nodeVal["maskG"].get<bool>();
            if (nodeVal.contains("maskB") && nodeVal["maskB"].is_boolean()) node.maskB = nodeVal["maskB"].get<bool>();
            if (nodeVal.contains("maskA") && nodeVal["maskA"].is_boolean()) node.maskA = nodeVal["maskA"].get<bool>();
            if (nodeVal.contains("posX") && nodeVal["posX"].is_number()) node.posX = nodeVal["posX"].get<float>();
            if (nodeVal.contains("posY") && nodeVal["posY"].is_number()) node.posY = nodeVal["posY"].get<float>();

            std::vector<PinID> inputPins;
            std::vector<PinID> outputPins;
            if (nodeVal.contains("inputPins") && nodeVal["inputPins"].is_array()) {
                for (const auto& pin : nodeVal["inputPins"]) {
                    if (pin.is_number_integer()) {
                        inputPins.push_back(pin.get<PinID>());
                    }
                }
            }
            if (nodeVal.contains("outputPins") && nodeVal["outputPins"].is_array()) {
                for (const auto& pin : nodeVal["outputPins"]) {
                    if (pin.is_number_integer()) {
                        outputPins.push_back(pin.get<PinID>());
                    }
                }
            }
            if (!inputPins.empty() || !outputPins.empty()) {
                graph.SetPinIDsForNode(node.id, inputPins, outputPins);
            }

            static const std::unordered_set<std::string> nodeKeys = {
                "id", "type", "displayName", "parameterName", "operation", "sourceSpace", "targetSpace",
                "scalar", "color", "resourcePath", "worldAlignedScale", "boolValue",
                "maskR", "maskG", "maskB", "maskA", "posX", "posY", "inputPins", "outputPins"
            };
            node.unknownFields = ExtractUnknownObjectKeys(nodeVal, nodeKeys);
        }
    } else {
        graphValid = false;
        warnings.emplace_back("Graph has no valid nodes array.");
    }

    graph.UpdateNextIDs();

    if (graphObject.contains("links") && graphObject["links"].is_array()) {
        for (const json& linkVal : graphObject["links"]) {
            if (!linkVal.is_object()) {
                graphValid = false;
                warnings.emplace_back("Skipped non-object link entry.");
                continue;
            }

            LinkID linkId = nextLinkId++;
            if (linkVal.contains("id") && linkVal["id"].is_number_integer()) {
                linkId = linkVal["id"].get<LinkID>();
                nextLinkId = std::max(nextLinkId, static_cast<int>(linkId) + 1);
            }

            if (!linkVal.contains("startPin") || !linkVal["startPin"].is_number_integer() ||
                !linkVal.contains("endPin") || !linkVal["endPin"].is_number_integer()) {
                graphValid = false;
                warnings.emplace_back("Skipped link with invalid startPin/endPin.");
                continue;
            }

            PinID startPin = linkVal["startPin"].get<PinID>();
            PinID endPin = linkVal["endPin"].get<PinID>();

            Link* link = graph.CreateLinkWithID(linkId, startPin, endPin);
            if (!link) {
                warnings.emplace_back("Skipped duplicate link id=" + std::to_string(static_cast<int>(linkId)));
                continue;
            }

            static const std::unordered_set<std::string> linkKeys = {"id", "startPin", "endPin"};
            link->unknownFields = ExtractUnknownObjectKeys(linkVal, linkKeys);

            if (link->orphan) {
                warnings.emplace_back("Orphan link id=" + std::to_string(static_cast<int>(link->id)));
            }
            if (link->directionRepairedInMemory) {
                warnings.emplace_back("Repaired swapped link direction in-memory for id=" + std::to_string(static_cast<int>(link->id)));
            }
        }
    } else {
        graphValid = false;
        warnings.emplace_back("Graph has no valid links array.");
    }

    graph.UpdateNextIDs();

    bool hasOutput = false;
    for (const Node& node : graph.GetNodes()) {
        if (node.type == NodeType::MaterialOutput) {
            hasOutput = true;
            break;
        }
    }

    if (!hasOutput) {
        graphValid = false;
        warnings.emplace_back("Graph is missing a MaterialOutput node.");
    }

    return graphValid;
}

} // namespace MaterialEditor

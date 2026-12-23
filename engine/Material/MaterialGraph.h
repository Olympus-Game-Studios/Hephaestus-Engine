#pragma once

#include <algorithm>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace MaterialEditor {

using NodeID = int32_t;
using PinID = int32_t;
using LinkID = int32_t;

enum class ValueType {
    Float1,
    Float2,
    Float3,
    Float4,
    Sampler2D
};

enum class PinKind {
    Input,
    Output
};

enum class NodeType {
    MaterialOutput,
    ConstantFloat,
    ConstantVec3,
    ColorParameter,
    FloatParameter,
    TextureParameter,
    BoolParameter,
    Vector2Parameter,
    StaticSwitchParameter,
    AlbedoTextureSample,
    NormalTextureSample,
    RoughnessTextureSample,
    MetallicTextureSample,
    AoTextureSample,
    WorldAlignedTexture,
    TextureSample,
    TextureObject,
    TextureSampleFromObject,
    TextureTilingOffset,
    TriplanarTexture,
    NormalUnpack,
    Add,
    Subtract,
    Multiply,
    Divide,
    Clamp,
    Saturate,
    Power,
    Abs,
    Min,
    Max,
    OneMinus,
    DotProduct,
    CrossProduct,
    Normalize,
    Length,
    Lerp,
    ComponentMask,
    AppendVector,
    BreakVector,
    Transform,
    TexCoord,
    If,
    Step,
    SmoothStep,
    Compare,
    Overlay,
    Screen,
    HeightBlend,
    Custom,  ///< a node a plugin registered (MaterialNodeDefinitions.h:RegisterCustomNode); serializedType names it
    Unknown
};

struct Float3 {
    float x = 1.0f;
    float y = 1.0f;
    float z = 1.0f;
};

struct Pin {
    PinID id = 0;
    NodeID node = 0;
    std::string name;
    PinKind kind = PinKind::Input;
    ValueType valueType = ValueType::Float1;
};

struct Node {
    NodeID id = 0;
    NodeType type = NodeType::MaterialOutput;
    std::string serializedType;
    std::string displayName;
    std::string parameterName;
    std::string operation;
    std::string sourceSpace;
    std::string targetSpace;
    float scalar = 0.0f;
    Float3 color;
    std::string resourcePath;
    float worldAlignedScale = 1.0f;  // Scale for world-aligned textures (units per texture repeat)
    bool boolValue = false;
    bool maskR = true;
    bool maskG = true;
    bool maskB = true;
    bool maskA = false;
    std::vector<PinID> inputs;
    std::vector<PinID> outputs;
    
    // Position in editor (for serialization)
    float posX = 0.0f;
    float posY = 0.0f;

    // Legacy compatibility payload to preserve unknown keys on save
    nlohmann::json unknownFields = nlohmann::json::object();
};

struct Link {
    LinkID id = 0;
    PinID startPin = 0;
    PinID endPin = 0;
    bool orphan = false;
    bool directionRepairedInMemory = false;
    PinID originalStartPin = 0;
    PinID originalEndPin = 0;

    // Legacy compatibility payload to preserve unknown keys on save
    nlohmann::json unknownFields = nlohmann::json::object();
};

class Graph {
public:
    Graph();

    Node& CreateNode(NodeType type, std::string displayName = {});
    /// A core node by its type name, or a plugin node; null when no such node type is known.
    Node* CreateNodeOfType(std::string_view typeName);
    bool RemoveNode(NodeID id);

    Pin* FindPin(PinID id);
    const Pin* FindPin(PinID id) const;
    Node* FindNode(NodeID id);
    const Node* FindNode(NodeID id) const;
    Link* FindLink(LinkID id);
    const Link* FindLink(LinkID id) const;

    Link* CreateLink(PinID from, PinID to);
    bool CanConnect(PinID from, PinID to) const;
    bool RemoveLink(LinkID id);
    PinID FindInputSource(PinID inputPin) const;

    void Clear();

    const std::vector<Node>& GetNodes() const { return m_Nodes; }
    const std::vector<Link>& GetLinks() const { return m_Links; }
    const std::vector<Pin>& GetPins() const { return m_Pins; }

    // Serialization support - creates nodes/links with specific IDs for loading saved graphs
    Node& CreateNodeWithID(NodeID id, NodeType type, std::string displayName = {}, std::string customType = {});
    void SetPinIDsForNode(NodeID nodeId, const std::vector<PinID>& inputPinIds, const std::vector<PinID>& outputPinIds);
    Link* CreateLinkWithID(LinkID id, PinID from, PinID to);
    void UpdateNextIDs(); // Call after loading to ensure new IDs don't conflict
    NodeID AllocateNodeID();
    PinID AllocatePinID();
    LinkID AllocateLinkID();

    void SetLegacyMode(bool enabled) { m_LegacyMode = enabled; }
    bool IsLegacyMode() const { return m_LegacyMode; }
    void SetGraphEditingEnabled(bool enabled) { m_GraphEditingEnabled = enabled; }
    bool IsGraphEditingEnabled() const { return m_GraphEditingEnabled; }
    void SetHasSourceGraph(bool hasGraph) { m_HasSourceGraph = hasGraph; }
    bool HasSourceGraph() const { return m_HasSourceGraph; }

    void SetOriginalRootJson(nlohmann::json value) { m_OriginalRootJson = std::move(value); m_HasOriginalRootJson = true; }
    const nlohmann::json& GetOriginalRootJson() const { return m_OriginalRootJson; }
    bool HasOriginalRootJson() const { return m_HasOriginalRootJson; }
    void ClearOriginalRootJson() { m_OriginalRootJson = nlohmann::json::object(); m_HasOriginalRootJson = false; }

    void SetGraphUnknownFields(nlohmann::json value) { m_GraphUnknownFields = std::move(value); }
    const nlohmann::json& GetGraphUnknownFields() const { return m_GraphUnknownFields; }

    void SetLoadWarnings(std::vector<std::string> warnings) { m_LoadWarnings = std::move(warnings); }
    const std::vector<std::string>& GetLoadWarnings() const { return m_LoadWarnings; }

    void SetApplyGraphRepairsOnSave(bool enabled) { m_ApplyGraphRepairsOnSave = enabled; }
    bool ShouldApplyGraphRepairsOnSave() const { return m_ApplyGraphRepairsOnSave; }
    void SetCleanOrphansOnSave(bool enabled) { m_CleanOrphansOnSave = enabled; }
    bool ShouldCleanOrphansOnSave() const { return m_CleanOrphansOnSave; }

private:
    Node& AddNode(NodeID id, NodeType type, std::string displayName, std::string customType);
    void AttachDefaultPins(Node& node);
    Pin& AddPin(Node& owner, PinKind kind, ValueType valueType, std::string name);
    void RemoveLinksForPin(PinID id);

    NodeID m_NextNodeID;
    PinID m_NextPinID;
    LinkID m_NextLinkID;
    std::vector<Node> m_Nodes;
    std::vector<Pin> m_Pins;
    std::vector<Link> m_Links;

    bool m_LegacyMode = false;
    bool m_GraphEditingEnabled = true;
    bool m_HasSourceGraph = false;
    bool m_HasOriginalRootJson = false;
    bool m_ApplyGraphRepairsOnSave = false;
    bool m_CleanOrphansOnSave = false;
    nlohmann::json m_OriginalRootJson = nlohmann::json::object();
    nlohmann::json m_GraphUnknownFields = nlohmann::json::object();
    std::vector<std::string> m_LoadWarnings;
};

/// Reads a serialized graph (a .hematerial "graph" object) into graph, which should be empty. Nodes, pins and links
/// keep their ids; unknown keys are kept for resave; a plugin node whose plugin is not registered becomes
/// NodeType::Unknown. False when the graph is unusable (no node or link array, malformed entries, no MaterialOutput);
/// warnings say why. Used by the editor's loader and by runtime and packaging consumers alike.
bool ParseMaterialGraph(const nlohmann::json& graphObject, Graph& graph, std::vector<std::string>& warnings);

} // namespace MaterialEditor

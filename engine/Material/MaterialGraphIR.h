#pragma once

#include "MaterialGraph.h"
#include "MaterialNodeDefinitions.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace MaterialEditor {

// Renderer-independent intermediate representation of a material graph (docs/universal-rendering/
// UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md). The authored graph (MaterialGraph.h, saved in .hematerial) is the
// universal graph representation; LowerMaterialGraph validates it into typed operations in dependency order, and a
// renderer's graph compiler (MaterialShaderGenerator.h for Standard) turns those into its own shader program. Nothing
// here names a renderer resource: no shader text, bindings, descriptor layouts or pipelines.

/// How far an operation's meaning carries beyond the Standard renderer.
enum class GraphPortability : uint8_t {
    Portable,                 ///< defined by the semantic contract alone
    PortableWithRequirements, ///< portable to renderers that provide its GraphRequirement inputs
    RendererSpecific,         ///< meaningful to one renderer only (a plugin node's GLSL)
    Unsupported,              ///< incomplete: no compiler honours it as authored
};

/// What evaluating a graph needs from the renderer, beyond constants and textures.
enum class GraphRequirement : uint32_t {
    MeshUv0 = 1u << 0,
    VertexColor = 1u << 1,      ///< Base Color is multiplied by the mesh's vertex colour
    WorldPosition = 1u << 2,
    GeometricNormal = 1u << 3,  ///< the interpolated surface normal before any normal map
    TextureFootprint = 1u << 4, ///< filtered (mip-mapped) sampling; Standard derives it from screen-space derivatives
    TangentFrame = 1u << 5,     ///< UV-aligned tangent frame for Normal Map; Standard builds it from screen derivatives
    ViewVector = 1u << 6,       ///< camera position or view direction
    Time = 1u << 7,
    ObjectPosition = 1u << 8,
    ScreenPosition = 1u << 9,   ///< pixel coordinates: raster renderers only
};
constexpr uint32_t operator|(GraphRequirement a, GraphRequirement b) { return uint32_t(a) | uint32_t(b); }
constexpr uint32_t operator|(uint32_t a, GraphRequirement b) { return a | uint32_t(b); }

enum class GraphOp : uint8_t {
    Constant,       ///< constant[0..components)
    Parameter,      ///< parameters[index]; its value is in constant
    Texture,        ///< textures[index] (type Sampler2D)
    MaterialUv,     ///< the material's base texture coordinates (mesh UV0 in a graph)
    MeshUv0,
    WorldAlignedUv, ///< constant[0]: scale; planar world-space mapping from world position and geometric normal
    Convert,        ///< args[0] to type: a scalar broadcasts, extra components drop, missing ones are 0 (w: 1)
    Swizzle,        ///< components of args[0] named by swizzle (rgba)
    Sample,         ///< texture args[0] at uv args[1]: Float4
    Add, Subtract, Multiply, Divide, ///< component-wise on operands of the result type
    Min, Max, Clamp, Saturate, Power, Abs, OneMinus,
    Dot, Cross, Normalize, Length,
    Lerp,           ///< args[0] + (args[1] - args[0]) * args[2]
    Append,         ///< vec2(args[0], args[1])
    NormalUnpack,   ///< normalize(args[0] * 2 - 1)
    MultiplyAdd,    ///< args[0] * args[1] + args[2]
    Select,         ///< args[0] > args[1] ? args[2] : args[3]
    Step, SmoothStep,
    Greater, Less, ApproxEqual, ///< 1 or 0; ApproxEqual within 0.0001
    Overlay, Screen, HeightBlend,
    Extension,      ///< extensions[index]; args: its inputs, -1 for the extension's own default
};

/// One typed value. Operands always come earlier in MaterialGraphIR::values.
struct GraphValue {
    GraphOp op = GraphOp::Constant;
    ValueType type = ValueType::Float1;
    std::vector<int32_t> args;
    std::array<float, 4> constant{};
    uint32_t index = 0;
    std::string swizzle;
    NodeID node = 0;    ///< the authored node it came from: diagnostics only, not part of what it computes
    int32_t alpha = -1; ///< the Sample whose alpha is this colour's coverage (read by Base Color), or -1
};

/// A named parameter the graph reads, referenced by its node's stable id. Standard bakes the value into the program.
struct GraphParameter {
    NodeID node = 0;
    std::string name;
    NodeType kind = NodeType::FloatParameter;
    std::array<float, 4> value{}; ///< numbers; StaticSwitch and Bool: 1 or 0
    int32_t texture = -1;         ///< TextureParameter: index in MaterialGraphIR::textures
};

struct GraphTextureRef {
    std::string path; ///< as authored
    bool linear = false; ///< data, sampled without sRGB decoding; otherwise colour
};

/// A plugin node: renderer-specific, carried with everything its plugin declared so no compiler loses it.
struct GraphExtension {
    CustomNodeDefinition definition;
    uint32_t output = 0;
};

/// A problem with one authored node (node 0: the graph as a whole).
struct GraphDiagnostic {
    NodeID node = 0;
    std::string message;
    std::string suggestion; ///< what the author can change to resolve it; may be empty
};

/// An authored node the outputs reach, with what lowering that node needed itself (its inputs' needs are theirs).
struct GraphNodeUse {
    NodeID node = 0;
    NodeType type = NodeType::MaterialOutput;
    std::string typeName;      ///< NodeTypeName, or the plugin type of a Custom or Unknown node
    GraphPortability portability = GraphPortability::Portable;
    uint32_t requirements = 0; ///< GraphRequirement bits
};

/// MaterialOutput pins, in pin order.
enum class SurfaceOutput : uint8_t {
    BaseColor, Metallic, Roughness, Emissive, NormalMap, RoughnessMap, AoMap, Specular, Opacity, OpacityClip,
    Refraction, Count
};

struct MaterialGraphIR {
    std::vector<GraphValue> values; ///< dependency order: only what a connected output reaches
    std::array<int32_t, size_t(SurfaceOutput::Count)> outputs; ///< value of each output's type, or -1: unconnected
    std::vector<GraphParameter> parameters; ///< in first-use order
    std::vector<GraphTextureRef> textures;  ///< distinct (path, linear), in first-use order
    std::vector<GraphExtension> extensions;
    std::vector<GraphNodeUse> nodes;        ///< every node reached (the Material Output included), first-reach order
    uint32_t requirements = 0;              ///< GraphRequirement bits: the union of nodes' requirements
    GraphPortability portability = GraphPortability::Portable; ///< the least portable operation reached
    bool ok = true;
    std::vector<GraphDiagnostic> errors;   ///< why it cannot be compiled (ok false)
    std::vector<GraphDiagnostic> warnings; ///< authored data no compiler honours as authored (kept, documented behaviour)

    MaterialGraphIR() { outputs.fill(-1); }
};

/// The authored graph to IR. Values come from the first MaterialOutput's pins in pin order, each operand before the
/// operation using it, so the result depends only on the graph's topology and values, never on node ids or the
/// order nodes were created in. Deterministic.
MaterialGraphIR LowerMaterialGraph(const Graph& graph);

/// Classification of a node type (Custom: renderer-specific; Unknown: unsupported).
GraphPortability NodePortability(NodeType type);
const char* GraphPortabilityName(GraphPortability portability);

/// Deterministic text of everything the IR computes (not node ids): for tests and diagnostics.
std::string DescribeMaterialGraphIR(const MaterialGraphIR& ir);

} // namespace MaterialEditor

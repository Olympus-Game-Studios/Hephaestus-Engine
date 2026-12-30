#include "MaterialGraphIR.h"

#include <algorithm>
#include <charconv>
#include <unordered_map>
#include <unordered_set>

namespace MaterialEditor {
namespace {

constexpr ValueType kOutputTypes[] = {
    ValueType::Float3, ValueType::Float1, ValueType::Float1, ValueType::Float3, ValueType::Float3, ValueType::Float1,
    ValueType::Float1, ValueType::Float1, ValueType::Float1, ValueType::Float1, ValueType::Float1,
};
static_assert(std::size(kOutputTypes) == size_t(SurfaceOutput::Count));

struct Lowering {
    const Graph& graph;
    MaterialGraphIR ir;
    std::unordered_map<PinID, int32_t> cache; // value of each output pin lowered so far
    std::unordered_set<PinID> active;         // output pins being lowered: a repeat is a cycle
    std::unordered_map<NodeID, int32_t> uses; // index in ir.nodes
    int32_t current = -1;                     // the node being lowered: requirements it adds are its own

    void error(std::string message, NodeID node = 0)
    {
        ir.ok = false;
        const auto same = [&](const GraphDiagnostic& d) { return d.message == message; };
        if (std::none_of(ir.errors.begin(), ir.errors.end(), same)) ir.errors.push_back({node, std::move(message), {}});
    }
    void warn(const Node& node, std::string message, std::string suggestion)
    {
        const auto same = [&](const GraphDiagnostic& d) { return d.node == node.id && d.message == message; };
        if (std::none_of(ir.warnings.begin(), ir.warnings.end(), same)) {
            ir.warnings.push_back({node.id, std::move(message), std::move(suggestion)});
        }
    }
    void classify(GraphPortability portability) { ir.portability = std::max(ir.portability, portability); }
    void require(uint32_t requirements)
    {
        ir.requirements |= requirements;
        if (current >= 0) ir.nodes[size_t(current)].requirements |= requirements;
    }
    int32_t use(const Node& node)
    {
        const auto [it, added] = uses.try_emplace(node.id, int32_t(ir.nodes.size()));
        if (added) {
            const bool plugin = node.type == NodeType::Custom || node.type == NodeType::Unknown;
            ir.nodes.push_back({node.id, node.type,
                                plugin ? node.serializedType : std::string(NodeTypeName(node.type)),
                                NodePortability(node.type), 0});
        }
        return it->second;
    }

    ValueType type(int32_t value) const { return ir.values[size_t(value)].type; }
    int32_t alpha(int32_t value) const { return ir.values[size_t(value)].alpha; }

    int32_t add(GraphValue value)
    {
        ir.values.push_back(std::move(value));
        return int32_t(ir.values.size() - 1);
    }
    int32_t op(GraphOp code, ValueType resultType, std::vector<int32_t> args, const Node& node, int32_t coverage = -1)
    {
        GraphValue value;
        value.op = code;
        value.type = resultType;
        value.args = std::move(args);
        value.node = node.id;
        value.alpha = coverage;
        return add(std::move(value));
    }
    int32_t constant(ValueType resultType, std::array<float, 4> components, NodeID node = 0)
    {
        GraphValue value;
        value.type = resultType;
        value.constant = components;
        value.node = node;
        return add(std::move(value));
    }
    int32_t input(GraphOp code, ValueType resultType, uint32_t requirements)
    {
        require(requirements);
        GraphValue value;
        value.op = code;
        value.type = resultType;
        return add(std::move(value));
    }

    /// value as `to`; textures and values already of that type are returned as they are.
    int32_t convert(int32_t value, ValueType to)
    {
        const ValueType from = type(value);
        if (from == to || !IsNumericValueType(from) || !IsNumericValueType(to)) return value;
        GraphValue converted;
        converted.op = GraphOp::Convert;
        converted.type = to;
        converted.args = {value};
        converted.node = ir.values[size_t(value)].node;
        converted.alpha = alpha(value);
        return add(std::move(converted));
    }
    int32_t zero(ValueType of) { return convert(constant(ValueType::Float1, {}), of); }

    bool connected(const Node& node, int index) const
    {
        return index >= 0 && index < int(node.inputs.size()) && graph.FindInputSource(node.inputs[size_t(index)]) != 0;
    }
    ValueType pinType(const Node& node, int index, ValueType fallback) const
    {
        const Pin* pin = index >= 0 && index < int(node.inputs.size()) ? graph.FindPin(node.inputs[size_t(index)]) : nullptr;
        return pin ? pin->valueType : fallback;
    }

    /// The value reaching input `index`: its source's, or `unconnected` (by default zero of the input's type).
    /// -1 only for an unconnected texture input.
    int32_t in(const Node& node, int index, ValueType fallback, int32_t unconnected = -1)
    {
        const ValueType expected = pinType(node, index, fallback);
        if (!connected(node, index)) {
            if (unconnected >= 0) return unconnected;
            return IsNumericValueType(expected) ? zero(expected) : -1;
        }
        const int32_t value = output(graph.FindInputSource(node.inputs[size_t(index)]));
        if (IsNumericValueType(expected) != IsNumericValueType(type(value))) {
            const Pin* pin = graph.FindPin(node.inputs[size_t(index)]);
            error(std::string(GetNodeDefinition(node).displayName) + "'s " + (pin ? pin->name : std::string("input")) +
                      (IsNumericValueType(expected) ? " needs a number but is connected to a texture."
                                                    : " needs a texture but is connected to a number."),
                  node.id);
            return IsNumericValueType(expected) ? zero(expected) : -1;
        }
        return value;
    }
    int32_t scalar(const Node& node, int index, int32_t unconnected = -1)
    {
        return convert(in(node, index, ValueType::Float1, unconnected), ValueType::Float1);
    }
    int32_t vector(const Node& node, int index, ValueType to, int32_t unconnected = -1)
    {
        return convert(in(node, index, to, unconnected), to);
    }

    int32_t texture(const Node& node)
    {
        const bool linear = TextureNodeIsLinear(node);
        auto existing = std::find_if(ir.textures.begin(), ir.textures.end(), [&](const GraphTextureRef& texture) {
            return texture.path == node.resourcePath && texture.linear == linear;
        });
        if (existing == ir.textures.end()) {
            ir.textures.push_back({node.resourcePath, linear});
            existing = ir.textures.end() - 1;
        }
        GraphValue value;
        value.op = GraphOp::Texture;
        value.type = ValueType::Sampler2D;
        value.index = uint32_t(existing - ir.textures.begin());
        value.node = node.id;
        return add(std::move(value));
    }

    uint32_t declare(const Node& node, std::array<float, 4> components, int32_t textureIndex = -1)
    {
        auto existing = std::find_if(ir.parameters.begin(), ir.parameters.end(),
                                     [&](const GraphParameter& parameter) { return parameter.node == node.id; });
        if (existing == ir.parameters.end()) {
            ir.parameters.push_back({node.id, node.parameterName, node.type, components, textureIndex});
            existing = ir.parameters.end() - 1;
        }
        return uint32_t(existing - ir.parameters.begin());
    }
    int32_t parameter(const Node& node, ValueType resultType, std::array<float, 4> components)
    {
        GraphValue value;
        value.op = GraphOp::Parameter;
        value.type = resultType;
        value.constant = components;
        value.index = declare(node, components);
        value.node = node.id;
        return add(std::move(value));
    }

    int32_t sample(const Node& node, const Pin& pin, int32_t textureValue)
    {
        int32_t uv;
        if (node.type == NodeType::WorldAlignedTexture || node.type == NodeType::TriplanarTexture) {
            GraphValue mapping;
            mapping.op = GraphOp::WorldAlignedUv;
            mapping.type = ValueType::Float2;
            mapping.constant[0] = node.worldAlignedScale;
            mapping.node = node.id;
            require(GraphRequirement::WorldPosition | GraphRequirement::GeometricNormal);
            uv = add(std::move(mapping));
            if (node.type == NodeType::TriplanarTexture && (connected(node, 0) || connected(node, 1))) {
                warn(node, "Triplanar Texture samples a single world-aligned projection: its World Position and World "
                           "Normal inputs are ignored.",
                     "Disconnect World Position and World Normal, or use World Aligned Texture.");
            }
        } else if (node.type == NodeType::TextureSample || node.type == NodeType::TextureSampleFromObject) {
            const int uvInput = node.type == NodeType::TextureSampleFromObject ? 1 : 0;
            const int32_t materialUv = connected(node, uvInput)
                ? -1
                : input(GraphOp::MaterialUv, ValueType::Float2, uint32_t(GraphRequirement::MeshUv0));
            uv = vector(node, uvInput, ValueType::Float2, materialUv);
        } else {
            uv = input(GraphOp::MaterialUv, ValueType::Float2, uint32_t(GraphRequirement::MeshUv0));
        }
        require(uint32_t(GraphRequirement::TextureFootprint));
        const int32_t sampled = op(GraphOp::Sample, ValueType::Float4, {textureValue, uv}, node);
        const auto channels = [&](const char* swizzle, ValueType resultType, int32_t coverage) {
            const int32_t value = op(GraphOp::Swizzle, resultType, {sampled}, node, coverage);
            ir.values[size_t(value)].swizzle = swizzle;
            return value;
        };
        switch (pin.valueType) {
        case ValueType::Float4: ir.values[size_t(sampled)].alpha = sampled; return sampled;
        case ValueType::Float3: return channels("rgb", ValueType::Float3, sampled);
        case ValueType::Float2: return channels("rg", ValueType::Float2, sampled);
        default: return channels("r", ValueType::Float1, -1);
        }
    }

    int32_t binary(GraphOp code, const Node& node, const Pin& pin)
    {
        const int32_t a = in(node, 0, pin.valueType);
        const int32_t b = in(node, 1, pin.valueType);
        const ValueType resultType = Widest(type(a), type(b));
        return op(code, resultType, {convert(a, resultType), convert(b, resultType)}, node,
                  alpha(a) >= 0 ? alpha(a) : alpha(b));
    }
    static ValueType Widest(ValueType a, ValueType b)
    {
        const ValueType wider = ValueTypeComponentCount(a) >= ValueTypeComponentCount(b) ? a : b;
        return IsNumericValueType(wider) ? wider : ValueType::Float1;
    }

    int32_t extension(const Node& node, PinID outputPin)
    {
        const CustomNodeDefinition* custom = FindCustomNode(node.serializedType);
        const int outputIndex = outputIndexOf(node, outputPin);
        if (!custom || outputIndex >= int(custom->outputs.size())) {
            error("The plugin providing the " + node.serializedType + " node is not loaded.", node.id);
            return constant(ValueType::Float1, {});
        }
        std::vector<int32_t> args;
        std::string glsl = custom->functions + custom->outputs[size_t(outputIndex)].glsl;
        for (size_t i = 0; i < custom->inputs.size(); ++i) {
            const CustomPinDefinition& pin = custom->inputs[i];
            if (!connected(node, int(i)) && !pin.glsl.empty()) {
                args.push_back(-1);
                glsl += pin.glsl;
                continue;
            }
            args.push_back(convert(in(node, int(i), pin.valueType), pin.valueType));
        }
        static const std::pair<const char*, uint32_t> builtins[] = {
            {"{uv}", uint32_t(GraphRequirement::MeshUv0)},
            {"{worldPos}", uint32_t(GraphRequirement::WorldPosition)},
            {"{normal}", uint32_t(GraphRequirement::GeometricNormal)},
            {"{viewDir}", GraphRequirement::ViewVector | GraphRequirement::WorldPosition},
            {"{cameraPos}", uint32_t(GraphRequirement::ViewVector)},
            {"{time}", uint32_t(GraphRequirement::Time)},
            {"{objectPos}", uint32_t(GraphRequirement::ObjectPosition)},
            {"{screenPos}", uint32_t(GraphRequirement::ScreenPosition)},
        };
        for (const auto& [placeholder, requirement] : builtins) {
            if (glsl.find(placeholder) != std::string::npos) require(requirement);
        }
        auto existing = std::find_if(ir.extensions.begin(), ir.extensions.end(), [&](const GraphExtension& entry) {
            return entry.definition.typeName == custom->typeName && entry.output == uint32_t(outputIndex);
        });
        if (existing == ir.extensions.end()) {
            ir.extensions.push_back({*custom, uint32_t(outputIndex)});
            existing = ir.extensions.end() - 1;
        }
        const int32_t value = op(GraphOp::Extension, custom->outputs[size_t(outputIndex)].valueType, std::move(args), node);
        ir.values[size_t(value)].index = uint32_t(existing - ir.extensions.begin());
        return value;
    }

    static int outputIndexOf(const Node& node, PinID outputPin)
    {
        const auto it = std::find(node.outputs.begin(), node.outputs.end(), outputPin);
        return it != node.outputs.end() ? int(it - node.outputs.begin()) : 0;
    }

    int32_t output(PinID outputPin)
    {
        if (const auto it = cache.find(outputPin); it != cache.end()) return it->second;
        const Pin* pin = graph.FindPin(outputPin);
        const Node* found = pin ? graph.FindNode(pin->node) : nullptr;
        if (!found || pin->kind != PinKind::Output) {
            error("A link starts at a pin that is not a node output.");
            return constant(ValueType::Float1, {});
        }
        if (!active.insert(outputPin).second) {
            error("The graph has a cycle through " + std::string(GetNodeDefinition(*found).displayName) + ".",
                  found->id);
            return constant(ValueType::Float1, {});
        }
        const int32_t value = lower(*found, *pin);
        active.erase(outputPin);
        cache[outputPin] = value;
        return value;
    }

    int32_t lower(const Node& node, const Pin& pin)
    {
        const int32_t previous = current;
        current = use(node);
        const int32_t value = lowerNode(node, pin);
        current = previous;
        return value;
    }

    int32_t lowerNode(const Node& node, const Pin& pin)
    {
        classify(NodePortability(node.type));
        const auto f1 = [&](GraphOp code, std::vector<int32_t> args) {
            return op(code, ValueType::Float1, std::move(args), node);
        };
        const auto f3 = [&](GraphOp code, std::vector<int32_t> args) {
            return op(code, ValueType::Float3, std::move(args), node);
        };
        const auto one = [&] { return constant(ValueType::Float1, {1.0f}); };
        const Float3& c = node.color;
        switch (node.type) {
        case NodeType::ConstantFloat: return constant(ValueType::Float1, {node.scalar}, node.id);
        case NodeType::ConstantVec3: return constant(ValueType::Float3, {c.x, c.y, c.z}, node.id);
        case NodeType::FloatParameter: return parameter(node, ValueType::Float1, {node.scalar});
        case NodeType::BoolParameter: return parameter(node, ValueType::Float1, {node.boolValue ? 1.0f : 0.0f});
        case NodeType::ColorParameter: return parameter(node, ValueType::Float3, {c.x, c.y, c.z});
        case NodeType::Vector2Parameter: return parameter(node, ValueType::Float2, {c.x, c.y});
        case NodeType::TextureObject: return texture(node);
        case NodeType::TextureParameter: {
            const int32_t value = texture(node);
            declare(node, {}, int32_t(ir.values[size_t(value)].index));
            return value;
        }
        case NodeType::StaticSwitchParameter:
            // Resolved when compiling: the parameter is a compile-time choice of subgraph.
            declare(node, {node.boolValue ? 1.0f : 0.0f});
            return in(node, node.boolValue ? 1 : 0, ValueType::Float1);
        case NodeType::AlbedoTextureSample:
        case NodeType::NormalTextureSample:
        case NodeType::RoughnessTextureSample:
        case NodeType::MetallicTextureSample:
        case NodeType::AoTextureSample:
        case NodeType::TextureSample:
        case NodeType::WorldAlignedTexture:
        case NodeType::TriplanarTexture: return sample(node, pin, texture(node));
        case NodeType::TextureSampleFromObject: {
            const int32_t object = in(node, 0, ValueType::Sampler2D);
            if (object < 0 || type(object) != ValueType::Sampler2D) {
                error("Texture Sample From Object needs a Texture Object or Texture Parameter.", node.id);
                return constant(pin.valueType == ValueType::Sampler2D ? ValueType::Float1 : pin.valueType, {});
            }
            return sample(node, pin, object);
        }
        case NodeType::Add: return binary(GraphOp::Add, node, pin);
        case NodeType::Subtract: return binary(GraphOp::Subtract, node, pin);
        case NodeType::Multiply: return binary(GraphOp::Multiply, node, pin);
        case NodeType::Divide: return binary(GraphOp::Divide, node, pin);
        case NodeType::Clamp: {
            const int32_t value = scalar(node, 0);
            const int32_t low = scalar(node, 1);
            const int32_t high = connected(node, 2) ? scalar(node, 2) : constant(ValueType::Float1, {node.scalar});
            return f1(GraphOp::Clamp, {value, low, high});
        }
        case NodeType::Saturate: return f1(GraphOp::Saturate, {scalar(node, 0)});
        case NodeType::Power: {
            const int32_t base = scalar(node, 0);
            return f1(GraphOp::Power, {base, scalar(node, 1, connected(node, 1) ? -1 : one())});
        }
        case NodeType::Abs: return f1(GraphOp::Abs, {scalar(node, 0)});
        case NodeType::Min: {
            const int32_t a = scalar(node, 0);
            return f1(GraphOp::Min, {a, scalar(node, 1)});
        }
        case NodeType::Max: {
            const int32_t a = scalar(node, 0);
            return f1(GraphOp::Max, {a, scalar(node, 1)});
        }
        case NodeType::OneMinus: return f1(GraphOp::OneMinus, {scalar(node, 0)});
        case NodeType::DotProduct: {
            const int32_t a = vector(node, 0, ValueType::Float3);
            return f1(GraphOp::Dot, {a, vector(node, 1, ValueType::Float3)});
        }
        case NodeType::CrossProduct: {
            const int32_t a = vector(node, 0, ValueType::Float3);
            return f3(GraphOp::Cross, {a, vector(node, 1, ValueType::Float3)});
        }
        case NodeType::Normalize: return f3(GraphOp::Normalize, {vector(node, 0, ValueType::Float3)});
        case NodeType::Length: return f1(GraphOp::Length, {vector(node, 0, ValueType::Float3)});
        case NodeType::Lerp: {
            const int32_t a = in(node, 0, ValueType::Float1);
            const int32_t b = in(node, 1, ValueType::Float1);
            const ValueType resultType = Widest(type(a), type(b));
            const int32_t ca = convert(a, resultType);
            const int32_t cb = convert(b, resultType);
            return op(GraphOp::Lerp, resultType, {ca, cb, scalar(node, 2)}, node, alpha(a) >= 0 ? alpha(a) : alpha(b));
        }
        case NodeType::ComponentMask: {
            std::string swizzle;
            if (node.maskR) swizzle += 'r';
            if (node.maskG) swizzle += 'g';
            if (node.maskB) swizzle += 'b';
            if (node.maskA) swizzle += 'a';
            if (swizzle.empty()) swizzle = "r";
            static const ValueType bySize[] = {ValueType::Float1, ValueType::Float2, ValueType::Float3, ValueType::Float4};
            const int32_t value = op(GraphOp::Swizzle, bySize[swizzle.size() - 1], {vector(node, 0, ValueType::Float4)}, node);
            ir.values[size_t(value)].swizzle = swizzle;
            return value;
        }
        case NodeType::AppendVector: {
            const int32_t a = scalar(node, 0);
            return op(GraphOp::Append, ValueType::Float2, {a, scalar(node, 1)}, node);
        }
        case NodeType::BreakVector: {
            static const char* components[] = {"r", "g", "b", "a"};
            const int32_t value = f1(GraphOp::Swizzle, {vector(node, 0, ValueType::Float4)});
            ir.values[size_t(value)].swizzle = components[std::clamp(outputIndexOf(node, pin.id), 0, 3)];
            return value;
        }
        case NodeType::Transform:
            warn(node, "Transform is not implemented: its input passes through unchanged (kept for existing "
                       "materials), so no coordinate-space conversion happens.",
                 "Remove the Transform node and connect its input directly.");
            return in(node, 0, ValueType::Float3);
        case NodeType::TexCoord: return input(GraphOp::MeshUv0, ValueType::Float2, uint32_t(GraphRequirement::MeshUv0));
        case NodeType::TextureTilingOffset: {
            const int32_t meshUv = connected(node, 0)
                ? -1
                : input(GraphOp::MeshUv0, ValueType::Float2, uint32_t(GraphRequirement::MeshUv0));
            const int32_t uv = vector(node, 0, ValueType::Float2, meshUv);
            const int32_t tiling = vector(node, 1, ValueType::Float2, connected(node, 1) ? -1 : convert(one(), ValueType::Float2));
            return op(GraphOp::MultiplyAdd, ValueType::Float2, {uv, tiling, vector(node, 2, ValueType::Float2)}, node);
        }
        case NodeType::NormalUnpack: return f3(GraphOp::NormalUnpack, {vector(node, 0, ValueType::Float3)});
        case NodeType::If: {
            const int32_t a = scalar(node, 0);
            const int32_t b = scalar(node, 1);
            const int32_t greater = scalar(node, 2);
            return f1(GraphOp::Select, {a, b, greater, scalar(node, 3)});
        }
        case NodeType::Step: {
            const int32_t edge = scalar(node, 0);
            return f1(GraphOp::Step, {edge, scalar(node, 1)});
        }
        case NodeType::SmoothStep: {
            const int32_t low = scalar(node, 0);
            const int32_t high = scalar(node, 1, connected(node, 1) ? -1 : one());
            return f1(GraphOp::SmoothStep, {low, high, scalar(node, 2)});
        }
        case NodeType::Compare: {
            const GraphOp code = node.operation == "<"    ? GraphOp::Less
                : node.operation == "=="                  ? GraphOp::ApproxEqual
                                                          : GraphOp::Greater;
            const int32_t a = scalar(node, 0);
            return f1(code, {a, scalar(node, 1)});
        }
        case NodeType::Overlay: {
            const int32_t base = vector(node, 0, ValueType::Float3);
            return f3(GraphOp::Overlay, {base, vector(node, 1, ValueType::Float3)});
        }
        case NodeType::Screen: {
            const int32_t base = vector(node, 0, ValueType::Float3);
            return f3(GraphOp::Screen, {base, vector(node, 1, ValueType::Float3)});
        }
        case NodeType::HeightBlend: {
            const int32_t a = vector(node, 0, ValueType::Float3);
            const int32_t b = vector(node, 1, ValueType::Float3);
            const int32_t height = scalar(node, 2);
            return f3(GraphOp::HeightBlend, {a, b, height, scalar(node, 3, connected(node, 3) ? -1 : one())});
        }
        case NodeType::Custom: return extension(node, pin.id);
        case NodeType::MaterialOutput:
        case NodeType::Unknown: break;
        }
        error("Unsupported shader node: " +
                  (node.serializedType.empty() ? std::string(NodeTypeName(node.type)) : node.serializedType),
              node.id);
        return constant(ValueType::Float1, {});
    }
};

void AppendNumber(std::string& out, float value)
{
    char buffer[32];
    const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general);
    out.append(buffer, error == std::errc() ? end : buffer);
}

const char* OpName(GraphOp op)
{
    static const char* names[] = {
        "constant", "parameter", "texture", "materialUv", "meshUv0", "worldAlignedUv", "convert", "swizzle", "sample",
        "add", "subtract", "multiply", "divide", "min", "max", "clamp", "saturate", "power", "abs", "oneMinus",
        "dot", "cross", "normalize", "length", "lerp", "append", "normalUnpack", "multiplyAdd", "select", "step",
        "smoothStep", "greater", "less", "approxEqual", "overlay", "screen", "heightBlend", "extension",
    };
    static_assert(std::size(names) == size_t(GraphOp::Extension) + 1);
    return names[size_t(op)];
}

} // namespace

MaterialGraphIR LowerMaterialGraph(const Graph& graph)
{
    Lowering lowering{graph};
    MaterialGraphIR& ir = lowering.ir;
    const Node* output = nullptr;
    for (const Node& node : graph.GetNodes()) {
        if (node.type != NodeType::MaterialOutput) continue;
        if (output) {
            lowering.warn(node, "Only the first Material Output is used: this one is ignored.",
                          "Delete the extra Material Output nodes.");
            continue;
        }
        output = &node;
    }
    if (!output) {
        lowering.error("MaterialOutput node is required.");
        return std::move(lowering.ir);
    }
    const int32_t outputUse = lowering.use(*output);
    for (size_t pin = 0; pin < size_t(SurfaceOutput::Count); ++pin) {
        if (!lowering.connected(*output, int(pin))) continue;
        if (pin == size_t(SurfaceOutput::Refraction)) {
            lowering.warn(*output, "Refraction is not implemented: its input is ignored.",
                          "Disconnect the Refraction input.");
            lowering.classify(GraphPortability::Unsupported);
            ir.nodes[size_t(outputUse)].portability = GraphPortability::Unsupported;
            continue;
        }
        ir.outputs[pin] = lowering.convert(lowering.in(*output, int(pin), kOutputTypes[pin]), kOutputTypes[pin]);
    }
    lowering.current = outputUse; // what the surface outputs themselves need
    if (ir.outputs[size_t(SurfaceOutput::BaseColor)] >= 0) {
        lowering.require(uint32_t(GraphRequirement::VertexColor));
    }
    if (ir.outputs[size_t(SurfaceOutput::NormalMap)] >= 0) {
        lowering.require(GraphRequirement::TangentFrame | GraphRequirement::MeshUv0 | GraphRequirement::GeometricNormal);
    }
    if (ir.requirements != 0) lowering.classify(GraphPortability::PortableWithRequirements);
    return std::move(lowering.ir);
}

GraphPortability NodePortability(NodeType type)
{
    switch (type) {
    case NodeType::AlbedoTextureSample:
    case NodeType::NormalTextureSample:
    case NodeType::RoughnessTextureSample:
    case NodeType::MetallicTextureSample:
    case NodeType::AoTextureSample:
    case NodeType::TextureSample:
    case NodeType::TextureSampleFromObject:
    case NodeType::WorldAlignedTexture:
    case NodeType::TriplanarTexture:
    case NodeType::TexCoord: return GraphPortability::PortableWithRequirements;
    case NodeType::Custom: return GraphPortability::RendererSpecific;
    case NodeType::Transform:
    case NodeType::Unknown: return GraphPortability::Unsupported;
    default: return GraphPortability::Portable;
    }
}

const char* GraphPortabilityName(GraphPortability portability)
{
    switch (portability) {
    case GraphPortability::Portable: return "portable";
    case GraphPortability::PortableWithRequirements: return "portable with requirements";
    case GraphPortability::RendererSpecific: return "renderer-specific";
    case GraphPortability::Unsupported: return "unsupported";
    }
    return "unsupported";
}

std::string DescribeMaterialGraphIR(const MaterialGraphIR& ir)
{
    std::string out;
    for (size_t i = 0; i < ir.values.size(); ++i) {
        const GraphValue& value = ir.values[i];
        out += "%" + std::to_string(i) + " = " + OpName(value.op) + " f" + std::to_string(ValueTypeComponentCount(value.type));
        for (const int32_t arg : value.args) out += arg < 0 ? std::string(" default") : " %" + std::to_string(arg);
        if (value.op == GraphOp::Constant || value.op == GraphOp::Parameter || value.op == GraphOp::WorldAlignedUv) {
            out += " [";
            for (int c = 0; c < std::max(1, ValueTypeComponentCount(value.type)); ++c) {
                if (c) out += ' ';
                AppendNumber(out, value.constant[size_t(c)]);
            }
            out += ']';
        }
        if (value.op == GraphOp::Parameter || value.op == GraphOp::Texture || value.op == GraphOp::Extension) {
            out += " #" + std::to_string(value.index);
        }
        if (!value.swizzle.empty()) out += " ." + value.swizzle;
        if (value.alpha >= 0) out += " alpha %" + std::to_string(value.alpha);
        out += '\n';
    }
    for (size_t i = 0; i < ir.outputs.size(); ++i) {
        if (ir.outputs[i] >= 0) out += "out " + std::to_string(i) + " = %" + std::to_string(ir.outputs[i]) + '\n';
    }
    for (const GraphParameter& parameter : ir.parameters) {
        out += "parameter " + std::string(NodeTypeName(parameter.kind)) + " \"" + parameter.name + "\"";
        if (parameter.texture >= 0) out += " texture #" + std::to_string(parameter.texture);
        out += '\n';
    }
    for (const GraphTextureRef& texture : ir.textures) {
        out += "texture \"" + texture.path + (texture.linear ? "\" linear\n" : "\" colour\n");
    }
    for (const GraphExtension& extension : ir.extensions) {
        out += "extension " + extension.definition.owner + "/" + extension.definition.typeName + " output " +
               std::to_string(extension.output) + '\n';
    }
    out += "requirements " + std::to_string(ir.requirements) + ", " + GraphPortabilityName(ir.portability) + '\n';
    for (const GraphDiagnostic& error : ir.errors) out += "error " + error.message + '\n';
    for (const GraphDiagnostic& warning : ir.warnings) out += "warning " + warning.message + '\n';
    return out;
}

} // namespace MaterialEditor

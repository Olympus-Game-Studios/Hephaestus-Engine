#include "MaterialShaderGenerator.h"

#include "../../Material/MaterialNodeDefinitions.h"

#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace MaterialEditor {
namespace {

/// Replaces {0}..{9} with the inputs' code and the named builtins (MaterialNodeDefinitions.h:CustomPinDefinition).
std::string ExpandCustomGlsl(const std::string& text, const std::vector<std::string>& inputs) {
    static const std::pair<const char*, const char*> builtins[] = {
        {"uv", "fragTexCoord"},
        {"worldPos", "fragWorldPos"},
        {"normal", "N"},
        {"viewDir", "normalize(ubo.viewPos - fragWorldPos)"},
        {"cameraPos", "ubo.viewPos"},
        {"time", "ubo.time"},
        {"objectPos", "fragObjectPos"},
        {"screenPos", "gl_FragCoord"},
    };
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        const size_t close = text[i] == '{' ? text.find('}', i) : std::string::npos;
        if (close == std::string::npos) {
            out += text[i];
            continue;
        }
        const std::string name = text.substr(i + 1, close - i - 1);
        std::string replacement;
        bool known = false;
        if (name.size() == 1 && name[0] >= '0' && name[0] <= '9') {
            const size_t index = static_cast<size_t>(name[0] - '0');
            known = index < inputs.size();
            if (known) replacement = "(" + inputs[index] + ")";
        } else {
            for (const auto& [key, code] : builtins) {
                if (name == key) {
                    replacement = std::string("(") + code + ")";
                    known = true;
                }
            }
        }
        if (!known) {
            out += text[i];
            continue;
        }
        out += replacement;
        i = close;
    }
    return out;
}

std::string GlslType(ValueType type) {
    switch (type) {
    case ValueType::Float1: return "float";
    case ValueType::Float2: return "vec2";
    case ValueType::Float3: return "vec3";
    case ValueType::Float4: return "vec4";
    case ValueType::Sampler2D: return "sampler2D";
    }
    return "float";
}

std::string FloatLiteral(float value) {
    char buffer[32];
    const auto [end, error] = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general);
    std::string text = error == std::errc() ? std::string(buffer, end) : std::string("0.0");
    if (text.find_first_of(".eEn") == std::string::npos) {
        text += ".0";
    }
    if (text == "inf" || text == "-inf" || text.find("nan") != std::string::npos) {
        return "0.0";
    }
    return text;
}

std::string CoerceExpression(const std::string& code, ValueType from, ValueType to) {
    const int fromCount = ValueTypeComponentCount(from);
    const int toCount = ValueTypeComponentCount(to);
    if (fromCount == 1) {
        return GlslType(to) + "(" + code + ")";
    }
    if (toCount < fromCount) {
        static const char* swizzles[] = {"", ".x", ".xy", ".xyz"};
        return "(" + code + ")" + swizzles[toCount];
    }
    std::string padded = GlslType(to) + "(" + code;
    for (int i = fromCount; i < toCount; ++i) {
        padded += i == 3 ? ", 1.0" : ", 0.0";
    }
    return padded + ")";
}

std::string Literal(const GraphValue& value) {
    const int count = ValueTypeComponentCount(value.type);
    if (count <= 1) {
        return FloatLiteral(value.constant[0]);
    }
    std::string text = GlslType(value.type) + "(";
    for (int i = 0; i < count; ++i) {
        text += (i ? ", " : "") + FloatLiteral(value.constant[size_t(i)]);
    }
    return text + ")";
}

/// Standard GLSL for one IR value from its operands' code; `inlined` when it is cheap enough to repeat at each use.
std::string Expression(const MaterialGraphIR& ir, const GraphValue& value, const std::vector<std::string>& code,
                       bool& inlined) {
    const auto arg = [&](size_t i) -> const std::string& { return code[size_t(value.args[i])]; };
    const auto call = [&](const char* name) {
        std::string text = std::string(name) + "(";
        for (size_t i = 0; i < value.args.size(); ++i) text += (i ? ", " : "") + arg(i);
        return text + ")";
    };
    inlined = false;
    switch (value.op) {
    case GraphOp::Constant:
    case GraphOp::Parameter: // Standard binds parameters when compiling: changing one compiles the graph again
        inlined = true;
        return Literal(value);
    case GraphOp::Texture:
        inlined = true;
        return "materialTextures[material.graphTextureSlots[" + std::to_string(value.index / 4) + "][" +
               std::to_string(value.index % 4) + "] % MAX_TEXTURE_SLOTS]";
    case GraphOp::MaterialUv: inlined = true; return "surface.texCoord";
    case GraphOp::MeshUv0: inlined = true; return "fragTexCoord";
    case GraphOp::WorldAlignedUv:
        inlined = true;
        return "getWorldAlignedUV(fragWorldPos, N, " + FloatLiteral(value.constant[0]) + ")";
    case GraphOp::Convert:
        inlined = true;
        return CoerceExpression(arg(0), ir.values[size_t(value.args[0])].type, value.type);
    case GraphOp::Swizzle:
        inlined = ir.values[size_t(value.args[0])].op == GraphOp::Sample; // a texture node's output pin
        return arg(0) + "." + value.swizzle;
    case GraphOp::Sample: return call("texture");
    case GraphOp::Add: return "(" + arg(0) + " + " + arg(1) + ")";
    case GraphOp::Subtract: return "(" + arg(0) + " - " + arg(1) + ")";
    case GraphOp::Multiply: return "(" + arg(0) + " * " + arg(1) + ")";
    case GraphOp::Divide: return "(" + arg(0) + " / " + arg(1) + ")";
    case GraphOp::Min: return call("min");
    case GraphOp::Max: return call("max");
    case GraphOp::Clamp: return call("clamp");
    case GraphOp::Saturate: return "clamp(" + arg(0) + ", 0.0, 1.0)";
    case GraphOp::Power: return "pow(max(" + arg(0) + ", 0.0), " + arg(1) + ")";
    case GraphOp::Abs: return call("abs");
    case GraphOp::OneMinus: return "(1.0 - " + arg(0) + ")";
    case GraphOp::Dot: return call("dot");
    case GraphOp::Cross: return call("cross");
    case GraphOp::Normalize: return call("normalize");
    case GraphOp::Length: return call("length");
    case GraphOp::Lerp: return call("mix");
    case GraphOp::Append: return call("vec2");
    case GraphOp::NormalUnpack: return "normalize(" + arg(0) + " * 2.0 - 1.0)";
    case GraphOp::MultiplyAdd: return arg(0) + " * " + arg(1) + " + " + arg(2);
    case GraphOp::Select: return "(" + arg(0) + " > " + arg(1) + " ? " + arg(2) + " : " + arg(3) + ")";
    case GraphOp::Step: return call("step");
    case GraphOp::SmoothStep: return call("smoothstep");
    case GraphOp::Greater: return "(" + arg(0) + " > " + arg(1) + " ? 1.0 : 0.0)";
    case GraphOp::Less: return "(" + arg(0) + " < " + arg(1) + " ? 1.0 : 0.0)";
    case GraphOp::ApproxEqual: return "(abs(" + arg(0) + " - " + arg(1) + ") <= 0.0001 ? 1.0 : 0.0)";
    case GraphOp::Overlay:
        return "mix(2.0 * " + arg(0) + " * " + arg(1) + ", 1.0 - 2.0 * (1.0 - " + arg(0) + ") * (1.0 - " + arg(1) +
               "), step(vec3(0.5), " + arg(0) + "))";
    case GraphOp::Screen: return "1.0 - (1.0 - " + arg(0) + ") * (1.0 - " + arg(1) + ")";
    case GraphOp::HeightBlend:
        return "mix(" + arg(0) + ", " + arg(1) + ", clamp((" + arg(2) + " - 0.5) * max(" + arg(3) + ", 1.0) + 0.5, 0.0, 1.0))";
    case GraphOp::Extension: {
        const GraphExtension& extension = ir.extensions[value.index];
        std::vector<std::string> inputs;
        for (size_t i = 0; i < value.args.size(); ++i) {
            inputs.push_back(value.args[i] < 0 ? ExpandCustomGlsl(extension.definition.inputs[i].glsl, {}) : arg(i));
        }
        return ExpandCustomGlsl(extension.definition.outputs[extension.output].glsl, inputs);
    }
    }
    return "0.0";
}

} // namespace

MaterialShaderGenerationResult GenerateMaterialShader(const MaterialGraphIR& ir) {
    MaterialShaderGenerationResult result;
    result.ok = ir.ok;
    for (const GraphDiagnostic& error : ir.errors) result.diagnostics.push_back(error.message);
    if (ir.textures.size() > kMaxGraphTextures) {
        result.ok = false;
        result.diagnostics.push_back("A material graph can use at most " + std::to_string(kMaxGraphTextures) +
                                     " different textures.");
        return result;
    }
    for (size_t i = 0; i < ir.textures.size(); ++i) {
        result.samplers.push_back({"texture" + std::to_string(i), ir.textures[i].path, ir.textures[i].linear});
    }

    std::vector<std::string> code(ir.values.size());
    std::unordered_set<std::string> declared;
    size_t emitted = 0;
    int temps = 0;
    const auto emitThrough = [&](int32_t last) {
        for (; int32_t(emitted) <= last; ++emitted) {
            const GraphValue& value = ir.values[emitted];
            if (value.op == GraphOp::Extension) {
                const CustomNodeDefinition& definition = ir.extensions[value.index].definition;
                if (!definition.functions.empty() && declared.insert(definition.typeName).second) {
                    result.declarations += definition.functions + "\n";
                }
            }
            bool inlined = false;
            std::string expression = Expression(ir, value, code, inlined);
            if (inlined) {
                code[emitted] = std::move(expression);
                continue;
            }
            code[emitted] = "matNode_" + std::to_string(temps++);
            result.body += "    " + GlslType(value.type) + " " + code[emitted] + " = " + expression + ";\n";
        }
    };
    const auto assign = [&](SurfaceOutput output, const char* statement, const char* suffix = ";\n") {
        const int32_t value = ir.outputs[size_t(output)];
        if (value < 0) return;
        emitThrough(value);
        result.body += std::string("    ") + statement + code[size_t(value)] + suffix;
    };

    // Standard's surface: Base Color times vertex colour, emissive times the material's strength, the normal map
    // through the derivative-based tangent frame (shaders/triangle.frag:perturbNormal).
    assign(SurfaceOutput::BaseColor, "surface.albedo = ", " * fragColor;\n");
    if (const int32_t color = ir.outputs[size_t(SurfaceOutput::BaseColor)]; color >= 0 && ir.values[size_t(color)].alpha >= 0) {
        result.body += "    surface.textureAlpha = " + code[size_t(ir.values[size_t(color)].alpha)] + ".a;\n";
    }
    assign(SurfaceOutput::Metallic, "surface.metallic = ");
    assign(SurfaceOutput::Roughness, "surface.roughness = ");
    assign(SurfaceOutput::RoughnessMap, "surface.roughness *= ");
    assign(SurfaceOutput::Emissive, "surface.emissive = ", " * material.emissiveStrength;\n");
    assign(SurfaceOutput::NormalMap, "surface.normal = perturbNormal(N, fragWorldPos, fragTexCoord, ", " * 2.0 - 1.0);\n");
    assign(SurfaceOutput::AoMap, "surface.ao = ");
    assign(SurfaceOutput::Specular, "surface.specular = ");
    assign(SurfaceOutput::Opacity, "surface.opacity = ");
    assign(SurfaceOutput::OpacityClip, "surface.clipThreshold = ");
    return result;
}

MaterialShaderGenerationResult GenerateMaterialShader(const Graph& graph) {
    return GenerateMaterialShader(LowerMaterialGraph(graph));
}

std::string BuildMaterialGraphSource(const MaterialShaderGenerationResult& generated) {
    return generated.declarations +
           "Surface evaluateSurfaceCoverage(vec3 N) {\n"
           "    Surface surface;\n"
           "    surface.texCoord = fragTexCoord;\n"
           "    surface.albedo = material.albedo * fragColor;\n"
           "    surface.textureAlpha = 1.0;\n"
           "    surface.opacity = material.opacity;\n"
           "    surface.clipThreshold = material.opacityMask;\n"
           "    surface.emissive = material.emissive * material.emissiveStrength;\n"
           "    surface.normal = N;\n"
           "    surface.roughness = material.roughness;\n"
           "    surface.metallic = material.metallic;\n"
           "    surface.ao = material.ao;\n"
           "    surface.specular = material.specular;\n" +
           generated.body +
           "    return surface;\n"
           "}\n"
           "\n"
           "void evaluateSurfaceShading(inout Surface surface) {}\n";
}

} // namespace MaterialEditor

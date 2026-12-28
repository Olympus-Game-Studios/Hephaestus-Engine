#include "MaterialAutomation.h"

#include "AutomationToolSupport.h"

#include "Assets/AssetManager.h"
#include "Assets/CompiledMaterialShader.h"
#include "Material/MaterialAsset.h"
#include "Material/MaterialCompatibility.h"
#include "Scene/PrefabOverrideSystem.h"
#include "UI/MaterialEditor/MaterialAssetSerializer.h"
#include "UI/MaterialEditor/MaterialShaderCompiler.h"
#include "Material/MaterialGraph.h"
#include "Material/MaterialGraphEvaluator.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>

namespace Hephaestus::Automation {
namespace {

using namespace Content;

ToolOutcome Failure(ErrorCode code, std::string message)
{
    return ToolResult::Failure(code, std::move(message));
}

Json Vec3Json(const Vec3& value)
{
    return Json::array({value.x, value.y, value.z});
}

Json MaterialToJson(const MaterialComponent& material)
{
    return Json{
        {"albedo", Vec3Json(material.albedo)},
        {"metallic", material.metallic},
        {"roughness", material.roughness},
        {"ao", material.ao},
        {"emissive", Vec3Json(material.emissive)},
        {"emissiveStrength", material.emissiveStrength},
        {"emissiveLight", material.emissiveLight},
        {"reflectionStrength", material.reflectionStrength},
        {"specular", material.specular},
        {"opacity", material.opacity},
        {"opacityMask", material.opacityMask},
        {"refraction", material.refraction},
        {"albedoTexturePath", material.albedoTexturePath},
        {"useAlbedoTexture", material.useAlbedoTexture},
        {"normalTexturePath", material.normalTexturePath},
        {"useNormalTexture", material.useNormalTexture},
        {"roughnessTexturePath", material.roughnessTexturePath},
        {"useRoughnessTexture", material.useRoughnessTexture},
        {"metallicTexturePath", material.metallicTexturePath},
        {"useMetallicTexture", material.useMetallicTexture},
        {"aoTexturePath", material.aoTexturePath},
        {"useAoTexture", material.useAoTexture},
        {"lightmapTexturePath", material.lightmapTexturePath},
        {"useLightmap", material.useLightmap},
        {"useWorldAlignedTexture", material.useWorldAlignedTexture},
        {"worldTextureScale", material.worldTextureScale},
    };
}

bool ReadColor(const Json& value, Vec3& out)
{
    if (!value.is_array() || value.size() != 3 ||
        !value[0].is_number() || !value[1].is_number() || !value[2].is_number()) {
        return false;
    }
    out = Vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>());
    return true;
}

bool IsTextureProperty(const std::string& name)
{
    static const char* const kTextures[] = {
        "albedoTexturePath", "normalTexturePath", "roughnessTexturePath",
        "metallicTexturePath", "aoTexturePath", "lightmapTexturePath",
    };
    return std::find(std::begin(kTextures), std::end(kTextures), name) != std::end(kTextures);
}

bool ApplyMaterialProperties(MaterialComponent& material, const Json& properties,
                             std::string& outError)
{
    if (!properties.is_object()) {
        outError = "properties must be a JSON object";
        return false;
    }
    for (auto it = properties.begin(); it != properties.end(); ++it) {
        const std::string& name = it.key();
        const Json& value = it.value();

        auto requireNumber = [&](float& target, float minimum, float maximum) -> bool {
            if (!value.is_number()) {
                outError = "Property '" + name + "' must be a number";
                return false;
            }
            const double number = value.get<double>();
            if (number < minimum || number > maximum) {
                outError = "Property '" + name + "' must be in range [" +
                           std::to_string(minimum) + ", " + std::to_string(maximum) + "]";
                return false;
            }
            target = static_cast<float>(number);
            return true;
        };

        if (name == "albedo") {
            if (!ReadColor(value, material.albedo)) {
                outError = "Property 'albedo' must be a three-number array";
                return false;
            }
        } else if (name == "emissive") {
            if (!ReadColor(value, material.emissive)) {
                outError = "Property 'emissive' must be a three-number array";
                return false;
            }
        } else if (name == "metallic") {
            if (!requireNumber(material.metallic, 0.0f, 1.0f)) return false;
        } else if (name == "roughness") {
            if (!requireNumber(material.roughness, 0.0f, 1.0f)) return false;
        } else if (name == "ao") {
            if (!requireNumber(material.ao, 0.0f, 1.0f)) return false;
        } else if (name == "emissiveStrength") {
            if (!requireNumber(material.emissiveStrength, 0.0f, 1.0e6f)) return false;
        } else if (name == "emissiveLight") {
            if (!requireNumber(material.emissiveLight, 0.0f, 100.0f)) return false;
        } else if (name == "reflectionStrength") {
            if (!requireNumber(material.reflectionStrength, 0.0f, 1.0f)) return false;
        } else if (name == "specular") {
            if (!requireNumber(material.specular, 0.0f, 1.0f)) return false;
        } else if (name == "opacity") {
            if (!requireNumber(material.opacity, 0.0f, 1.0f)) return false;
        } else if (name == "opacityMask") {
            if (!requireNumber(material.opacityMask, 0.0f, 1.0f)) return false;
        } else if (name == "worldTextureScale") {
            if (!requireNumber(material.worldTextureScale, 0.0f, 1.0e6f)) return false;
        } else if (name == "useWorldAlignedTexture") {
            if (!value.is_boolean()) {
                outError = "Property 'useWorldAlignedTexture' must be a boolean";
                return false;
            }
            material.useWorldAlignedTexture = value.get<bool>();
        } else if (IsTextureProperty(name)) {
            if (!value.is_string()) {
                outError = "Property '" + name + "' must be a string asset path";
                return false;
            }
            const std::string path = value.get<std::string>();
            if (name == "albedoTexturePath") {
                material.albedoTexturePath = path;
                material.useAlbedoTexture = !path.empty();
            } else if (name == "normalTexturePath") {
                material.normalTexturePath = path;
                material.useNormalTexture = !path.empty();
            } else if (name == "roughnessTexturePath") {
                material.roughnessTexturePath = path;
                material.useRoughnessTexture = !path.empty();
            } else if (name == "metallicTexturePath") {
                material.metallicTexturePath = path;
                material.useMetallicTexture = !path.empty();
            } else if (name == "aoTexturePath") {
                material.aoTexturePath = path;
                material.useAoTexture = !path.empty();
            } else if (name == "lightmapTexturePath") {
                material.lightmapTexturePath = path;
                material.useLightmap = !path.empty();
            }
        } else if (name == "useAlbedoTexture") {
            if (!value.is_boolean()) {
                outError = "Property 'useAlbedoTexture' must be a boolean";
                return false;
            }
            material.useAlbedoTexture = value.get<bool>();
        } else if (name == "useNormalTexture") {
            if (!value.is_boolean()) {
                outError = "Property 'useNormalTexture' must be a boolean";
                return false;
            }
            material.useNormalTexture = value.get<bool>();
        } else if (name == "useRoughnessTexture") {
            if (!value.is_boolean()) {
                outError = "Property 'useRoughnessTexture' must be a boolean";
                return false;
            }
            material.useRoughnessTexture = value.get<bool>();
        } else if (name == "useMetallicTexture") {
            if (!value.is_boolean()) {
                outError = "Property 'useMetallicTexture' must be a boolean";
                return false;
            }
            material.useMetallicTexture = value.get<bool>();
        } else if (name == "useAoTexture") {
            if (!value.is_boolean()) {
                outError = "Property 'useAoTexture' must be a boolean";
                return false;
            }
            material.useAoTexture = value.get<bool>();
        } else if (name == "useLightmap") {
            if (!value.is_boolean()) {
                outError = "Property 'useLightmap' must be a boolean";
                return false;
            }
            material.useLightmap = value.get<bool>();
        } else {
            outError = "Unknown material property: " + name;
            return false;
        }
    }
    return true;
}

Hephaestus::AssetManager* RequireAssets(ToolContext& context, ToolResult& outFailure)
{
    Hephaestus::AssetManager* assets = context.Backend().Assets();
    if (!assets || !assets->HasValidAssetRoot()) {
        outFailure = ToolResult::Failure(ErrorCode::ToolUnavailable,
                                         "Asset management is unavailable for this host");
        return nullptr;
    }
    return assets;
}

bool ResolveMaterialPath(Hephaestus::AssetManager& assets, const std::string& input,
                         std::filesystem::path& outAbsolute, std::string& outPortable,
                         std::string& outError)
{
    const auto absolute = ResolveAssetPath(assets.GetProjectRoot(), assets.GetAssetRoot(), input, outError);
    if (!absolute) return false;
    outAbsolute = *absolute;
    outPortable = AssetPathPolicy::ToPortableKey(assets.GetProjectRoot(), absolute->generic_string());
    return true;
}

} // namespace

/// Sets graph parameter node values by parameter name (every node of that name). Values are numbers (Float), booleans
/// or 0/1 (Bool, Static Switch), arrays (Color: 3, Vector2: 2) or a texture path (Texture).
bool ApplyGraphParameters(MaterialEditor::Graph& graph, const Json& parameters, std::string& error)
{
    using MaterialEditor::NodeType;
    for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        const Json& value = it.value();
        bool found = false;
        for (const MaterialEditor::Node& existing : graph.GetNodes()) {
            if (existing.parameterName != it.key()) continue;
            MaterialEditor::Node& node = *graph.FindNode(existing.id);
            const auto component = [&](size_t i) { return value.is_array() && i < value.size() && value[i].is_number(); };
            switch (node.type) {
            case NodeType::FloatParameter:
                if (!value.is_number()) break;
                node.scalar = value.get<float>();
                found = true;
                break;
            case NodeType::BoolParameter:
            case NodeType::StaticSwitchParameter:
                if (!value.is_boolean() && !value.is_number()) break;
                node.boolValue = value.is_boolean() ? value.get<bool>() : value.get<double>() != 0.0;
                found = true;
                break;
            case NodeType::ColorParameter:
                if (!component(0) || !component(1) || !component(2)) break;
                node.color = {value[0].get<float>(), value[1].get<float>(), value[2].get<float>()};
                found = true;
                break;
            case NodeType::Vector2Parameter:
                if (!component(0) || !component(1)) break;
                node.color.x = value[0].get<float>();
                node.color.y = value[1].get<float>();
                found = true;
                break;
            case NodeType::TextureParameter:
                if (!value.is_string()) break;
                node.resourcePath = value.get<std::string>();
                found = true;
                break;
            default: break;
            }
            if (!found) {
                error = "Graph parameter " + it.key() + " has another type than the value given";
                return false;
            }
        }
        if (!found) {
            error = "Unknown graph parameter " + it.key();
            return false;
        }
    }
    return true;
}

void RegisterMaterialAutomation(AutomationService& service)
{
    RegisterOrThrow(service, Definition(
        "material.create",
        "Create a valid Hephaestus material asset with current PBR properties.",
        ObjectSchema({{"name", {{"type", "string"}}},
                      {"folder", {{"type", "string"}}},
                      {"properties", {{"type", "object"}}}},
                     Json::array({"name"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            Hephaestus::AssetManager* assets = RequireAssets(context, failure);
            if (!assets) return failure;
            if (!arguments.contains("name") || !arguments["name"].is_string() ||
                arguments["name"].get<std::string>().empty()) {
                return Failure(ErrorCode::InvalidArguments, "A non-empty material name is required");
            }

            std::string name = arguments["name"].get<std::string>();
            if (name.size() < 11 || name.compare(name.size() - 11, 11, ".hematerial") != 0) {
                name += ".hematerial";
            }
            if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
                return Failure(ErrorCode::InvalidArguments,
                               "name must be a plain file name without path separators");
            }

            std::string error;
            const auto folder = ResolveAssetFolder(
                assets->GetAssetRoot(), arguments.value("folder", std::string("assets/materials")),
                error);
            if (!folder) return Failure(ErrorCode::InvalidArguments, error);
            const std::filesystem::path absolute = (*folder / name).lexically_normal();
            std::error_code existsError;
            if (std::filesystem::exists(absolute, existsError)) {
                return Failure(ErrorCode::InvalidArguments,
                               "A material already exists at " + absolute.generic_string());
            }

            MaterialComponent material;
            if (arguments.contains("properties") &&
                !ApplyMaterialProperties(material, arguments["properties"], error)) {
                return (error.rfind("Unknown material property", 0) == 0)
                    ? Failure(ErrorCode::UnknownProperty, error)
                    : Failure(ErrorCode::InvalidArguments, error);
            }

            std::error_code createError;
            std::filesystem::create_directories(*folder, createError);
            if (createError) {
                return Failure(ErrorCode::InternalError,
                               "Failed to create material folder: " + createError.message());
            }

            MaterialEditor::Graph graph;
            MaterialEditor::BuildMinimalGraphFromLegacyPbr(material, graph);
            const std::string displayName =
                std::filesystem::path(name).stem().string();
            if (!MaterialEditor::SaveMaterialAssetCompat(absolute, material, displayName, graph, {},
                                                         error)) {
                return Failure(ErrorCode::InternalError,
                               error.empty() ? "Failed to write material asset" : error);
            }

            assets->Refresh();
            context.Backend().NotifyAssetChanged();
            const std::string portable =
                AssetPathPolicy::ToPortableKey(assets->GetProjectRoot(), absolute.generic_string());
            return ToolResult::Success(
                {{"material", {{"path", portable}, {"type", "material"}, {"displayName", displayName}}},
                 {"properties", MaterialToJson(material)}});
        }, true));

    RegisterOrThrow(service, Definition(
        "material.get",
        "Read current PBR properties of a Hephaestus material asset.",
        ObjectSchema({{"path", {{"type", "string"}}}}, Json::array({"path"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            Hephaestus::AssetManager* assets = RequireAssets(context, failure);
            if (!assets) return failure;
            if (!arguments.contains("path") || !arguments["path"].is_string()) {
                return Failure(ErrorCode::InvalidArguments, "A material path is required");
            }
            std::filesystem::path absolute;
            std::string portable;
            std::string error;
            if (!ResolveMaterialPath(*assets, arguments["path"].get<std::string>(), absolute, portable,
                                     error)) {
                return Failure(ErrorCode::InvalidArguments, error);
            }
            std::error_code existsError;
            if (!std::filesystem::exists(absolute, existsError)) {
                return Failure(ErrorCode::InvalidArguments,
                               "Material not found: " + arguments["path"].get<std::string>());
            }
            MaterialComponent material;
            MaterialEditor::Graph graph;
            std::string displayName;
            if (!MaterialEditor::LoadMaterialAssetCompat(absolute, material, displayName, graph, error)) {
                return Failure(ErrorCode::InternalError,
                               error.empty() ? "Failed to read material asset" : error);
            }
            return ToolResult::Success(
                {{"material", {{"path", portable},
                               {"type", "material"},
                               {"displayName", displayName},
                               {"graphAuthored", graph.HasSourceGraph() && !graph.IsLegacyMode()}}},
                 {"properties", MaterialToJson(material)}});
        }));

    RegisterOrThrow(service, Definition(
        "material.compatibility",
        "Report whether material assets can be evaluated correctly by a renderer: the compatibility level, "
        "portability, and each property, graph node, extension or shader responsible for a limitation, with the "
        "fallback drawn and a suggested fix. Without a path, every material under assets/. renderer: a renderer id "
        "(default \"standard.fidelity\") or \"all\"; renderers that are not implemented report \"unverified\".",
        ObjectSchema({{"path", {{"type", "string"}}},
                      {"renderer", {{"type", "string"}}},
                      {"strict", {{"type", "boolean"}}}},
                     Json::array()),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            Hephaestus::AssetManager* assets = RequireAssets(context, failure);
            if (!assets) return failure;
            const std::string rendererId = arguments.value("renderer", std::string("standard.fidelity"));
            std::vector<const RendererProfile*> renderers;
            if (rendererId == "all") {
                for (const RendererProfile& profile : KnownRendererProfiles()) renderers.push_back(&profile);
            } else if (const RendererProfile* profile = FindRendererProfile(rendererId)) {
                renderers.push_back(profile);
            } else {
                return Failure(ErrorCode::InvalidArguments, "Unknown renderer: " + rendererId);
            }
            MaterialCompatibilityPolicy policy;
            policy.strict = arguments.value("strict", false);

            std::vector<std::filesystem::path> files;
            if (arguments.contains("path")) {
                if (!arguments["path"].is_string()) {
                    return Failure(ErrorCode::InvalidArguments, "path must be a string");
                }
                std::filesystem::path absolute;
                std::string portable;
                std::string error;
                if (!ResolveMaterialPath(*assets, arguments["path"].get<std::string>(), absolute, portable, error)) {
                    return Failure(ErrorCode::InvalidArguments, error);
                }
                files.push_back(absolute);
            } else {
                std::error_code ec;
                const std::filesystem::path root = std::filesystem::path(assets->GetProjectRoot()) / "assets";
                for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
                    if (it->is_regular_file(ec) && it->path().extension() == ".hematerial") files.push_back(it->path());
                }
                std::sort(files.begin(), files.end());
            }

            Json materials = Json::array();
            size_t blocking = 0;
            size_t portableCount = 0;
            for (const std::filesystem::path& file : files) {
                const std::string key =
                    AssetPathPolicy::ToPortableKey(assets->GetProjectRoot(), file.generic_string());
                MaterialAssetDocument document;
                std::string error;
                if (!ReadMaterialAsset(file, document, error)) {
                    materials.push_back({{"path", key}, {"error", error}});
                    ++blocking;
                    continue;
                }
                LoweredMaterialGraph graph;
                const UniversalMaterial universal = LowerMaterialAsset(document, nullptr, &graph);
                std::error_code ec;
                const bool program = std::filesystem::exists(CompiledMaterialShaderPath(file), ec);
                Json results = Json::array();
                bool blocked = false;
                for (const RendererProfile* renderer : renderers) {
                    MaterialCompatibilityRequest request;
                    request.material = &universal;
                    request.graph = graph.ir.get();
                    request.renderer = renderer;
                    request.policy = policy;
                    request.graphNeedsProgram = graph.needsProgram;
                    request.programAvailable = program;
                    const MaterialCompatibility result = EvaluateMaterialCompatibility(request);
                    blocked = blocked || result.Blocking(policy);
                    results.push_back(CompatibilityToJson(result));
                }
                blocking += blocked ? 1 : 0;
                portableCount += universal.Portable() ? 1 : 0;
                materials.push_back({{"path", key},
                                     {"portable", universal.Portable()},
                                     {"blocking", blocked},
                                     {"results", std::move(results)}});
            }
            return ToolResult::Success({{"materials", std::move(materials)},
                                        {"count", files.size()},
                                        {"portable", portableCount},
                                        {"blocking", blocking},
                                        {"strict", policy.strict}});
        }));

    RegisterOrThrow(service, Definition(
        "material.set",
        "Set current PBR properties and/or graph parameter values (by parameter name) on a Hephaestus material "
        "asset. Parameter values reuse the material's compiled program: no shader compile.",
        ObjectSchema({{"path", {{"type", "string"}}},
                      {"properties", {{"type", "object"}}},
                      {"parameters", {{"type", "object"}}}},
                     Json::array({"path"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            Hephaestus::AssetManager* assets = RequireAssets(context, failure);
            if (!assets) return failure;
            const bool hasProperties = arguments.contains("properties") && arguments["properties"].is_object();
            const bool hasParameters = arguments.contains("parameters") && arguments["parameters"].is_object();
            if (!arguments.contains("path") || !arguments["path"].is_string() || (!hasProperties && !hasParameters)) {
                return Failure(ErrorCode::InvalidArguments,
                               "path and a properties or parameters object are required");
            }
            std::filesystem::path absolute;
            std::string portable;
            std::string error;
            if (!ResolveMaterialPath(*assets, arguments["path"].get<std::string>(), absolute, portable,
                                     error)) {
                return Failure(ErrorCode::InvalidArguments, error);
            }
            std::error_code existsError;
            if (!std::filesystem::exists(absolute, existsError)) {
                return Failure(ErrorCode::InvalidArguments,
                               "Material not found: " + arguments["path"].get<std::string>());
            }

            MaterialComponent material;
            MaterialEditor::Graph graph;
            std::string displayName;
            if (!MaterialEditor::LoadMaterialAssetCompat(absolute, material, displayName, graph, error)) {
                return Failure(ErrorCode::InternalError,
                               error.empty() ? "Failed to read material asset" : error);
            }
            if (hasProperties && !ApplyMaterialProperties(material, arguments["properties"], error)) {
                return (error.rfind("Unknown material property", 0) == 0)
                    ? Failure(ErrorCode::UnknownProperty, error)
                    : Failure(ErrorCode::InvalidArguments, error);
            }
            const bool graphAuthored = graph.HasSourceGraph() && !graph.IsLegacyMode();
            if (hasParameters) {
                if (!graphAuthored) {
                    return Failure(ErrorCode::InvalidArguments, "The material has no graph, so it has no parameters");
                }
                if (!ApplyGraphParameters(graph, arguments["parameters"], error)) {
                    return error.rfind("Unknown graph parameter", 0) == 0 ? Failure(ErrorCode::UnknownProperty, error)
                                                                         : Failure(ErrorCode::InvalidArguments, error);
                }
                // The flat values follow the graph, as the Material Editor keeps them (fallback and probe shading).
                std::string evalError;
                MaterialComponent evaluated = material;
                if (MaterialEditor::EvaluateGraph(graph, evaluated, evalError)) material = evaluated;
            }
            const MaterialEditor::MaterialShaderCompileStats before = MaterialEditor::GetMaterialShaderCompileStats();
            if (!MaterialEditor::SaveMaterialAssetCompat(absolute, material, displayName, graph, {},
                                                         error)) {
                return Failure(ErrorCode::InternalError,
                               error.empty() ? "Failed to write material asset" : error);
            }
            const MaterialEditor::MaterialShaderCompileStats after = MaterialEditor::GetMaterialShaderCompileStats();
            context.Backend().NotifyAssetChanged();
            return ToolResult::Success(
                {{"material", {{"path", portable},
                               {"type", "material"},
                               {"displayName", displayName},
                               {"graphAuthored", graphAuthored}}},
                 {"properties", MaterialToJson(material)},
                 {"shaderPrograms", {{"compiled", after.compiled - before.compiled},
                                     {"reused", after.reused - before.reused}}},
                 {"saved", true}});
        }, true));

    RegisterOrThrow(service, Definition(
        "material.compile_stats",
        "Material graph programs compiled with the shader compiler, and programs reused instead (a parameter, "
        "texture or unchanged-graph save), since the editor started.",
        ObjectSchema(),
        [](ToolContext&, const Json&) -> ToolOutcome {
            const MaterialEditor::MaterialShaderCompileStats stats = MaterialEditor::GetMaterialShaderCompileStats();
            return ToolResult::Success({{"compiled", stats.compiled},
                                        {"reused", stats.reused},
                                        {"compileMs", stats.compileMs}});
        }));

    RegisterOrThrow(service, Definition(
        "material.convert_to_graph",
        "Give materials that have no node graph one built from their own values and textures, as the Material "
        "Editor does when it opens them. path is a material or a folder (searched recursively). A material is only "
        "written when its graph renders exactly like it; the others are listed with the reason.",
        ObjectSchema({{"path", {{"type", "string"}}}}, Json::array({"path"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            Hephaestus::AssetManager* assets = RequireAssets(context, failure);
            if (!assets) return failure;
            if (!arguments.contains("path") || !arguments["path"].is_string()) {
                return Failure(ErrorCode::InvalidArguments, "A material or folder path is required");
            }
            std::string error;
            const auto root = ResolveAssetPath(assets->GetProjectRoot(), assets->GetAssetRoot(),
                                               arguments["path"].get<std::string>(), error);
            if (!root) return Failure(ErrorCode::InvalidArguments, error);
            std::vector<std::filesystem::path> files;
            std::error_code ec;
            if (std::filesystem::is_directory(*root, ec)) {
                for (std::filesystem::recursive_directory_iterator it(*root, ec), end; it != end; it.increment(ec)) {
                    if (ec) break;
                    if (it->is_regular_file(ec) && it->path().extension() == ".hematerial") files.push_back(it->path());
                }
                std::sort(files.begin(), files.end());
            } else if (std::filesystem::is_regular_file(*root, ec)) {
                files.push_back(*root);
            } else {
                return Failure(ErrorCode::InvalidArguments, "Not found: " + arguments["path"].get<std::string>());
            }

            Json converted = Json::array();
            Json skipped = Json::array();
            for (const std::filesystem::path& file : files) {
                const std::string portable = AssetPathPolicy::ToPortableKey(assets->GetProjectRoot(), file.generic_string());
                MaterialComponent material;
                MaterialEditor::Graph graph;
                std::string displayName;
                if (!MaterialEditor::LoadMaterialAssetCompat(file, material, displayName, graph, error)) {
                    skipped.push_back({{"path", portable}, {"reason", error}});
                    continue;
                }
                if (graph.HasSourceGraph()) {
                    skipped.push_back({{"path", portable}, {"reason", "already has a graph"}});
                    continue;
                }
                MaterialEditor::BuildMinimalGraphFromLegacyPbr(material, graph);
                MaterialComponent evaluated = material;
                if (!MaterialEditor::EvaluateGraph(graph, evaluated, error)) {
                    skipped.push_back({{"path", portable}, {"reason", error}});
                    continue;
                }
                const std::string differences = MaterialEditor::DescribeRenderedDifferences(material, evaluated);
                if (!differences.empty()) {
                    skipped.push_back({{"path", portable}, {"reason", "a graph cannot express:" + differences}});
                    continue;
                }
                if (!MaterialEditor::SaveMaterialAssetCompat(file, material, displayName, graph, {}, error)) {
                    skipped.push_back({{"path", portable}, {"reason", error}});
                    continue;
                }
                converted.push_back(portable);
            }
            if (!converted.empty()) context.Backend().NotifyAssetChanged();
            return ToolResult::Success({{"converted", converted}, {"skipped", skipped}});
        }, true));

    RegisterOrThrow(service, Definition(
        "material.assign",
        "Assign a material asset to an entity's mesh-renderer material slot.",
        ObjectSchema({{"entity", {{"type", "string"}}},
                      {"path", {{"type", "string"}}},
                      {"slot", {{"type", "integer"}, {"minimum", 0}}}},
                     Json::array({"entity", "path"})),
        [](ToolContext& context, const Json& arguments) -> ToolOutcome {
            ToolResult failure;
            const auto resolved = ResolveEntity(context, arguments, failure);
            if (!resolved) return failure;
            Hephaestus::AssetManager* assets = context.Backend().Assets();
            if (!assets || !assets->HasValidAssetRoot()) {
                return Failure(ErrorCode::ToolUnavailable,
                               "Asset management is unavailable for this host");
            }
            if (!arguments.contains("path") || !arguments["path"].is_string()) {
                return Failure(ErrorCode::InvalidArguments, "A material path is required");
            }

            std::filesystem::path absolute;
            std::string portable;
            std::string error;
            if (!ResolveMaterialPath(*assets, arguments["path"].get<std::string>(), absolute, portable,
                                     error)) {
                return Failure(ErrorCode::InvalidArguments, error);
            }
            std::error_code existsError;
            if (!std::filesystem::exists(absolute, existsError)) {
                return Failure(ErrorCode::InvalidArguments,
                               "Material not found: " + arguments["path"].get<std::string>());
            }

            auto& registry = resolved->scene->GetRegistry();
            if (!registry.all_of<MeshRendererComponent>(resolved->handle)) {
                return Failure(ErrorCode::ComponentMissing,
                               "Entity does not have a MeshRenderer component to assign material slots");
            }
            auto& renderer = registry.get<MeshRendererComponent>(resolved->handle);
            const int slotCount = std::max(renderer.submeshCount, 1);
            const std::int64_t slot = arguments.value("slot", static_cast<std::int64_t>(0));
            if (slot < 0 || slot >= slotCount) {
                return Failure(ErrorCode::PropertyOutOfRange,
                               "slot " + std::to_string(slot) + " is out of range for " +
                                   std::to_string(slotCount) + " material slot(s)");
            }
            const auto slotIndex = static_cast<std::size_t>(slot);
            if (renderer.appliedMaterialPaths.size() <= slotIndex) {
                renderer.appliedMaterialPaths.resize(slotIndex + 1);
            }
            if (renderer.materialIndices.size() <= slotIndex) {
                renderer.materialIndices.resize(slotIndex + 1, -1);
            }

            ToolResult mutationFailure;
            if (!BeginMutation(context, "Assign Material", mutationFailure)) return mutationFailure;
            renderer.appliedMaterialPaths[slotIndex] = portable;
            renderer.materialIndices[slotIndex] = -1;
            PrefabOverrideSystem::SyncEntityOverrides(
                *resolved->scene, Entity(resolved->handle, resolved->scene));
            context.Backend().CompleteEditorMutation(false);

            Json value = {{"assigned", true},
                          {"material", {{"path", portable}, {"type", "material"}}},
                          {"slot", slot}};
            value["entity"] = context.Entities().Bind(*resolved->scene, resolved->handle).value;
            return ToolResult::Success(std::move(value));
        }, true));
}

} // namespace Hephaestus::Automation

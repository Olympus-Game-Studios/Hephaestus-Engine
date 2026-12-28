// Universal materials A4.1-A4.3: the one `.hematerial` reader against the two readers it replaced (the editor's
// MaterialAssetSerializer and the renderer's own parse, kept below as frozen copies of the pre-A4 code), format
// versions, type diagnostics, the writer, path resolution, the asset library's identities across hot reloads,
// unreadable and deleted files and thousands of assets on disk, and UniversalMaterial lowering: canonical values,
// defaults, lossless lowering of every material found, extensions, preserved data and determinism. No GPU needed.
//
// usage: UniversalMaterialTests <repo root> [extra material folder...]
// Every .hematerial under assets/tests, the test fixtures and each extra folder is read by all three readers.
#include "Assets/CompiledMaterialShader.h"
#include "Material/MaterialAsset.h"
#include "Material/MaterialAssetLibrary.h"
#include "Material/MaterialStore.h"
#include "Material/UniversalMaterial.h"
#include "UI/MaterialEditor/MaterialAssetSerializer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace Hephaestus;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "[FAIL] " << __func__ << ":" << __LINE__ << ": " #cond "\n"; \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

// ── Frozen pre-A4 readers (reference behavior; do not update) ────────────────

/// EngineFrameRenderer::loadMaterialFromPath before A4, from the parsed JSON on. Throws where it threw.
MaterialComponent LegacyRendererRead(const json& j)
{
    MaterialComponent loadedMaterial;
    if (j.contains("albedo") && j["albedo"].is_array() && j["albedo"].size() >= 3) {
        loadedMaterial.albedo.x = j["albedo"][0].get<float>();
        loadedMaterial.albedo.y = j["albedo"][1].get<float>();
        loadedMaterial.albedo.z = j["albedo"][2].get<float>();
    }
    if (j.contains("metallic")) loadedMaterial.metallic = j["metallic"].get<float>();
    if (j.contains("roughness")) loadedMaterial.roughness = j["roughness"].get<float>();
    if (j.contains("ao")) loadedMaterial.ao = j["ao"].get<float>();
    if (j.contains("emissive") && j["emissive"].is_array() && j["emissive"].size() >= 3) {
        loadedMaterial.emissive.x = j["emissive"][0].get<float>();
        loadedMaterial.emissive.y = j["emissive"][1].get<float>();
        loadedMaterial.emissive.z = j["emissive"][2].get<float>();
    }
    if (j.contains("emissiveStrength")) loadedMaterial.emissiveStrength = j["emissiveStrength"].get<float>();
    if (j.contains("reflectionStrength")) loadedMaterial.reflectionStrength = j["reflectionStrength"].get<float>();
    if (j.contains("specular")) loadedMaterial.specular = j["specular"].get<float>();
    if (j.contains("opacity")) loadedMaterial.opacity = j["opacity"].get<float>();
    if (j.contains("opacityMask")) loadedMaterial.opacityMask = j["opacityMask"].get<float>();
    if (j.contains("refraction")) loadedMaterial.refraction = j["refraction"].get<float>();
    if (j.contains("blendMode") && j["blendMode"].is_string()) {
        loadedMaterial.blendMode = MaterialBlendModeFromName(j["blendMode"].get<std::string>());
    }
    if (j.contains("useAlbedoTexture")) loadedMaterial.useAlbedoTexture = j["useAlbedoTexture"].get<bool>();
    if (j.contains("albedoTexturePath")) loadedMaterial.albedoTexturePath = j["albedoTexturePath"].get<std::string>();
    if (j.contains("useNormalTexture")) loadedMaterial.useNormalTexture = j["useNormalTexture"].get<bool>();
    if (j.contains("normalTexturePath")) loadedMaterial.normalTexturePath = j["normalTexturePath"].get<std::string>();
    if (j.contains("useRoughnessTexture")) loadedMaterial.useRoughnessTexture = j["useRoughnessTexture"].get<bool>();
    if (j.contains("roughnessTexturePath")) loadedMaterial.roughnessTexturePath = j["roughnessTexturePath"].get<std::string>();
    if (j.contains("useMetallicTexture")) loadedMaterial.useMetallicTexture = j["useMetallicTexture"].get<bool>();
    if (j.contains("metallicTexturePath")) loadedMaterial.metallicTexturePath = j["metallicTexturePath"].get<std::string>();
    if (j.contains("useAoTexture")) loadedMaterial.useAoTexture = j["useAoTexture"].get<bool>();
    if (j.contains("aoTexturePath")) loadedMaterial.aoTexturePath = j["aoTexturePath"].get<std::string>();
    loadedMaterial.roughnessChannel = j.value("roughnessChannel", 0u) & 3u;
    loadedMaterial.metallicChannel = j.value("metallicChannel", 0u) & 3u;
    loadedMaterial.aoChannel = j.value("aoChannel", 0u) & 3u;
    if (j.contains("useWorldAlignedTexture")) loadedMaterial.useWorldAlignedTexture = j["useWorldAlignedTexture"].get<bool>();
    if (j.contains("worldTextureScale")) loadedMaterial.worldTextureScale = j["worldTextureScale"].get<float>();
    return loadedMaterial;
}

void ParseVec3(const json& value, Vec3& out)
{
    if (!value.is_array() || value.size() < 3) return;
    if (value[0].is_number()) out.x = value[0].get<float>();
    if (value[1].is_number()) out.y = value[1].get<float>();
    if (value[2].is_number()) out.z = value[2].get<float>();
}

/// MaterialEditor::LoadMaterialAssetCompat before A4, its surface values (the graph part is unchanged).
MaterialComponent LegacyEditorRead(const json& root)
{
    MaterialComponent outMaterial;
    if (root.contains("albedo")) ParseVec3(root["albedo"], outMaterial.albedo);
    if (root.contains("metallic") && root["metallic"].is_number()) outMaterial.metallic = root["metallic"].get<float>();
    if (root.contains("roughness") && root["roughness"].is_number()) outMaterial.roughness = root["roughness"].get<float>();
    if (root.contains("ao") && root["ao"].is_number()) outMaterial.ao = root["ao"].get<float>();
    if (root.contains("emissive")) ParseVec3(root["emissive"], outMaterial.emissive);
    if (root.contains("emissiveStrength") && root["emissiveStrength"].is_number()) outMaterial.emissiveStrength = root["emissiveStrength"].get<float>();
    if (root.contains("reflectionStrength") && root["reflectionStrength"].is_number()) outMaterial.reflectionStrength = root["reflectionStrength"].get<float>();
    if (root.contains("specular") && root["specular"].is_number()) outMaterial.specular = root["specular"].get<float>();
    if (root.contains("opacity") && root["opacity"].is_number()) outMaterial.opacity = root["opacity"].get<float>();
    if (root.contains("opacityMask") && root["opacityMask"].is_number()) outMaterial.opacityMask = root["opacityMask"].get<float>();
    if (root.contains("refraction") && root["refraction"].is_number()) outMaterial.refraction = root["refraction"].get<float>();
    if (root.contains("blendMode") && root["blendMode"].is_string()) {
        outMaterial.blendMode = MaterialBlendModeFromName(root["blendMode"].get<std::string>());
    }
    if (root.contains("useAlbedoTexture") && root["useAlbedoTexture"].is_boolean()) outMaterial.useAlbedoTexture = root["useAlbedoTexture"].get<bool>();
    if (root.contains("albedoTexturePath") && root["albedoTexturePath"].is_string()) outMaterial.albedoTexturePath = root["albedoTexturePath"].get<std::string>();
    if (root.contains("useNormalTexture") && root["useNormalTexture"].is_boolean()) outMaterial.useNormalTexture = root["useNormalTexture"].get<bool>();
    if (root.contains("normalTexturePath") && root["normalTexturePath"].is_string()) outMaterial.normalTexturePath = root["normalTexturePath"].get<std::string>();
    if (root.contains("useRoughnessTexture") && root["useRoughnessTexture"].is_boolean()) outMaterial.useRoughnessTexture = root["useRoughnessTexture"].get<bool>();
    if (root.contains("roughnessTexturePath") && root["roughnessTexturePath"].is_string()) outMaterial.roughnessTexturePath = root["roughnessTexturePath"].get<std::string>();
    if (root.contains("useMetallicTexture") && root["useMetallicTexture"].is_boolean()) outMaterial.useMetallicTexture = root["useMetallicTexture"].get<bool>();
    if (root.contains("metallicTexturePath") && root["metallicTexturePath"].is_string()) outMaterial.metallicTexturePath = root["metallicTexturePath"].get<std::string>();
    if (root.contains("useAoTexture") && root["useAoTexture"].is_boolean()) outMaterial.useAoTexture = root["useAoTexture"].get<bool>();
    if (root.contains("aoTexturePath") && root["aoTexturePath"].is_string()) outMaterial.aoTexturePath = root["aoTexturePath"].get<std::string>();
    if (root.contains("useWorldAlignedTexture") && root["useWorldAlignedTexture"].is_boolean()) outMaterial.useWorldAlignedTexture = root["useWorldAlignedTexture"].get<bool>();
    for (auto [key, channel] : {std::pair{"roughnessChannel", &outMaterial.roughnessChannel},
                                std::pair{"metallicChannel", &outMaterial.metallicChannel},
                                std::pair{"aoChannel", &outMaterial.aoChannel}}) {
        if (root.contains(key) && root[key].is_number_unsigned()) *channel = root[key].get<uint32_t>() & 3u;
    }
    if (root.contains("worldTextureScale") && root["worldTextureScale"].is_number()) outMaterial.worldTextureScale = root["worldTextureScale"].get<float>();
    return outMaterial;
}

// ── Helpers ──────────────────────────────────────────────────────────────────

/// Names of the fields that differ ("" when every field is equal, bit for bit for floats' values).
std::string Differences(const MaterialComponent& a, const MaterialComponent& b)
{
    std::string out;
    auto f = [&](const char* name, bool same) {
        if (!same) out += std::string(out.empty() ? "" : ", ") + name;
    };
    auto v = [](const Vec3& x, const Vec3& y) { return x.x == y.x && x.y == y.y && x.z == y.z; };
    f("albedo", v(a.albedo, b.albedo));
    f("metallic", a.metallic == b.metallic);
    f("roughness", a.roughness == b.roughness);
    f("ao", a.ao == b.ao);
    f("emissive", v(a.emissive, b.emissive));
    f("emissiveStrength", a.emissiveStrength == b.emissiveStrength);
    f("emissiveLight", a.emissiveLight == b.emissiveLight);
    f("reflectionStrength", a.reflectionStrength == b.reflectionStrength);
    f("specular", a.specular == b.specular);
    f("opacity", a.opacity == b.opacity);
    f("opacityMask", a.opacityMask == b.opacityMask);
    f("refraction", a.refraction == b.refraction);
    f("blendMode", a.blendMode == b.blendMode);
    f("useAlbedoTexture", a.useAlbedoTexture == b.useAlbedoTexture);
    f("albedoTexturePath", a.albedoTexturePath == b.albedoTexturePath);
    f("useNormalTexture", a.useNormalTexture == b.useNormalTexture);
    f("normalTexturePath", a.normalTexturePath == b.normalTexturePath);
    f("useRoughnessTexture", a.useRoughnessTexture == b.useRoughnessTexture);
    f("roughnessTexturePath", a.roughnessTexturePath == b.roughnessTexturePath);
    f("useMetallicTexture", a.useMetallicTexture == b.useMetallicTexture);
    f("metallicTexturePath", a.metallicTexturePath == b.metallicTexturePath);
    f("useAoTexture", a.useAoTexture == b.useAoTexture);
    f("aoTexturePath", a.aoTexturePath == b.aoTexturePath);
    f("roughnessChannel", a.roughnessChannel == b.roughnessChannel);
    f("metallicChannel", a.metallicChannel == b.metallicChannel);
    f("aoChannel", a.aoChannel == b.aoChannel);
    f("useWorldAlignedTexture", a.useWorldAlignedTexture == b.useWorldAlignedTexture);
    f("worldTextureScale", a.worldTextureScale == b.worldTextureScale);
    return out;
}

void WriteText(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::trunc) << text;
}

/// File times move forward explicitly: two writes within the file system's time resolution must still count.
void Touch(const fs::path& path, int seconds)
{
    fs::last_write_time(path, fs::file_time_type::clock::now() + std::chrono::seconds(seconds));
}

/// Every key the format has, none at its default.
json EveryKey()
{
    return json::parse(R"({
        "name": "Everything", "albedo": [0.25, 0.5, 0.75], "metallic": 0.8, "roughness": 0.3, "ao": 0.7,
        "emissive": [1.0, 0.5, 0.0], "emissiveStrength": 4.0, "reflectionStrength": 0.25, "specular": 0.6,
        "opacity": 0.4, "opacityMask": 0.33, "refraction": 0.1, "blendMode": "masked",
        "useAlbedoTexture": true, "albedoTexturePath": "textures/a.png",
        "useNormalTexture": true, "normalTexturePath": "textures/n.png",
        "useRoughnessTexture": true, "roughnessTexturePath": "textures/orm.png",
        "useMetallicTexture": true, "metallicTexturePath": "textures/orm.png",
        "useAoTexture": true, "aoTexturePath": "textures/orm.png",
        "roughnessChannel": 1, "metallicChannel": 2, "aoChannel": 0,
        "useWorldAlignedTexture": true, "worldTextureScale": 2.5,
        "custom": {"keep": true}
    })");
}

// ── Tests ────────────────────────────────────────────────────────────────────

/// Well-formed files: the unified reader, the old editor reader and the old renderer reader agree on every field.
void CompareWithLegacyReaders(const fs::path& repo, const std::vector<fs::path>& extraFolders)
{
    std::vector<std::pair<std::string, json>> cases;
    std::vector<fs::path> folders = {repo / "assets" / "tests", repo / "engine" / "Tests" / "Fixtures"};
    folders.insert(folders.end(), extraFolders.begin(), extraFolders.end());
    for (const fs::path& folder : folders) {
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (it->path().extension() != ".hematerial") continue;
            std::ifstream in(it->path());
            cases.emplace_back(it->path().generic_string(), json::parse(in));
        }
    }
    CHECK(cases.size() >= 5); // the repository's fixtures were found
    cases.emplace_back("every key", EveryKey());
    cases.emplace_back("empty object", json::object());
    for (const char* mode : {"opaque", "alphaBlend", "additive", "masked"}) {
        cases.emplace_back(std::string("blend ") + mode, json{{"blendMode", mode}});
    }
    // As ModelMaterialImport writes them (a subset of keys; the rest keep their defaults).
    cases.emplace_back("model import", json::parse(R"({"albedo": [0.8, 0.8, 0.8], "metallic": 1.0, "roughness": 0.2,
        "ao": 1.0, "emissive": [0, 0, 0], "emissiveStrength": 0.0, "opacity": 1.0, "useAlbedoTexture": true,
        "albedoTexturePath": "Models/x_BaseColor.png", "useNormalTexture": false, "normalTexturePath": "",
        "useRoughnessTexture": true, "roughnessTexturePath": "Models/x_ORM.png", "roughnessChannel": 1,
        "useMetallicTexture": true, "metallicTexturePath": "Models/x_ORM.png", "metallicChannel": 2,
        "useAoTexture": false, "aoTexturePath": ""})"));
    // As the editor saves them.
    {
        MaterialAssetDocument everything;
        std::string error;
        CHECK(ParseMaterialAsset(EveryKey(), everything, error));
        json saved = json::object();
        StoreMaterialAssetValues(everything.material, "Saved", saved);
        cases.emplace_back("editor save", saved);
    }

    int compared = 0;
    for (const auto& [name, root] : cases) {
        MaterialAssetDocument document;
        std::string error;
        const bool ok = ParseMaterialAsset(root, document, error);
        CHECK(ok);
        if (!ok) continue;
        CHECK(document.warnings.empty());
        const std::string editor = Differences(document.material, LegacyEditorRead(root));
        const std::string renderer = Differences(document.material, LegacyRendererRead(root));
        if (!editor.empty() || !renderer.empty()) {
            std::cerr << "[FAIL] " << name << ": editor differs in {" << editor << "}, renderer differs in {"
                      << renderer << "}\n";
            ++g_failures;
        }
        ++compared;
    }
    std::cout << "compared " << compared << " materials with both pre-A4 readers\n";
}

/// Malformed values: the unified reader keeps the default and warns (the old editor reader kept the default
/// silently; the old renderer reader threw, or read a few of them differently, as listed).
void MalformedValues()
{
    struct Case {
        const char* json;
        const char* legacyRenderer; ///< "throws", or the fields it read differently
    };
    const Case cases[] = {
        {R"({"metallic": "high"})", "throws"},
        {R"({"albedoTexturePath": 3})", "throws"},
        {R"({"useAlbedoTexture": 1})", "throws"},
        {R"({"albedo": [1, "a", 1]})", "throws"},
        {R"({"metallic": true})", "metallic"},          // a boolean read as 1
        {R"({"roughnessChannel": -1})", "roughnessChannel"}, // wrapped to 3
        {R"({"roughnessChannel": 1.7})", "roughnessChannel"}, // truncated to 1
        {R"({"worldTextureScale": null})", "throws"},
    };
    for (const Case& c : cases) {
        const json root = json::parse(c.json);
        MaterialAssetDocument document;
        std::string error;
        CHECK(ParseMaterialAsset(root, document, error));
        CHECK(!document.warnings.empty());
        CHECK(Differences(document.material, LegacyEditorRead(root)).empty());
        CHECK(Differences(document.material, MaterialComponent()).empty());
        std::string renderer;
        try {
            renderer = Differences(document.material, LegacyRendererRead(root));
        } catch (const std::exception&) {
            renderer = "throws";
        }
        if (renderer != c.legacyRenderer) {
            std::cerr << "[FAIL] " << c.json << ": old renderer reader " << renderer << ", expected "
                      << c.legacyRenderer << "\n";
            ++g_failures;
        }
    }
    // A channel above 3 is read modulo 4, as both old readers did, with a warning now.
    MaterialAssetDocument document;
    std::string error;
    CHECK(ParseMaterialAsset(json{{"aoChannel", 6}}, document, error) && document.material.aoChannel == 2);
    CHECK(document.warnings.size() == 1);
    // An unknown blend mode is opaque, as before, and reported.
    CHECK(ParseMaterialAsset(json{{"blendMode", "glass"}}, document, error));
    CHECK(document.material.blendMode == MaterialBlendMode::Opaque && document.warnings.size() == 1);
    // A root that is not an object is an error (the old renderer reader drew it as the default material).
    CHECK(!ParseMaterialAsset(json::array(), document, error) && !error.empty());
}

void FormatVersions()
{
    MaterialAssetDocument document;
    std::string error;
    CHECK(ParseMaterialAsset(json::object(), document, error) && document.formatVersion == 1);
    CHECK(ParseMaterialAsset(json{{"formatVersion", 1}, {"metallic", 0.5}}, document, error));
    CHECK(document.formatVersion == 1 && document.material.metallic == 0.5f && document.warnings.empty());
    // A newer format is refused, not read in part (a resave would drop what this build does not know).
    CHECK(!ParseMaterialAsset(json{{"formatVersion", kMaterialAssetFormatVersion + 1}}, document, error));
    CHECK(error.find("newer") != std::string::npos);
    CHECK(ParseMaterialAsset(json{{"formatVersion", "one"}}, document, error));
    CHECK(document.formatVersion == 1 && document.warnings.size() == 1);
}

/// Saving writes every value under the keys the reader reads, keeps unknown keys and the graph, and needs no other
/// defaults than MaterialComponent's.
void WriterRoundTrip()
{
    MaterialAssetDocument everything;
    std::string error;
    CHECK(ParseMaterialAsset(EveryKey(), everything, error));
    json root = everything.root;
    root["graph"] = json{{"nodes", json::array()}, {"links", json::array()}};
    MaterialComponent edited = everything.material;
    edited.roughness = 0.95f;
    edited.blendMode = MaterialBlendMode::Opaque;
    edited.metallicChannel = 0;
    StoreMaterialAssetValues(edited, "Edited", root);
    CHECK(!root.contains("blendMode") && !root.contains("metallicChannel")); // defaults are not written
    CHECK(root["custom"]["keep"] == true && root.contains("graph"));
    MaterialAssetDocument back;
    CHECK(ParseMaterialAsset(root, back, error));
    CHECK(Differences(back.material, edited).empty() && back.name == "Edited" && back.Graph());
    // Lightmaps and layers: written only when used, read back as written, removed again; malformed ones are reported.
    MaterialComponent layered = edited;
    layered.useLightmap = true;
    layered.lightmapTexturePath = "textures/lightmap.png";
    layered.layers.resize(2);
    layered.layers[0].frames = {"textures/a.png", "textures/b.png"};
    layered.layers[0].frameRate = 4.0f;
    layered.layers[1].source = MaterialLayer::Source::Lightmap;
    CHECK(!root.contains("useLightmap") && !root.contains("layers"));
    json layeredRoot = root;
    StoreMaterialAssetValues(layered, "Edited", layeredRoot);
    CHECK(ParseMaterialAsset(layeredRoot, back, error) && back.warnings.empty());
    CHECK(back.material.useLightmap && back.material.lightmapTexturePath == "textures/lightmap.png" &&
          back.material.layers == layered.layers);
    CHECK(LowerMaterialAsset(back).preserved == LowerMaterialAsset(everything).preserved); // known keys, not unknown data
    StoreMaterialAssetValues(edited, "Edited", layeredRoot);
    CHECK(!layeredRoot.contains("useLightmap") && !layeredRoot.contains("lightmapTexturePath") && !layeredRoot.contains("layers"));
    layeredRoot["layers"] = json::array({json{{"src", "nonsense"}}});
    CHECK(ParseMaterialAsset(layeredRoot, back, error) && back.material.layers.empty() && back.warnings.size() == 1);
    // reflectionStrength is written only when set or already present.
    json fresh = json::object();
    StoreMaterialAssetValues(MaterialComponent(), "Plain", fresh);
    CHECK(!fresh.contains("reflectionStrength"));
    // The editor's serializer reads through the same reader.
    const fs::path dir = fs::temp_directory_path() / "hephaestus_universal_material_writer";
    fs::create_directories(dir);
    CHECK(WriteMaterialAssetFile(dir / "e.hematerial", root, error));
    MaterialComponent viaEditor;
    std::string displayName;
    MaterialEditor::Graph graph;
    CHECK(MaterialEditor::LoadMaterialAssetCompat(dir / "e.hematerial", viaEditor, displayName, graph, error));
    CHECK(Differences(viaEditor, edited).empty() && displayName == "Edited");
    fs::remove_all(dir);
}

void PathResolution()
{
    const fs::path root = fs::temp_directory_path() / "hephaestus_universal_material_paths";
    fs::remove_all(root);
    WriteText(root / "assets" / "m" / "a.hematerial", "{}");
    WriteText(root / "b.hematerial", "{}");
    const std::string r = root.string();
    CHECK(ResolveMaterialAssetPath(r, "m/a.hematerial") == (root / "assets" / "m" / "a.hematerial").lexically_normal());
    CHECK(ResolveMaterialAssetPath(r, "b.hematerial") == (root / "b.hematerial").lexically_normal());
    CHECK(ResolveMaterialAssetPath(r, "missing.hematerial") == fs::path("missing.hematerial"));
    const fs::path absolute = root / "b.hematerial";
    CHECK(ResolveMaterialAssetPath("elsewhere", absolute.string()) == absolute.lexically_normal());
    fs::remove_all(root);
}

/// The asset library: one identity per asset file, kept across reloads (new revision); unreadable and deleted files
/// load as nothing without losing the identity records still hold.
void AssetLibrary()
{
    const fs::path root = fs::temp_directory_path() / "hephaestus_universal_material_library";
    fs::remove_all(root);
    const fs::path file = root / "assets" / "materials" / "Brick.hematerial";
    WriteText(file, R"({"name": "Brick", "albedo": [0.5, 0.2, 0.1]})");
    auto store = std::make_shared<MaterialStore>();
    {
        MaterialAssetLibrary library(store);
        library.SetProjectRoot(root.string());
        using Load = MaterialAssetLibrary::LoadResult;
        Load result;
        const MaterialAssetLibrary::Asset* brick = library.Load("materials/Brick.hematerial", &result);
        CHECK(brick && result == Load::Loaded && store->Kind(brick->id) == MaterialKind::Asset);
        CHECK(brick->values.albedo.x == 0.5f && brick->name == "Brick" && store->Values(brick->id) == &brick->values);
        const MaterialId id = brick->id;
        const uint64_t revision = store->Revision(id);
        CHECK(library.Load("materials/Brick.hematerial", &result) == brick && result == Load::Unchanged);
        CHECK(library.Load(file.string(), &result) == brick); // the same file by its absolute path
        CHECK(library.Find(id) == brick);

        // Hot reload: same asset, same id, new values and revision.
        WriteText(file, R"({"name": "Brick", "albedo": [0.9, 0.2, 0.1]})");
        Touch(file, 2);
        CHECK(library.Load("materials/Brick.hematerial", &result) == brick && result == Load::Reloaded);
        CHECK(brick->id == id && brick->values.albedo.x == 0.9f && store->Revision(id) > revision);

        // A compiled graph written beside it reloads it too (the renderer then reads the program again).
        WriteText(CompiledMaterialShaderPath(file), "not a real shader");
        CHECK(library.Load("materials/Brick.hematerial", &result) == brick && result == Load::Reloaded);
        CHECK(brick->shaderTime != fs::file_time_type{});

        // An unreadable version loads as nothing, once; the identity and its last values stay for whoever holds them.
        WriteText(file, "{ not json");
        Touch(file, 4);
        CHECK(library.Load("materials/Brick.hematerial", &result) == nullptr && result == Load::Missing);
        CHECK(library.Load("materials/Brick.hematerial", &result) == nullptr);
        CHECK(store->IsValid(id) && library.Find(id) && library.Find(id)->values.albedo.x == 0.9f);
        WriteText(file, R"({"albedo": [0.1, 0.2, 0.1]})");
        Touch(file, 6);
        CHECK(library.Load("materials/Brick.hematerial", &result) == brick && result == Load::Reloaded);
        CHECK(brick->id == id && brick->values.albedo.x == 0.1f && brick->name == "Brick"); // name from the stem

        // A newer format is refused the same way.
        WriteText(file, R"({"formatVersion": 99})");
        Touch(file, 8);
        CHECK(library.Load("materials/Brick.hematerial") == nullptr && store->IsValid(id));

        // A deleted file loads as nothing; the identity stays valid until the library forgets it.
        fs::remove(file);
        CHECK(library.Load("materials/Brick.hematerial") == nullptr && store->IsValid(id));
        CHECK(library.Load("materials/Never.hematerial") == nullptr);

        // Another file is another material, even with equal values.
        WriteText(root / "assets" / "materials" / "A.hematerial", "{}");
        WriteText(root / "assets" / "materials" / "B.hematerial", "{}");
        const MaterialAssetLibrary::Asset* a = library.Load("materials/A.hematerial");
        const MaterialAssetLibrary::Asset* b = library.Load("materials/B.hematerial");
        CHECK(a && b && !(a->id == b->id));
        CHECK(store->LiveCount() == 3);

        library.Clear();
        CHECK(store->LiveCount() == 0 && !store->IsValid(id));
        CHECK(library.Load("materials/A.hematerial", &result) && result == Load::Loaded);
    }
    CHECK(store->LiveCount() == 0); // the library gives its identities back when it goes
    fs::remove_all(root);
}


// ── A4.3: universal material lowering ────────────────────────────────────────

/// Every .hematerial under the repository's test folders and the extra folders.
std::vector<std::pair<std::string, json>> MaterialFiles(const fs::path& repo, const std::vector<fs::path>& extraFolders)
{
    std::vector<std::pair<std::string, json>> files;
    std::vector<fs::path> folders = {repo / "assets" / "tests", repo / "engine" / "Tests" / "Fixtures"};
    folders.insert(folders.end(), extraFolders.begin(), extraFolders.end());
    for (const fs::path& folder : folders) {
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (it->path().extension() != ".hematerial") continue;
            std::ifstream in(it->path());
            files.emplace_back(it->path().generic_string(), json::parse(in));
        }
    }
    return files;
}

/// What the Standard renderer reads from a material (buildMaterialData and the shaders): a texture counts only when
/// enabled with a path, and its channel only then.
MaterialComponent StandardInputs(const MaterialComponent& m)
{
    MaterialComponent out = m;
    auto texture = [](bool& use, std::string& path, uint32_t* channel) {
        use = use && !path.empty();
        if (!use) {
            path.clear();
            if (channel) *channel = 0;
        }
    };
    texture(out.useAlbedoTexture, out.albedoTexturePath, nullptr);
    texture(out.useNormalTexture, out.normalTexturePath, nullptr);
    texture(out.useRoughnessTexture, out.roughnessTexturePath, &out.roughnessChannel);
    texture(out.useMetallicTexture, out.metallicTexturePath, &out.metallicChannel);
    texture(out.useAoTexture, out.aoTexturePath, &out.aoChannel);
    return out;
}

/// The Standard inputs a universal material describes: the inverse of lowering for everything Standard draws.
MaterialComponent RaiseToStandard(const UniversalMaterial& u)
{
    const UniversalSurface& s = u.surface;
    MaterialComponent m;
    m.albedo = Vec3(s.baseColor.x, s.baseColor.y, s.baseColor.z);
    m.metallic = s.metallic;
    m.roughness = s.roughness;
    m.ao = s.occlusion;
    m.specular = s.specular;
    m.emissive = Vec3(s.emissionColor.x, s.emissionColor.y, s.emissionColor.z);
    m.emissiveStrength = s.emissionIntensity;
    m.opacity = s.opacity;
    m.opacityMask = s.alphaCutoff;
    const MaterialBlendMode modes[] = {MaterialBlendMode::Opaque, MaterialBlendMode::Masked,
                                       MaterialBlendMode::AlphaBlend, MaterialBlendMode::Additive};
    m.blendMode = modes[static_cast<int>(s.coverage)];
    auto texture = [](const std::optional<MaterialTexture>& t, bool& use, std::string& path, uint32_t* channel) {
        use = t.has_value();
        if (!t) return;
        path = t->path;
        if (channel) *channel = static_cast<uint32_t>(t->read) - static_cast<uint32_t>(MaterialTextureRead::R);
    };
    texture(s.baseColorTexture, m.useAlbedoTexture, m.albedoTexturePath, nullptr);
    texture(s.normalTexture, m.useNormalTexture, m.normalTexturePath, nullptr);
    texture(s.roughnessTexture, m.useRoughnessTexture, m.roughnessTexturePath, &m.roughnessChannel);
    texture(s.metallicTexture, m.useMetallicTexture, m.metallicTexturePath, &m.metallicChannel);
    texture(s.occlusionTexture, m.useAoTexture, m.aoTexturePath, &m.aoChannel);
    m.useWorldAlignedTexture = s.uv.source == MaterialUvSource::WorldAligned;
    m.worldTextureScale = s.uv.worldScale;
    if (const MaterialExtension* e = u.FindExtension(kStandardEnvironmentReflection)) {
        m.reflectionStrength = e->values.at("strength").get<float>();
    }
    if (const MaterialExtension* e = u.FindExtension(kStandardEmissiveLight)) m.emissiveLight = e->values.at("strength").get<float>();
    if (const MaterialExtension* e = u.FindExtension(kHephaestusRefraction)) m.refraction = e->values.at("value").get<float>();
    return m;
}

MaterialAssetDocument Parse(const json& root)
{
    MaterialAssetDocument document;
    std::string error;
    CHECK(ParseMaterialAsset(root, document, error));
    return document;
}

/// Every field of a material with every key set, and the defaults of an empty one.
void LoweringCanonicalValues()
{
    std::vector<std::string> notes;
    const UniversalMaterial u = LowerMaterialAsset(Parse(EveryKey()), &notes);
    const UniversalSurface& s = u.surface;
    CHECK(u.version == kUniversalMaterialVersion && u.sourceFormatVersion == 1);
    CHECK((s.baseColor == MaterialRgb{0.25f, 0.5f, 0.75f}));
    CHECK((s.baseColorTexture == MaterialTexture{"textures/a.png", MaterialColorSpace::Srgb, MaterialTextureRead::Rgba, {}}));
    CHECK((s.normalTexture == MaterialTexture{"textures/n.png", MaterialColorSpace::Linear, MaterialTextureRead::Rgb, {}}));
    CHECK(s.metallic == 0.8f && s.metallicTexture && s.metallicTexture->read == MaterialTextureRead::B &&
          s.metallicTexture->colorSpace == MaterialColorSpace::Linear && s.metallicTexture->path == "textures/orm.png");
    CHECK(s.roughness == 0.3f && s.roughnessTexture && s.roughnessTexture->read == MaterialTextureRead::G);
    CHECK(s.occlusion == 0.7f && s.occlusionTexture && s.occlusionTexture->read == MaterialTextureRead::R);
    CHECK(s.specular == 0.6f && (s.emissionColor == MaterialRgb{1.0f, 0.5f, 0.0f}) && s.emissionIntensity == 4.0f);
    CHECK(s.coverage == MaterialCoverage::Masked && s.opacity == 0.4f && s.alphaCutoff == 0.33f);
    CHECK(s.uv.source == MaterialUvSource::WorldAligned && s.uv.worldScale == 2.5f);
    CHECK((s.baseColorTexture->sampler == MaterialSampler{MaterialFilter::Anisotropic, MaterialWrap::Repeat}));
    // Standard-only and reserved fields as extensions, sorted by id; the unknown key kept verbatim.
    CHECK(u.extensions.size() == 2 && u.extensions[0].id == kHephaestusRefraction &&
          u.extensions[1].id == kStandardEnvironmentReflection);
    CHECK(u.extensions[0].values["value"].get<float>() == 0.1f && u.extensions[1].values["strength"].get<float>() == 0.25f);
    CHECK(!u.extensions[0].required && !u.extensions[1].required);
    CHECK(u.preserved == json({{"custom", {{"keep", true}}}}));
    CHECK(notes.size() == 2); // refraction is reserved; "custom" is kept without interpretation
    CHECK(u.requirements.required == (MaterialFeature::BaseColorTexture | MaterialFeature::WorldAlignedUv |
                                      MaterialFeature::Emission | MaterialFeature::Masked));
    CHECK(u.requirements.optional == (MaterialFeature::NormalMap | MaterialFeature::ScalarMaps));
    CHECK(u.Portable() && u.requirements.rendererSpecific.empty());

    // The universal defaults are MaterialComponent's: an empty material lowers to a default UniversalMaterial.
    notes.clear();
    CHECK(LowerMaterial(MaterialComponent(), &notes) == UniversalMaterial());
    CHECK(LowerMaterialAsset(Parse(json::object()), &notes) == UniversalMaterial() && notes.empty());
    CHECK(UniversalMaterial().requirements.required == 0 && UniversalMaterial().Portable());

    // Coverage modes, and what they require.
    const std::pair<const char*, MaterialCoverage> modes[] = {{"opaque", MaterialCoverage::Opaque},
                                                              {"masked", MaterialCoverage::Masked},
                                                              {"alphaBlend", MaterialCoverage::Blended},
                                                              {"additive", MaterialCoverage::Additive},
                                                              {"multiply", MaterialCoverage::Multiply},
                                                              {"multiply2x", MaterialCoverage::Multiply2x}};
    for (const auto& [name, coverage] : modes) {
        const UniversalMaterial m = LowerMaterialAsset(Parse(json{{"blendMode", name}}));
        CHECK(m.surface.coverage == coverage);
        const uint32_t bit = coverage == MaterialCoverage::Masked     ? uint32_t(MaterialFeature::Masked)
                             : coverage == MaterialCoverage::Blended  ? uint32_t(MaterialFeature::Blended)
                             : coverage == MaterialCoverage::Additive ? uint32_t(MaterialFeature::Additive)
                             : coverage != MaterialCoverage::Opaque   ? uint32_t(MaterialFeature::MultiplyBlend)
                                                                      : 0u;
        CHECK(m.requirements.required == bit);
    }

    // Lightmaps and layers are part of the surface; layers past the limit are dropped with a note.
    notes.clear();
    MaterialComponent baked;
    baked.useLightmap = true;
    baked.lightmapTexturePath = "textures/lightmap.png";
    baked.layers.resize(kMaxMaterialLayers + 1);
    const UniversalMaterial bakedLowered = LowerMaterial(baked, &notes);
    CHECK(bakedLowered.surface.lightmap && bakedLowered.surface.layers.size() == kMaxMaterialLayers && notes.size() == 1);
    CHECK(bakedLowered.requirements.Has(MaterialFeature::Lightmap) && bakedLowered.requirements.Has(MaterialFeature::Layers));

    // A texture enabled without a path is drawn without it, and says so; a disabled one is not read at all.
    notes.clear();
    MaterialComponent half;
    half.useNormalTexture = true;
    half.albedoTexturePath = "textures/kept-but-off.png";
    const UniversalMaterial h = LowerMaterial(half, &notes);
    CHECK(!h.surface.normalTexture && !h.surface.baseColorTexture && notes.size() == 1);
    CHECK(!h.requirements.Has(MaterialFeature::NormalMap) && !h.requirements.Has(MaterialFeature::BaseColorTexture));
    // Emission needs both a colour and an intensity; an opaque material below its cutoff is flagged.
    MaterialComponent glow;
    glow.emissive = Vec3(1, 0, 0);
    CHECK(!LowerMaterial(glow).requirements.Has(MaterialFeature::Emission));
    glow.emissiveStrength = 2.0f;
    CHECK(LowerMaterial(glow).requirements.Has(MaterialFeature::Emission));
    // How much it lights its surroundings: stored only when it does, and it reaches the renderer as an extension.
    json glowing = json::object();
    StoreMaterialAssetValues(glow, "Glow", glowing);
    CHECK(!glowing.contains("emissiveLight") && !LowerMaterial(glow).FindExtension(kStandardEmissiveLight));
    glow.emissiveLight = 1.5f;
    StoreMaterialAssetValues(glow, "Glow", glowing);
    CHECK(Differences(Parse(glowing).material, glow).empty() && Parse(glowing).warnings.empty());
    CHECK(LowerMaterial(glow).FindExtension(kStandardEmissiveLight)->values.at("strength").get<float>() == 1.5f);
    notes.clear();
    MaterialComponent cut;
    cut.opacity = 0.2f;
    cut.opacityMask = 0.5f;
    CHECK(LowerMaterial(cut, &notes).surface.opacity == 0.2f && notes.size() == 1);
    // Factors stay as authored (a roughness factor above 1 scales a map); clamps belong to evaluation.
    MaterialComponent rough;
    rough.roughness = 1.5f;
    CHECK(LowerMaterial(rough).surface.roughness == 1.5f);
}

/// Every material found lowers deterministically and without loss of anything the Standard renderer draws, so A4.4
/// can draw from the universal form with identical results.
void LoweringLegacyCompatibility(const fs::path& repo, const std::vector<fs::path>& extraFolders)
{
    std::vector<std::pair<std::string, json>> files = MaterialFiles(repo, extraFolders);
    CHECK(files.size() >= 5);
    files.emplace_back("every key", EveryKey());
    for (const char* mode : {"opaque", "alphaBlend", "additive", "masked"}) {
        files.emplace_back(std::string("blend ") + mode, json{{"blendMode", mode}});
    }
    int graphs = 0;
    for (const auto& [name, root] : files) {
        const MaterialAssetDocument document = Parse(root);
        std::vector<std::string> first, second;
        const UniversalMaterial a = LowerMaterialAsset(document, &first);
        const UniversalMaterial b = LowerMaterialAsset(Parse(json::parse(root.dump())), &second);
        if (!(a == b) || first != second) {
            std::cerr << "[FAIL] " << name << ": lowering is not deterministic\n";
            ++g_failures;
        }
        const std::string lost = Differences(StandardInputs(RaiseToStandard(a)), StandardInputs(document.material));
        if (!lost.empty()) {
            std::cerr << "[FAIL] " << name << ": lowering lost {" << lost << "}\n";
            ++g_failures;
        }
        // Lowering only flattens values: it never adds meaning a value-only lowering would not.
        UniversalMaterial valuesOnly = LowerMaterial(document.material);
        CHECK(a.surface == valuesOnly.surface);
        if (document.Graph()) {
            ++graphs;
            // A graph is portable unless it has custom GLSL nodes (Standard-only) or operations no renderer implements.
            CHECK(a.Portable() == (a.requirements.rendererSpecific.empty() && a.requirements.unsupported.empty()));
            CHECK(a.requirements.Has(MaterialFeature::MaterialGraph));
        } else {
            CHECK(!a.requirements.Has(MaterialFeature::MaterialGraph));
        }
    }
    std::cout << "lowered " << files.size() << " materials (" << graphs << " with graphs) without loss\n";
}

/// Authored extensions, renderer-specific graphs and unknown data survive lowering and a resave.
void LoweringExtensions()
{
    json root = json::parse(R"({
        "reflectionStrength": 0.5,
        "graph": {"nodes": [], "links": []},
        "extensions": {
            "acme.wetness": {"version": 2, "required": true, "values": {"amount": 0.5}},
            "acme.tint": {},
            "nonamespace": {"values": {}},
            "acme.broken": 5,
            "acme.badkey": {"colour": 1},
            "standard.environmentReflection": {"values": {"strength": 9}}
        },
        "studio.notes": "kept"
    })");
    std::vector<std::string> notes;
    const UniversalMaterial u = LowerMaterialAsset(Parse(root), &notes);
    CHECK(u.extensions.size() == 3);
    CHECK(u.extensions[0].id == "acme.tint" && u.extensions[0].version == 1 && !u.extensions[0].required &&
          u.extensions[0].values == json::object());
    CHECK(u.extensions[1].id == "acme.wetness" && u.extensions[1].version == 2 && u.extensions[1].required &&
          u.extensions[1].values == json({{"amount", 0.5}}));
    CHECK(u.extensions[2].id == kStandardEnvironmentReflection && u.extensions[2].values["strength"].get<float>() == 0.5f);
    // Nothing is dropped: malformed and conflicting entries and unknown keys are preserved verbatim, with a note.
    CHECK(u.preserved["extensions"].size() == 4 && u.preserved["extensions"]["acme.broken"] == 5 &&
          u.preserved["extensions"]["standard.environmentReflection"]["values"]["strength"] == 9);
    CHECK(u.preserved["studio.notes"] == "kept" && notes.size() == 5);
    CHECK(!u.Portable()); // an empty (invalid) graph and a required extension
    CHECK(u.requirements.rendererSpecific.empty() && u.requirements.unsupported == std::vector<std::string>{"graph.invalid"});
    // A malformed "graph" or "extensions" value is kept as it is.
    const UniversalMaterial odd = LowerMaterialAsset(Parse(json{{"extensions", 3}}));
    CHECK(odd.extensions.empty() && odd.preserved["extensions"] == 3);

    // A resave through the shared writer keeps extensions and unknown keys, so lowering the file again matches.
    MaterialAssetDocument document = Parse(root);
    StoreMaterialAssetValues(document.material, "Wet", document.root);
    CHECK(LowerMaterialAsset(Parse(document.root)) == u);
    CHECK(IsMaterialAssetKey("extensions") && IsMaterialAssetKey("albedo") && !IsMaterialAssetKey("studio.notes"));
}

/// The library lowers each asset once per file version, beside its values; thousands of distinct assets on disk
/// keep distinct identities and reload independently.
void LibraryLowering()
{
    const fs::path root = fs::temp_directory_path() / "hephaestus_universal_material_lowering";
    fs::remove_all(root);
    auto store = std::make_shared<MaterialStore>();
    MaterialAssetLibrary library(store);
    library.SetProjectRoot(root.string());
    using Load = MaterialAssetLibrary::LoadResult;
    const fs::path file = root / "assets" / "Glass.hematerial";
    WriteText(file, R"({"albedo": [0.2, 0.4, 0.6], "blendMode": "alphaBlend", "opacity": 0.5, "x.y": 1})");
    Load result;
    const MaterialAssetLibrary::Asset* glass = library.Load("Glass.hematerial", &result);
    CHECK(glass && glass->universal.surface.coverage == MaterialCoverage::Blended &&
          glass->universal.surface.baseColor.y == 0.4f && glass->universal.preserved.contains("x.y"));
    CHECK(glass->loweringDiagnostics.size() == 1);
    MaterialAssetDocument read;
    std::string error;
    CHECK(ReadMaterialAsset(file, read, error) && glass->universal == LowerMaterialAsset(read));
    WriteText(file, R"({"albedo": [0.9, 0.4, 0.6]})");
    Touch(file, 2);
    CHECK(library.Load("Glass.hematerial", &result) == glass && result == Load::Reloaded);
    CHECK(glass->universal.surface.baseColor.x == 0.9f && glass->universal.surface.coverage == MaterialCoverage::Opaque);
    CHECK(glass->loweringDiagnostics.empty());

    // Thousands of distinct material files.
    constexpr int kCount = 3000;
    for (int i = 0; i < kCount; ++i) {
        WriteText(root / "assets" / "many" / ("M" + std::to_string(i) + ".hematerial"),
                  "{\"albedo\": [" + std::to_string(i % 100 / 100.0) + ", 0.5, 0.5], \"roughness\": " +
                      std::to_string((i % 7) / 7.0) + "}");
    }
    const auto start = std::chrono::steady_clock::now();
    std::vector<MaterialId> ids;
    for (int i = 0; i < kCount; ++i) {
        const MaterialAssetLibrary::Asset* asset = library.Load("many/M" + std::to_string(i) + ".hematerial", &result);
        CHECK(asset && result == Load::Loaded);
        if (asset) ids.push_back(asset->id);
    }
    const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::vector<MaterialId> sorted = ids;
    std::sort(sorted.begin(), sorted.end(), [](MaterialId a, MaterialId b) { return a.index < b.index; });
    CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end()); // distinct identities, equal values or not
    CHECK(store->LiveCount() == kCount + 1 && library.Count() == kCount + 1);
    const fs::path one = root / "assets" / "many" / "M17.hematerial";
    WriteText(one, R"({"albedo": [1, 0, 0]})");
    Touch(one, 2);
    int reloaded = 0;
    for (int i = 0; i < kCount; ++i) {
        const MaterialAssetLibrary::Asset* asset = library.Load("many/M" + std::to_string(i) + ".hematerial", &result);
        CHECK(asset && asset->id == ids[i]);
        reloaded += result == Load::Reloaded;
    }
    CHECK(reloaded == 1 && library.Find(ids[17])->universal.surface.baseColor.x == 1.0f);
    std::cout << "loaded and lowered " << kCount << " material files in " << loadMs << " ms\n";
    library.Clear();
    fs::remove_all(root);
}
} // namespace

int main(int argc, char** argv)
{
    const fs::path repo = argc > 1 ? fs::path(argv[1]) : fs::current_path();
    std::vector<fs::path> extra;
    for (int i = 2; i < argc; ++i) extra.emplace_back(argv[i]);
    CompareWithLegacyReaders(repo, extra);
    MalformedValues();
    FormatVersions();
    WriterRoundTrip();
    PathResolution();
    AssetLibrary();
    LoweringCanonicalValues();
    LoweringLegacyCompatibility(repo, extra);
    LoweringExtensions();
    LibraryLowering();
    if (g_failures) {
        std::cerr << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "UniversalMaterial tests passed\n";
    return 0;
}

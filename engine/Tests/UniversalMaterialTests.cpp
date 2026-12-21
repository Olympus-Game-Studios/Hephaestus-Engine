// Universal materials A4.1/A4.2: the one `.hematerial` reader against the two readers it replaced (the editor's
// MaterialAssetSerializer and the renderer's own parse, kept below as frozen copies of the pre-A4 code), format
// versions, type diagnostics, the writer, path resolution, and the asset library's identities across hot reloads,
// unreadable and deleted files. No GPU needed.
//
// usage: UniversalMaterialTests <repo root> [extra material folder...]
// Every .hematerial under assets/tests, the test fixtures and each extra folder is read by all three readers.
#include "Assets/CompiledMaterialShader.h"
#include "Material/MaterialAsset.h"
#include "Material/MaterialAssetLibrary.h"
#include "Material/MaterialStore.h"
#include "UI/MaterialEditor/MaterialAssetSerializer.h"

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
    if (g_failures) {
        std::cerr << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "UniversalMaterial tests passed\n";
    return 0;
}

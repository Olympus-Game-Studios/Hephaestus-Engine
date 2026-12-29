// Standard material compiler (A4.4): UniversalMaterial -> MaterialUBO against the packer it replaced (kept below as a
// frozen copy of the pre-A4.4 EngineFrameRenderer::buildMaterialData), over every material file found, generated
// cases and thousands of generated value sets; plus the blend mode mapping, extensions, Material Graph texture slots,
// textures that are not loaded yet, particles and determinism. No GPU needed: texture slots come from a fake table.
//
// usage: StandardMaterialCompilerTests <repo root> [extra material folder...]
#include "Assets/CompiledMaterialShader.h"
#include "Gfx/StandardMaterialCompiler.h"
#include "Material/MaterialAsset.h"
#include "Material/UniversalMaterial.h"
#include "Render/RenderMaterialRegistry.h"
#include "Scene/Components.h"

#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <random>
#include <set>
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

/// Texture slots by path, in order of first use; paths in missing never load.
struct FakeSlots final : StandardTextureSlots {
    std::map<std::pair<std::string, Hephaestus::TextureUsage>, uint32_t> slots;
    std::set<std::string> missing;
    uint32_t DefaultSlot() const override { return 0; }
    uint32_t Slot(const std::string& path, Hephaestus::TextureUsage usage) override
    {
        if (path.empty() || missing.count(path)) return 0;
        auto [it, added] = slots.try_emplace({path, usage}, static_cast<uint32_t>(slots.size() + 1));
        return it->second;
    }
};

// Frozen copy of the pre-A4.4 packer (EngineFrameRenderer::buildMaterialData), with the texture table as a parameter.
bool LegacyPack(const MaterialComponent* values, const CompiledMaterialShader* program, StandardTextureSlots& textures,
                MaterialUBO& matUBO)
{
    std::memset(&matUBO, 0, sizeof(matUBO));
    const uint32_t fallback = textures.DefaultSlot();
    matUBO.albedo = Vec3(1.0f, 1.0f, 1.0f);
    matUBO.roughness = 0.5f;
    matUBO.ao = 1.0f;
    matUBO.albedoTextureIndex = matUBO.normalTextureIndex = matUBO.roughnessTextureIndex =
        matUBO.metallicTextureIndex = matUBO.aoTextureIndex = fallback;
    matUBO.worldTextureScale = 1.0f;
    matUBO.reflectionStrength = 1.0f;
    matUBO.specular = 0.5f;
    matUBO.opacity = 1.0f;
    matUBO.opacityMask = 1.0f;
    if (!values) return true;
    bool complete = true;
    const MaterialComponent& mat = *values;
    matUBO.albedo = mat.albedo;
    matUBO.metallic = mat.metallic;
    matUBO.emissive = mat.emissive;
    matUBO.roughness = mat.roughness;
    matUBO.ao = mat.ao;
    matUBO.emissiveStrength = mat.emissiveStrength;
    matUBO.emissiveLight = mat.emissiveLight;
    auto texture = [&](bool use, const std::string& path, bool linear, uint32_t& useOut, uint32_t& slotOut) {
        if (use && !path.empty()) {
            slotOut = textures.Slot(path, &slotOut == &matUBO.normalTextureIndex ? Hephaestus::TextureUsage::TangentNormal
                                          : linear                               ? Hephaestus::TextureUsage::Mask
                                                                                 : Hephaestus::TextureUsage::Colour);
            useOut = slotOut != fallback ? 1u : 0u;
            complete &= useOut != 0;
        }
    };
    texture(mat.useAlbedoTexture, mat.albedoTexturePath, false, matUBO.useAlbedoTexture, matUBO.albedoTextureIndex);
    texture(mat.useNormalTexture, mat.normalTexturePath, true, matUBO.useNormalTexture, matUBO.normalTextureIndex);
    texture(mat.useRoughnessTexture, mat.roughnessTexturePath, true, matUBO.useRoughnessTexture,
            matUBO.roughnessTextureIndex);
    texture(mat.useMetallicTexture, mat.metallicTexturePath, true, matUBO.useMetallicTexture,
            matUBO.metallicTextureIndex);
    texture(mat.useAoTexture, mat.aoTexturePath, true, matUBO.useAoTexture, matUBO.aoTextureIndex);
    matUBO.useWorldAlignedTexture = mat.useWorldAlignedTexture ? 1u : 0u;
    matUBO.worldTextureScale = mat.worldTextureScale;
    matUBO.reflectionStrength = mat.reflectionStrength;
    matUBO.specular = mat.specular;
    matUBO.opacity = mat.opacity;
    matUBO.opacityMask = mat.opacityMask;
    matUBO.refraction = mat.refraction;
    matUBO.blendMode = static_cast<uint32_t>(mat.blendMode);
    if (program) {
        const auto& graphTextures = program->textures;
        for (size_t i = 0; i < graphTextures.size() && i < std::size(matUBO.graphTextureSlots); ++i) {
            matUBO.graphTextureSlots[i] = textures.Slot(graphTextures[i].path, graphTextures[i].linear ? Hephaestus::TextureUsage::Mask : Hephaestus::TextureUsage::Colour);
            complete &= graphTextures[i].path.empty() || matUBO.graphTextureSlots[i] != fallback;
        }
    }
    matUBO.textureChannels = (mat.roughnessChannel & 3u) | ((mat.metallicChannel & 3u) << 2) |
                             ((mat.aoChannel & 3u) << 4);
    return complete;
}

/// The documented differences: a scalar map that is not drawn reads no channel (its bits are 0), and additive materials
/// carry the shader's unlit bit.
void NormalizeLegacy(const MaterialComponent* v, MaterialUBO& legacy)
{
    auto drawn = [](bool use, const std::string& path) { return use && !path.empty(); };
    if (!v || !drawn(v->useRoughnessTexture, v->roughnessTexturePath)) legacy.textureChannels &= ~3u;
    if (!v || !drawn(v->useMetallicTexture, v->metallicTexturePath)) legacy.textureChannels &= ~(3u << 2);
    if (!v || !drawn(v->useAoTexture, v->aoTexturePath)) legacy.textureChannels &= ~(3u << 4);
    if (legacy.blendMode == 2) legacy.textureChannels |= kStandardUnlit;
    const bool cutOut = legacy.opacity < legacy.opacityMask && legacy.opacity < 1.0f && legacy.opacityMask > 0.0f;
    if (legacy.blendMode == 0 && !cutOut) legacy.textureChannels |= kStandardCommon;
}

std::string WordDifferences(const MaterialUBO& a, const MaterialUBO& b)
{
    std::string out;
    const auto* x = reinterpret_cast<const uint32_t*>(&a);
    const auto* y = reinterpret_cast<const uint32_t*>(&b);
    for (size_t i = 0; i < sizeof(MaterialUBO) / 4; ++i) {
        if (x[i] != y[i]) out += " [" + std::to_string(i) + "]";
    }
    return out;
}

bool Same(const MaterialUBO& a, const MaterialUBO& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; }

MaterialUBO Compile(const UniversalMaterial* m, StandardTextureSlots& slots, const CompiledMaterialShader* program = nullptr,
                    bool* complete = nullptr)
{
    MaterialUBO out;
    const bool done = CompileStandardMaterial(m, program, slots, out);
    if (complete) *complete = done;
    return out;
}

MaterialAssetDocument Parse(const json& root)
{
    MaterialAssetDocument document;
    std::string error;
    CHECK(ParseMaterialAsset(root, document, error));
    return document;
}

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
        "roughnessChannel": 1, "metallicChannel": 2, "aoChannel": 3,
        "useWorldAlignedTexture": true, "worldTextureScale": 2.5
    })");
}

/// Compiles document both ways (with and without a graph program) and reports any difference.
bool Equivalent(const std::string& name, const MaterialAssetDocument& document, const CompiledMaterialShader* program)
{
    FakeSlots legacySlots, slots;
    legacySlots.missing = slots.missing = {"textures/missing.png"};
    MaterialUBO legacy;
    const bool legacyComplete = LegacyPack(&document.material, program, legacySlots, legacy);
    NormalizeLegacy(&document.material, legacy);
    bool complete = false;
    const UniversalMaterial universal = LowerMaterialAsset(document);
    const MaterialUBO compiled = Compile(&universal, slots, program, &complete);
    if (!Same(legacy, compiled) || legacyComplete != complete) {
        std::cerr << "[FAIL] " << name << (program ? " (graph)" : "") << ": words differ:"
                  << WordDifferences(legacy, compiled) << (legacyComplete != complete ? " (completeness)" : "") << "\n";
        ++g_failures;
        return false;
    }
    // Lowering values alone (a record's own copy) compiles to the same data.
    FakeSlots again;
    again.missing = slots.missing;
    const UniversalMaterial valuesOnly = LowerMaterial(document.material);
    CHECK(Same(Compile(&valuesOnly, again, program), compiled));
    return true;
}

// ── Tests ────────────────────────────────────────────────────────────────────

/// Every material file found, generated documents, and both with a graph program: identical to the legacy packer.
void LegacyEquivalence(const fs::path& repo, const std::vector<fs::path>& extraFolders)
{
    std::vector<std::pair<std::string, json>> cases;
    std::vector<fs::path> folders = {repo / "assets", repo / "engine" / "Tests" / "Fixtures", repo / "Plugins"};
    folders.insert(folders.end(), extraFolders.begin(), extraFolders.end());
    for (const fs::path& folder : folders) {
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (it->path().extension() != ".hematerial") continue;
            std::ifstream in(it->path());
            json root = json::parse(in, nullptr, false);
            if (!root.is_discarded()) cases.emplace_back(it->path().generic_string(), std::move(root));
        }
    }
    CHECK(cases.size() >= 5);
    cases.emplace_back("every key", EveryKey());
    cases.emplace_back("empty object", json::object());
    for (const char* mode : {"opaque", "alphaBlend", "additive", "masked"}) {
        cases.emplace_back(std::string("blend ") + mode, json{{"blendMode", mode}});
    }
    cases.emplace_back("missing texture", json{{"useAlbedoTexture", true}, {"albedoTexturePath", "textures/missing.png"}});
    cases.emplace_back("use without path", json{{"useNormalTexture", true}, {"normalTexturePath", ""}});
    cases.emplace_back("path without use", json{{"useNormalTexture", false}, {"normalTexturePath", "textures/n.png"}});
    cases.emplace_back("unused channels", json{{"roughnessChannel", 2}, {"metallicChannel", 1}, {"aoChannel", 3}});

    CompiledMaterialShader program;
    program.textures = {{"textures/graph_a.png", false}, {"", true}, {"textures/missing.png", true}};
    int compared = 0, failed = 0;
    for (const auto& [name, root] : cases) {
        MaterialAssetDocument document;
        std::string error;
        if (!ParseMaterialAsset(root, document, error)) continue; // unreadable files are the reader's business
        failed += !Equivalent(name, document, nullptr);
        failed += !Equivalent(name, document, &program);
        ++compared;
    }

    // Thousands of generated value sets, covering every field and its combinations.
    std::mt19937 random(1234);
    std::uniform_real_distribution<float> unit(-0.5f, 2.0f);
    std::uniform_int_distribution<int> coin(0, 1), channel(0, 5), mode(0, 3), pathPick(0, 3);
    const char* paths[] = {"", "textures/a.png", "textures/orm.png", "textures/missing.png"};
    for (int i = 0; i < 4000; ++i) {
        MaterialAssetDocument document;
        MaterialComponent& m = document.material;
        m.albedo = Vec3(unit(random), unit(random), unit(random));
        m.metallic = unit(random);
        m.roughness = unit(random);
        m.ao = unit(random);
        m.emissive = Vec3(unit(random), unit(random), unit(random));
        m.emissiveStrength = coin(random) ? 0.0f : unit(random) * 5.0f;
        m.emissiveLight = coin(random) ? 0.0f : std::max(unit(random), 0.0f);
        m.reflectionStrength = coin(random) ? 1.0f : unit(random);
        m.specular = unit(random);
        m.opacity = unit(random);
        m.opacityMask = unit(random);
        m.refraction = coin(random) ? 0.0f : unit(random);
        m.blendMode = static_cast<MaterialBlendMode>(mode(random));
        m.useAlbedoTexture = coin(random);
        m.albedoTexturePath = paths[pathPick(random)];
        m.useNormalTexture = coin(random);
        m.normalTexturePath = paths[pathPick(random)];
        m.useRoughnessTexture = coin(random);
        m.roughnessTexturePath = paths[pathPick(random)];
        m.useMetallicTexture = coin(random);
        m.metallicTexturePath = paths[pathPick(random)];
        m.useAoTexture = coin(random);
        m.aoTexturePath = paths[pathPick(random)];
        m.roughnessChannel = channel(random);
        m.metallicChannel = channel(random);
        m.aoChannel = channel(random);
        m.useWorldAlignedTexture = coin(random);
        m.worldTextureScale = unit(random) * 4.0f;
        failed += !Equivalent("generated " + std::to_string(i), document, i % 7 == 0 ? &program : nullptr);
        ++compared;
    }
    std::cout << "compiled " << compared << " materials identically to the legacy packer (" << failed << " failed)\n";
}

/// The default material, the blend mode numbers and particles.
void DefaultsBlendModesParticles()
{
    FakeSlots a, b;
    MaterialUBO legacy;
    LegacyPack(nullptr, nullptr, a, legacy);
    legacy.textureChannels |= kStandardCommon;
    CHECK(Same(Compile(nullptr, b), legacy));
    const UniversalMaterial defaults;
    CHECK(Same(Compile(&defaults, b), legacy)); // no material and default semantics draw the same

    for (MaterialBlendMode m : {MaterialBlendMode::Opaque, MaterialBlendMode::AlphaBlend, MaterialBlendMode::Additive,
                                MaterialBlendMode::Masked, MaterialBlendMode::Multiply, MaterialBlendMode::Multiply2x}) {
        MaterialComponent component;
        component.blendMode = m;
        CHECK(StandardBlendMode(LowerMaterial(component).surface.coverage) == static_cast<uint32_t>(m));
        CHECK(IsStandardTranslucent(static_cast<uint32_t>(m)) == IsTranslucentBlendMode(m));
    }

    // Particles: the legacy path tinted a copy of the material and packed it per particle.
    for (MaterialBlendMode m : {MaterialBlendMode::Opaque, MaterialBlendMode::Additive}) {
        MaterialComponent base(Vec3(0.5f, 0.25f, 1.0f));
        base.opacity = 0.8f;
        base.blendMode = m;
        base.useAlbedoTexture = true;
        base.albedoTexturePath = "textures/a.png";
        const Vec3 tint(0.3f, 0.6f, 0.9f);
        const float alpha = 0.7f;
        MaterialComponent tinted = base;
        tinted.albedo = Vec3(base.albedo.x * tint.x, base.albedo.y * tint.y, base.albedo.z * tint.z);
        tinted.opacity = base.opacity * alpha;
        if (tinted.blendMode == MaterialBlendMode::Opaque) tinted.blendMode = MaterialBlendMode::AlphaBlend;
        FakeSlots s1, s2;
        MaterialUBO expected;
        LegacyPack(&tinted, nullptr, s1, expected);
        NormalizeLegacy(&tinted, expected);
        const UniversalMaterial universal = LowerMaterial(base);
        MaterialUBO particle = Compile(&universal, s2);
        ApplyStandardParticleColor(particle, tint, alpha);
        CHECK(Same(particle, expected));
    }
}

/// Extensions: Standard reads its own, ignores others (the universal form keeps them) and survives bad values.
void Extensions()
{
    FakeSlots slots;
    const UniversalMaterial plain = LowerMaterialAsset(Parse(json::object()));
    const MaterialUBO base = Compile(&plain, slots);

    // An authored environment reflection extension is the material's reflection when the field is at its default.
    const UniversalMaterial authored = LowerMaterialAsset(Parse(json::parse(
        R"({"extensions": {"standard.environmentReflection": {"values": {"strength": 0.25}}}})")));
    CHECK(Compile(&authored, slots).reflectionStrength == 0.25f);
    // The field wins over a conflicting authored entry (kept in preserved).
    const UniversalMaterial conflict = LowerMaterialAsset(Parse(json::parse(
        R"({"reflectionStrength": 0.5, "extensions": {"standard.environmentReflection": {"values": {"strength": 0.25}}}})")));
    CHECK(Compile(&conflict, slots).reflectionStrength == 0.5f);
    CHECK(conflict.preserved.contains("extensions"));
    // Values that are not numbers draw the default.
    const UniversalMaterial bad = LowerMaterialAsset(Parse(json::parse(
        R"({"extensions": {"standard.environmentReflection": {"values": {"strength": "bright"}}}})")));
    CHECK(Compile(&bad, slots).reflectionStrength == 1.0f);
    // Extensions Standard does not interpret change nothing it draws, and stay in the universal form.
    const UniversalMaterial vendor = LowerMaterialAsset(Parse(json::parse(
        R"({"extensions": {"vendor.sheen": {"version": 2, "values": {"color": [1, 0, 0]}}}, "custom": 3})")));
    CHECK(Same(Compile(&vendor, slots), base));
    CHECK(vendor.FindExtension("vendor.sheen") && vendor.preserved.contains("custom"));
    // A graph material compiles its surface values plus the program's slots; its graph stays renderer-specific.
    const UniversalMaterial graph = LowerMaterialAsset(Parse(json::parse(R"({"albedo": [1, 0, 0], "graph": {"nodes": []}})")));
    CHECK(!graph.Portable());
    CompiledMaterialShader program;
    program.textures = {{"textures/g.png", true}};
    const MaterialUBO withProgram = Compile(&graph, slots, &program);
    CHECK(withProgram.graphTextureSlots[0] == slots.Slot("textures/g.png", Hephaestus::TextureUsage::Mask));
    MaterialUBO withoutSlots = withProgram;
    withoutSlots.graphTextureSlots[0] = 0;
    CHECK(Same(withoutSlots, Compile(&graph, slots)));
}

/// Unused map channels no longer split materials; textures that are not loaded report incomplete data; compiling is
/// deterministic.
void ChannelsCompletenessDeterminism()
{
    FakeSlots slots;
    MaterialComponent a, b;
    a.roughnessChannel = 1;
    b.roughnessChannel = 3;
    const UniversalMaterial ua = LowerMaterial(a), ub = LowerMaterial(b);
    CHECK(Same(Compile(&ua, slots), Compile(&ub, slots)));
    a.useRoughnessTexture = b.useRoughnessTexture = true;
    a.roughnessTexturePath = b.roughnessTexturePath = "textures/orm.png";
    const UniversalMaterial ta = LowerMaterial(a), tb = LowerMaterial(b);
    CHECK((Compile(&ta, slots).textureChannels & 63u) == 1u && (Compile(&tb, slots).textureChannels & 63u) == 3u);

    MaterialComponent missing;
    missing.useAlbedoTexture = true;
    missing.albedoTexturePath = "textures/missing.png";
    slots.missing.insert("textures/missing.png");
    const UniversalMaterial um = LowerMaterial(missing);
    bool complete = true;
    const MaterialUBO drawn = Compile(&um, slots, nullptr, &complete);
    CHECK(!complete && drawn.useAlbedoTexture == 0 && drawn.albedoTextureIndex == 0);
    slots.missing.clear(); // the texture loads: compiling again uses it
    CHECK(Compile(&um, slots, nullptr, &complete).useAlbedoTexture == 1 && complete);

    const UniversalMaterial every = LowerMaterialAsset(Parse(EveryKey()));
    FakeSlots s1, s2;
    CHECK(Same(Compile(&every, s1), Compile(&every, s2)));
}


/// HEPHAESTUS_MATERIAL_BENCH=1: cost per material of the legacy packer, of lowering plus compiling (a record's own
/// copy) and of compiling a kept universal form (an asset).
void Bench()
{
    constexpr int kCount = 50000;
    MaterialComponent material = Parse(EveryKey()).material;
    material.useNormalTexture = false;
    UniversalMaterial kept = LowerMaterial(material);
    FakeSlots slots;
    MaterialUBO out;
    volatile uint32_t sink = 0;
    auto time = [&](const char* name, auto&& body) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < kCount; ++i) body(i);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::cout << name << ": " << ms << " ms for " << kCount << " (" << ms * 1000.0 / kCount << " us each)\n";
    };
    for (int round = 0; round < 4; ++round) {
        if (round == 2) { // a plain material: no textures, default reflection (most benchmark scenes)
            material = MaterialComponent(Vec3(0.3f, 0.6f, 0.2f));
            kept = LowerMaterial(material);
            std::cout << "plain material:\n";
        }
        time("legacy pack", [&](int i) { material.albedo.x = float(i); LegacyPack(&material, nullptr, slots, out); sink = sink + out.blendMode; });
        time("lower + compile", [&](int i) {
            material.albedo.x = float(i);
            const UniversalMaterial lowered = LowerMaterial(material);
            CompileStandardMaterial(&lowered, nullptr, slots, out);
            sink = sink + out.blendMode;
        });
        time("lower only", [&](int i) { material.albedo.x = float(i); sink = sink + uint32_t(LowerMaterial(material).surface.coverage); });
        time("compile kept", [&](int) { CompileStandardMaterial(&kept, nullptr, slots, out); sink = sink + out.blendMode; });
    }
}

} // namespace

/// A4.7: a graph program's runtime parameters are a block the UBO points at; values come from the universal material
/// by node id, falling back to the values compiled into the program's bindings.
void ParameterBlocks()
{
    FakeSlots slots;
    CompiledMaterialShader program;
    program.parameters = {{7, 1, {0.5f, 0, 0, 0}}, {9, 2, {1, 2, 0, 0}}, {11, 3, {0.1f, 0.2f, 0.3f, 0}}};
    UniversalMaterial m = LowerMaterialAsset(Parse(json::object()));
    MaterialUBO out;
    CompileStandardMaterial(&m, &program, slots, out, 42);
    CHECK(out.graphParameterBase == 42);
    CompiledMaterialShader noParameters;
    CompileStandardMaterial(&m, &noParameters, slots, out, 42);
    CHECK(out.graphParameterBase == 0); // base 0 is "no block"
    CompileStandardMaterial(&m, nullptr, slots, out, 42);
    CHECK(out.graphParameterBase == 0);

    std::vector<std::array<float, 4>> values;
    StandardGraphParameterValues(nullptr, program, values);
    CHECK(values.size() == 3 && values[0][0] == 0.5f && values[1][1] == 2.0f && values[2][2] == 0.3f);

    MaterialParameter f{"F", MaterialParameter::Type::Float, 0.75f, 7};
    MaterialParameter v{"V", MaterialParameter::Type::Float2, json::array({3.0f, 4.0f}), 9};
    MaterialParameter staticSwitch{"S", MaterialParameter::Type::Bool, 1, 11, true}; // compile-time: not a block value
    m.parameters = {f, v, staticSwitch};
    StandardGraphParameterValues(&m, program, values);
    CHECK(values.size() == 3 && values[0][0] == 0.75f && values[1][0] == 3.0f && values[1][1] == 4.0f &&
          values[2][0] == 0.1f);
}

/// Baked lightmaps and texture layers (shader interface version 4), and what older graph programs do with them.
void LightmapLayersAndOldPrograms()
{
    FakeSlots slots;
    RenderParameterBlocks blocks;
    MaterialUBO out;
    MaterialComponent values;
    values.useLightmap = true;
    values.lightmapTexturePath = "textures/lightmap.png";
    values.layers.resize(2);
    values.layers[0].frames = {"textures/a.png", "textures/b.png"};
    values.layers[0].scroll[1] = 0.25f;
    values.layers[0].clamp = true;
    values.layers[1].source = MaterialLayer::Source::Lightmap;
    values.layers[1].src = MaterialLayer::Factor::DstColor;
    values.layers[1].stretch.function = MaterialWave::Function::Sin;
    values.layers[1].stretch.amplitude = 0.5f;
    values.layers[1].specularOrigin[2] = 7.0f;
    values.deformWave.function = MaterialWave::Function::Triangle;
    values.deformWave.amplitude = 0.25f;
    values.deformSpread = 3.0f;
    const UniversalMaterial lit = LowerMaterial(values);
    CHECK(CompileStandardMaterial(&lit, nullptr, slots, out, 0, &blocks));
    const uint32_t lightmap = slots.slots.at({"textures/lightmap.png", Hephaestus::TextureUsage::Colour}), a = slots.slots.at({"textures/a.png", Hephaestus::TextureUsage::Colour}),
                   b = slots.slots.at({"textures/b.png", Hephaestus::TextureUsage::Colour});
    CHECK(out.lightmapTextureIndex == lightmap && out.surfaceDetail == 0);
    CHECK(out.textureChannels & kStandardUnlit);
    CHECK(out.layerCount == 2 && out.layerBase != 0 && blocks.BlockSize(out.layerBase) == 2 * kStandardLayerVec4s);
    const auto* packed = blocks.Data() + out.layerBase;
    CHECK(std::bit_cast<uint32_t>(packed[0][0]) == 0x100u && std::bit_cast<uint32_t>(packed[0][2]) == 2);
    CHECK(packed[6][3] == 0.25f);
    CHECK((std::bit_cast<uint32_t>(packed[kStandardLayerVec4s][0]) & 0xffu) == uint32_t(MaterialLayer::Source::Lightmap));
    CHECK((std::bit_cast<uint32_t>(packed[kStandardLayerVec4s][3]) >> 16 & 0xffu) == uint32_t(MaterialWave::Function::Sin));
    CHECK(packed[kStandardLayerVec4s + 8][1] == 0.5f && packed[kStandardLayerVec4s + 9][2] == 7.0f);
    const auto* deform = blocks.Data() + out.deformBase;
    CHECK(out.deformBase != 0 && blocks.BlockSize(out.deformBase) == kStandardDeformVec4s);
    CHECK(deform[0][1] == 0.25f && std::bit_cast<uint32_t>(deform[1][0]) == uint32_t(MaterialWave::Function::Triangle) &&
          deform[1][1] == 3.0f);
    std::set<uint32_t> read;
    ForEachStandardLayerTexture(packed, out.layerCount, [&](uint32_t slot) { read.insert(slot); });
    CHECK((read == std::set<uint32_t>{0, a, b}));

    // Equal layers share a block; a layer reading a lightmap that is missing draws white; no storage, no layers.
    MaterialUBO again;
    CompileStandardMaterial(&lit, nullptr, slots, again, 0, &blocks);
    CHECK(Same(out, again) && blocks.RefCount(out.layerBase) == 2 && blocks.RefCount(out.deformBase) == 2);
    slots.missing = {"textures/lightmap.png"};
    CHECK(!CompileStandardMaterial(&lit, nullptr, slots, again, 0, &blocks));
    CHECK(again.lightmapTextureIndex == 0);
    CHECK((std::bit_cast<uint32_t>(blocks.Data()[again.layerBase + kStandardLayerVec4s][0]) & 0xffu) ==
          uint32_t(MaterialLayer::Source::White));
    slots.missing.clear();
    CompileStandardMaterial(&lit, nullptr, slots, again);
    CHECK(again.layerCount == 0 && again.layerBase == 0 && again.deformBase == 0);
    // What temporal accumulation must not hold on to: anything that changes by itself, not layers as such.
    CHECK(StandardMaterialAnimates(out, blocks) && !StandardMaterialAnimates(again, blocks));
    const auto animates = [&](auto change) {
        MaterialComponent layered;
        layered.layers.resize(2);
        layered.layers[1].frames = {"textures/a.png"};
        change(layered.layers[1]);
        MaterialUBO data;
        const UniversalMaterial lowered = LowerMaterial(layered);
        CompileStandardMaterial(&lowered, nullptr, slots, data, 0, &blocks);
        return StandardMaterialAnimates(data, blocks);
    };
    CHECK(!animates([](MaterialLayer&) {}) && !animates([](MaterialLayer& l) { l.frameRate = 5.0f; }));
    CHECK(animates([](MaterialLayer& l) { l.scroll[0] = 0.1f; }) && animates([](MaterialLayer& l) { l.rotation = 5.0f; }));
    CHECK(animates([](MaterialLayer& l) { l.colorWave.function = MaterialWave::Function::Sin; }));
    CHECK(animates([](MaterialLayer& l) { l.frames.push_back("textures/b.png"); l.frameRate = 5.0f; }));

    // Programs from before version 4 cannot draw these features, and address only the first 128 textures.
    CompiledMaterialShader program;
    program.textures = {{"textures/graph.png", false}};
    MaterialComponent plain;
    plain.useAlbedoTexture = true;
    plain.albedoTexturePath = "textures/a.png";
    const UniversalMaterial simple = LowerMaterial(plain);
    MaterialComponent multiply;
    multiply.blendMode = MaterialBlendMode::Multiply;
    const UniversalMaterial stain = LowerMaterial(multiply);
    CHECK((Compile(&stain, slots).textureChannels & kStandardUnlit) && !(Compile(&simple, slots).textureChannels & kStandardUnlit));
    for (uint32_t version : {1u, 2u, 3u}) {
        program.interfaceVersion = version;
        CHECK(StandardProgramOutdated(lit, program) && StandardProgramOutdated(LowerMaterial(multiply), program));
        CHECK(!StandardProgramOutdated(simple, program));
    }
    program.interfaceVersion = kMaterialShaderInterfaceVersion;
    CHECK(!StandardProgramOutdated(lit, program));
    slots.slots[{"textures/graph.png", Hephaestus::TextureUsage::Colour}] = kOldMaterialTextureSlots;
    CHECK(CompileStandardMaterial(&simple, &program, slots, out) && out.graphTextureSlots[0] == kOldMaterialTextureSlots);
    program.interfaceVersion = 2;
    // The texture is there, so the material is complete: compiling it again would change nothing.
    CHECK(CompileStandardMaterial(&simple, &program, slots, out) && out.graphTextureSlots[0] == 0);
    CHECK(out.albedoTextureIndex == a);
}

// Which materials the lighter surface pipeline draws: opaque, lit, and never cut out.
void CommonSurfaces()
{
    FakeSlots slots;
    const auto common = [&](auto&& edit) {
        MaterialComponent material;
        edit(material);
        const UniversalMaterial lowered = LowerMaterial(material);
        RenderParameterBlocks blocks;
        MaterialUBO data;
        CompileStandardMaterial(&lowered, nullptr, slots, data, 0, &blocks);
        return IsStandardCommonSurface(data);
    };
    CHECK(common([](MaterialComponent&) {}));
    CHECK(common([](MaterialComponent& m) { m.emissive = Vec3(1, 1, 1); m.emissiveStrength = 3.0f; m.metallic = 1.0f; }));
    CHECK(common([](MaterialComponent& m) { m.opacity = 0.5f; m.opacityMask = 0.4f; }));
    CHECK(!common([](MaterialComponent& m) { m.opacity = 0.3f; m.opacityMask = 0.4f; })); // cut out whole
    CHECK(!common([](MaterialComponent& m) { m.layers.emplace_back(); }));
    for (MaterialBlendMode mode : {MaterialBlendMode::AlphaBlend, MaterialBlendMode::Additive, MaterialBlendMode::Masked,
                                   MaterialBlendMode::Multiply, MaterialBlendMode::Multiply2x}) {
        CHECK(!common([&](MaterialComponent& m) { m.blendMode = mode; }));
    }
    slots.slots[{"textures/light.png", Hephaestus::TextureUsage::Colour}] = 7;
    CHECK(!common([](MaterialComponent& m) { m.useLightmap = true; m.lightmapTexturePath = "textures/light.png"; }));
    CHECK(!common([](MaterialComponent& m) { m.useEmissiveTexture = true; m.emissiveTexturePath = "textures/light.png"; }));
    MaterialUBO data;
    MaterialComponent glow;
    glow.useEmissiveTexture = true;
    glow.emissiveTexturePath = "textures/light.png";
    glow.emissive = Vec3(1, 1, 1);
    glow.emissiveStrength = 2.0f;
    const UniversalMaterial lit = LowerMaterial(glow);
    CHECK(lit.requirements.Has(MaterialFeature::EmissionMap));
    CHECK(CompileStandardMaterial(&lit, nullptr, slots, data) && data.emissiveTextureIndex == 7);
    glow.emissiveTexturePath = "textures/missing.png"; // not there yet: glows without its map, compiled again later
    slots.slots[{"textures/missing.png", Hephaestus::TextureUsage::Colour}] = slots.DefaultSlot();
    const UniversalMaterial waiting = LowerMaterial(glow);
    CHECK(!CompileStandardMaterial(&waiting, nullptr, slots, data) && data.emissiveTextureIndex == 0);
}

int main(int argc, char** argv)
{
    const fs::path repo = argc > 1 ? fs::path(argv[1]) : fs::current_path();
    std::vector<fs::path> extra;
    for (int i = 2; i < argc; ++i) extra.emplace_back(argv[i]);
    LegacyEquivalence(repo, extra);
    DefaultsBlendModesParticles();
    Extensions();
    ParameterBlocks();
    LightmapLayersAndOldPrograms();
    CommonSurfaces();
    ChannelsCompletenessDeterminism();
    if (const char* bench = std::getenv("HEPHAESTUS_MATERIAL_BENCH"); bench && std::string(bench) == "1") Bench();
    if (g_failures) {
        std::cerr << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "StandardMaterialCompiler tests passed\n";
    return 0;
}

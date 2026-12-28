// Renderer selection and quality profiles: ids and aliases, the project file, precedence, device checks, fallbacks and
// what each renderer needs cooked. No device: capabilities are declared.

#include "Render/GraphicsSettings.h"

#include <filesystem>
#include <fstream>
#include <iostream>

using namespace Hephaestus;
namespace fs = std::filesystem;
using nlohmann::json;

namespace {
int g_failures = 0;
#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
            ++g_failures;                                                              \
        }                                                                              \
    } while (0)

constexpr uint32_t kBaseline =
    uint32_t(DeviceCapability::SamplerAnisotropy) | uint32_t(DeviceCapability::SampledImageArrayDynamicIndexing);
constexpr uint32_t kRayQuery = uint32_t(DeviceCapability::RayQuery);

GraphicsConfig Parse(const char* text)
{
    GraphicsConfig config;
    std::string error;
    CHECK(GraphicsConfigFromJson(json::parse(text), config, error));
    CHECK(error.empty());
    return config;
}

void Identities()
{
    const RendererProfile* fidelity = FindRendererProfile("standard.fidelity");
    const RendererProfile* performance = FindRendererProfile("standard.performance");
    CHECK(fidelity && performance && fidelity != performance && fidelity->implemented && performance->implemented);
    CHECK(FindRendererProfile("standard") == fidelity);
    for (const char* id : {"spectra.reference", "spectra.realtime", "canvas"}) {
        const RendererProfile* planned = FindRendererProfile(id);
        CHECK(planned && !planned->implemented);
        CHECK(planned && !WhyRendererUnavailable(*planned, {}, nullptr).empty());
    }
    // Artists do not change materials between the two.
    CHECK(fidelity->capabilities == performance->capabilities && fidelity->graphOps == performance->graphOps);
    CHECK(fidelity->materialPrograms == (uint32_t(MaterialProgramKind::Raster) | uint32_t(MaterialProgramKind::RayTraced)));
    CHECK(performance->materialPrograms == uint32_t(MaterialProgramKind::Raster));
}

void ProjectFile(const fs::path& root)
{
    // A project from before renderers could be chosen.
    GraphicsConfig config;
    std::string error;
    CHECK(LoadGraphicsConfig(root.string(), config, error) && error.empty());
    CHECK(config.defaultRenderer == "standard.fidelity" && config.defaultProfile == "high");
    CHECK(config.allowedRenderers == std::vector<std::string>{"standard.fidelity"});
    CHECK(ValidateGraphicsConfig(config).empty());
    const GraphicsSelection old = ResolveGraphics({config});
    CHECK(old.renderer && old.renderer->id == "standard.fidelity" && !old.fallback && old.messages.empty());
    CHECK(old.settings == RendererQualitySettings{}); // what A5.3 drew

    config = Parse(R"({"defaultRenderer":"standard","profiles":{"low":{"renderer":"standard"}}})");
    CHECK(config.defaultRenderer == "standard.fidelity" && config.profiles["low"].renderer == "standard.fidelity");
    CHECK(config.allowedRenderers == std::vector<std::string>{"standard.fidelity"});

    // Round trip, keeping what this version does not know.
    fs::create_directories(root / ".hephaestus");
    std::ofstream(root / kGraphicsConfigFile) << R"({"future":{"kept":true},"defaultRenderer":"standard.performance"})";
    CHECK(LoadGraphicsConfig(root.string(), config, error) && config.defaultRenderer == "standard.performance");
    config.allowedRenderers = {"standard.fidelity", "standard.performance"};
    config.fallbackRenderers = {"standard.fidelity"};
    config.requiredDevice = kRayQuery;
    config.profiles["ultra"] = {"standard.fidelity", {{"renderScale", 0.75}}};
    config.rendererSettings["standard.performance"] = {{"bloom", false}};
    CHECK(SaveGraphicsConfig(root.string(), config, error));
    GraphicsConfig again;
    CHECK(LoadGraphicsConfig(root.string(), again, error) && GraphicsConfigToJson(again) == GraphicsConfigToJson(config));
    CHECK(json::parse(std::ifstream(root / kGraphicsConfigFile))["future"]["kept"] == true);

    // A damaged file is reported, never guessed at.
    for (const char* bad : {"{ nope", "[]", R"({"defaultRenderer":3})", R"({"allowedRenderers":"standard"})",
                            R"({"profiles":{"low":7}})", R"({"requiredCapabilities":["magic"]})"}) {
        std::ofstream(root / kGraphicsConfigFile, std::ios::trunc) << bad;
        error.clear();
        CHECK(!LoadGraphicsConfig(root.string(), config, error) && !error.empty());
        CHECK(config.defaultRenderer == "standard.fidelity");
    }

    const auto invalid = [](const char* text) { return !ValidateGraphicsConfig(Parse(text)).empty(); };
    CHECK(invalid(R"({"defaultRenderer":"spectra.reference"})"));
    CHECK(invalid(R"({"defaultRenderer":"standard.fidelity","allowedRenderers":["standard.performance"]})"));
    CHECK(invalid(R"({"allowedRenderers":[]})"));
    CHECK(invalid(R"({"fallbackRenderers":["standard.performance"]})"));
    CHECK(invalid(R"({"defaultProfile":"epic"})"));
    CHECK(invalid(R"({"profiles":{"low":{"settings":{"sunShadowCascades":9}}}})"));
    CHECK(invalid(R"({"rendererSettings":{"standard":{"noSuchSetting":1}}})"));
}

void Profiles()
{
    // A profile's settings apply in order: built in, renderer, profile, then the player's (custom only).
    const GraphicsConfig config = Parse(R"({"defaultRenderer":"standard.performance",
        "rendererSettings":{"standard.performance":{"sunShadowCascades":1,"bloom":false}},
        "profiles":{"high":{"settings":{"bloom":true}}}})");
    const RendererProfile& performance = StandardPerformanceRendererProfile();
    std::vector<std::string> messages;
    RendererQualitySettings s = ResolveQuality(config, performance, "high", {{"localLights", 2}}, messages);
    CHECK(s.sunShadowCascades == 1 && s.bloom && s.localLights == 16 && messages.empty());
    s = ResolveQuality(config, performance, "custom", {{"localLights", 2}, {"rayTracing", true}}, messages);
    CHECK(s.sunShadowCascades == 1 && !s.bloom && s.localLights == 2 && !s.rayTracing && messages.size() == 1);

    // Values are clamped and rounded with a message; wrong types and names are skipped.
    messages.clear();
    s = {};
    ApplyQualityOverrides(s, {{"sunShadowResolution", 3000}, {"renderScale", 9.0}, {"bloom", 1}, {"typo", 1}}, messages);
    CHECK(s.sunShadowResolution == 2048 && s.renderScale == 1.0 && s.bloom && messages.size() == 4);
    for (const QualitySettingInfo& info : QualitySettings()) {
        RendererQualitySettings copy;
        SetQualitySetting(copy, info, info.get(RendererQualitySettings{}));
        CHECK(copy == RendererQualitySettings{}); // every default is a legal value
    }
    for (const RendererProfile* renderer : {&StandardRendererProfile(), &performance}) {
        for (const char* profile : kQualityProfiles) {
            messages.clear();
            const RendererQualitySettings built = BuiltInQuality(*renderer, profile);
            RendererQualitySettings copy;
            ApplyQualityOverrides(copy, QualityToJson(built), messages);
            CHECK(copy == built && messages.empty());
        }
    }

    RendererQualitySettings off;
    off.rayTracing = false;
    CHECK(QualityChangesNeedingRestart(off, {}) == std::vector<std::string>{"rayTracing"});
    CHECK(QualityChangesNeedingRestart({}, off).empty());
}

void Selection()
{
    const DeviceProfile plain{"Plain GPU", kBaseline};
    const DeviceProfile bare{"Old GPU", 0};
    GraphicsRequest request;
    request.config = Parse(R"({"defaultRenderer":"standard.fidelity",
        "allowedRenderers":["standard.fidelity","standard.performance"],
        "profiles":{"low":{"renderer":"standard.performance"}}})");
    request.device = &plain;
    request.packaged = true;
    const auto expect = [&](const char* renderer, RendererChoice choice, const char* profile) {
        const GraphicsSelection s = ResolveGraphics(request);
        CHECK(s.renderer && s.renderer->id == renderer);
        CHECK(s.choice == choice && s.profile == profile && !s.fallback);
    };
    expect("standard.fidelity", RendererChoice::ProjectDefault, "high");
    request.user.profile = "low";
    expect("standard.performance", RendererChoice::QualityProfile, "low");
    request.user.renderer = "standard"; // saved before the rename
    expect("standard.fidelity", RendererChoice::UserSettings, "low");
    request.rendererOverride = "standard.performance";
    request.profileOverride = "ultra";
    expect("standard.performance", RendererChoice::Override, "ultra");

    // A saved choice that no longer works returns to the project default, and says so.
    request = {request.config, {"spectra.realtime"}, {}, {}, &plain, true};
    GraphicsSelection s = ResolveGraphics(request);
    CHECK(s.renderer && s.renderer->id == "standard.fidelity" && s.fallback && !s.messages.empty());
    CHECK(s.messages.front().find("not available") != std::string::npos);

    // An override is a demand: without a fallback list it fails with the reason and what to do.
    request = {request.config, {}, "no.such", {}, &plain, true};
    s = ResolveGraphics(request);
    CHECK(!s.renderer && s.error.find("no.such") != std::string::npos && s.error.find("fallback") != std::string::npos);

    // Device requirements, with and without an explicit fallback.
    request = {request.config, {}, {}, {}, &bare, true};
    s = ResolveGraphics(request);
    CHECK(!s.renderer && s.error.find("Old GPU") != std::string::npos);
    request.device = &plain;
    request.config.requiredDevice = kRayQuery;
    CHECK(!ResolveGraphics(request).renderer);
    const DeviceProfile traced{"RT GPU", kBaseline | kRayQuery};
    request.device = &traced;
    CHECK(ResolveGraphics(request).renderer);

    // Packages run only what was cooked for them; an unpackaged project may try another renderer, with a warning.
    GraphicsConfig only = Parse(R"({"defaultRenderer":"standard.performance"})");
    request = {only, {}, "standard.fidelity", {}, &plain, true};
    CHECK(!ResolveGraphics(request).renderer);
    request.config.fallbackRenderers = {"standard.performance"};
    s = ResolveGraphics(request);
    CHECK(s.renderer && s.renderer->id == "standard.performance" && s.fallback && s.requested == "standard.fidelity");
    request.config.fallbackRenderers.clear();
    request.packaged = false;
    s = ResolveGraphics(request);
    CHECK(s.renderer && s.renderer->id == "standard.fidelity" && !s.fallback && s.messages.size() == 1);
}

void CookingTargets()
{
    const uint32_t raster = uint32_t(MaterialProgramKind::Raster), traced = uint32_t(MaterialProgramKind::RayTraced);
    CHECK(MaterialProgramsFor({}) == (raster | traced));
    CHECK(MaterialProgramsFor(Parse(R"({"defaultRenderer":"standard.performance"})")) == raster);
    CHECK(MaterialProgramsFor(Parse(R"({"allowedRenderers":["standard.performance","standard"]})")) == (raster | traced));
}

void PlayerSettings(const fs::path& root)
{
    const std::string path = (root / "user" / "graphics.json").string();
    std::string error;
    CHECK(LoadUserGraphicsSettings(path, error).profile.empty() && error.empty());
    CHECK(SaveUserGraphicsSettings(path, {"standard.performance", "custom", {{"renderScale", 0.5}}}, error));
    const UserGraphicsSettings read = LoadUserGraphicsSettings(path, error);
    CHECK(read.renderer == "standard.performance" && read.profile == "custom" && read.custom["renderScale"] == 0.5);
    std::ofstream(path, std::ios::trunc) << "{";
    CHECK(LoadUserGraphicsSettings(path, error).profile.empty() && !error.empty());
}

void Imports(const fs::path& root)
{
    // A project from the engine whose visual quality was one tier: what each tier drew, on both renderers' terms.
    const fs::path project = root / "older";
    const fs::path stored = project / ".hephaestus" / "project_settings.json";
    fs::create_directories(stored.parent_path());
    GraphicsConfig config;
    std::string error;
    std::vector<std::string> messages;
    const auto load = [&](const char* text) {
        std::ofstream(stored, std::ios::trunc) << text;
        CHECK(LoadGraphicsConfig(project.string(), config, error) && error.empty());
    };
    for (const char* unknown : {"{}", "[]", "{ nope", R"({"rendering":{"quality":"Epic"}})", R"({"rendering":{"quality":3}})",
                                R"({"rendering":[]})"}) {
        load(unknown);
        CHECK(config.importedFrom.empty() && config.defaultProfile == "high" && config.profiles.empty());
    }
    load(R"({"rendering":{"quality":" MEDIUM "}})");
    CHECK(config.defaultProfile == "medium" && !config.importedFrom.empty() && ValidateGraphicsConfig(config).empty());
    CHECK(!fs::exists(project / kGraphicsConfigFile)); // reading changes nothing on disk
    const auto tier = [&](const char* profile) {
        return ResolveQuality(config, StandardRendererProfile(), profile, json::object(), messages);
    };
    for (const char* profile : {"low", "medium", "high", "ultra"}) {
        const RendererQualitySettings s = tier(profile);
        const std::string name = profile;
        const bool traced = name == "high" || name == "ultra";
        CHECK(s.temporal && s.renderScale == 1.0 && s.rayTracing == traced);
        CHECK(s.dynamicGi == (name == "ultra" ? 2 : traced ? 1 : 0) && s.rayTracedReflections == s.dynamicGi);
        CHECK(s.softSunShadows == (name != "low") && s.screenSpaceReflections == (name != "low"));
        CHECK((s.shadowedPointLights == 0 && s.shadowedSpotLights == 0) == (name == "low"));
        CHECK(s.sunShadowCascades == 4 && s.sunShadowResolution == RendererQualitySettings{}.sunShadowResolution);
    }
    CHECK(messages.empty());

    // Saved once, the file wins over whatever the old setting says later.
    CHECK(SaveGraphicsConfig(project.string(), config, error));
    const json saved = GraphicsConfigToJson(config);
    load(R"({"rendering":{"quality":"Low"}})");
    CHECK(GraphicsConfigToJson(config) == saved && config.defaultProfile == "medium");

    // New projects: ray-traced GI in High and Ultra of Standard Fidelity, off elsewhere, and nothing temporal.
    config = NewProjectGraphicsConfig();
    CHECK(ValidateGraphicsConfig(config).empty());
    CHECK(tier("high").dynamicGi == 1 && tier("ultra").dynamicGi == 2 && tier("medium").dynamicGi == 0);
    CHECK(!tier("high").temporal && tier("high").rayTracedReflections == 0);
    CHECK(ResolveQuality(config, StandardPerformanceRendererProfile(), "high", json::object(), messages).dynamicGi == 0);

    // The player's old graphics.ini.
    const fs::path ini = root / "player" / "graphics.ini";
    const std::string path = (root / "player" / "Saved" / "graphics.json").string();
    UserGraphicsSettings user;
    CHECK(!ImportLegacyUserGraphics(path, ini.string(), user, error) && error.empty());
    fs::create_directories(ini.parent_path());
    std::ofstream(ini) << "[Graphics]\nquality = Epic\n";
    CHECK(!ImportLegacyUserGraphics(path, ini.string(), user, error) && !fs::exists(path));
    std::ofstream(ini, std::ios::trunc) << "[Graphics]\nqualityHint = Ultra\n quality=low \r\n";
    // Could not be saved (a file is where its folder goes): used now, tried again next time.
    std::ofstream(root / "player" / "Saved") << "in the way";
    CHECK(ImportLegacyUserGraphics(path, ini.string(), user, error) && user.profile == "low" && !error.empty());
    fs::remove(root / "player" / "Saved");
    user = {};
    error.clear();
    CHECK(ImportLegacyUserGraphics(path, ini.string(), user, error) && user.profile == "low" && error.empty());
    CHECK(fs::exists(ini) && LoadUserGraphicsSettings(path, error).profile == "low");
    CHECK(SaveUserGraphicsSettings(path, {"", "ultra", json::object()}, error));
    user = LoadUserGraphicsSettings(path, error);
    CHECK(!ImportLegacyUserGraphics(path, ini.string(), user, error) && user.profile == "ultra");
}
} // namespace

int main()
{
    const fs::path root = fs::temp_directory_path() / "heph_graphics_settings_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    Identities();
    ProjectFile(root);
    Profiles();
    Selection();
    CookingTargets();
    PlayerSettings(root);
    Imports(root);
    fs::remove_all(root, ec);
    if (g_failures) {
        std::cerr << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "[PASS] GraphicsSettingsTests\n";
    return 0;
}

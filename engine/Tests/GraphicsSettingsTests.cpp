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
    fs::remove_all(root, ec);
    if (g_failures) {
        std::cerr << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "[PASS] GraphicsSettingsTests\n";
    return 0;
}

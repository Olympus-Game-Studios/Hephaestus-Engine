#include "GraphicsSettings.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace Hephaestus {
namespace {
using json = nlohmann::json;
using S = RendererQualitySettings;

constexpr std::pair<const char*, DeviceCapability> kDeviceKeys[] = {
    {"samplerAnisotropy", DeviceCapability::SamplerAnisotropy},
    {"sampledImageArrayDynamicIndexing", DeviceCapability::SampledImageArrayDynamicIndexing},
    {"rayQuery", DeviceCapability::RayQuery},
};

#define HE_GET(member) [](const S& s) { return double(s.member); }
#define HE_SET(member, type) [](S& s, double v) { s.member = type(v); }
#define HE_TOGGLE(member) [](S& s, double v) { s.member = v != 0.0; }
constexpr QualitySettingInfo kSettings[] = {
    {"sunShadowResolution", "Sun shadow resolution", "Size of the sun's shadow atlas (all cascades).",
     QualitySettingKind::PowerOfTwo, 512, 8192, false, HE_GET(sunShadowResolution), HE_SET(sunShadowResolution, uint32_t)},
    {"sunShadowCascades", "Sun shadow cascades", "Shadow maps along the view; 0 turns the sun's shadow maps off.",
     QualitySettingKind::Count, 0, 4, false, HE_GET(sunShadowCascades), HE_SET(sunShadowCascades, uint32_t)},
    {"localShadowResolution", "Local shadow resolution", "Shadow map size of one spot light or point light face.",
     QualitySettingKind::PowerOfTwo, 64, 1024, false, HE_GET(localShadowResolution), HE_SET(localShadowResolution, uint32_t)},
    {"shadowedPointLights", "Shadowed point lights", "Point lights that cast shadows, six shadow views each; more than this and the ones that light most of the view are kept.",
     QualitySettingKind::Count, 0, 4, false, HE_GET(shadowedPointLights), HE_SET(shadowedPointLights, uint32_t)},
    {"shadowedSpotLights", "Shadowed spot lights", "Spot and area lights that cast shadows; more than this and the ones that light most of the view are kept.",
     QualitySettingKind::Count, 0, 8, false, HE_GET(shadowedSpotLights), HE_SET(shadowedSpotLights, uint32_t)},
    {"localLights", "Local lights", "Point lights, and as many spot lights, that light the scene; more than this and the nearest are kept.",
     QualitySettingKind::Count, 0, kMaxLocalLights, false, HE_GET(localLights), HE_SET(localLights, uint32_t)},
    {"globalIllumination", "Global illumination", "Light from probe volumes.",
     QualitySettingKind::Toggle, 0, 1, false, HE_GET(globalIllumination), HE_TOGGLE(globalIllumination)},
    {"reflections", "Reflections", "Environment reflections on surfaces.",
     QualitySettingKind::Toggle, 0, 1, false, HE_GET(reflections), HE_TOGGLE(reflections)},
    {"rayTracing", "Hardware ray tracing", "Ray-traced shadows of the lights that ask for them, and probe light, where the device supports it.",
     QualitySettingKind::Toggle, 0, 1, false, HE_GET(rayTracing), HE_TOGGLE(rayTracing)},
    {"bloom", "Bloom", "Glow around bright pixels, where the scene enables it.",
     QualitySettingKind::Toggle, 0, 1, false, HE_GET(bloom), HE_TOGGLE(bloom)},
    {"filmEffects", "Film effects", "Vignette, grain and scanlines, where the scene enables them.",
     QualitySettingKind::Toggle, 0, 1, false, HE_GET(filmEffects), HE_TOGGLE(filmEffects)},
    {"renderScale", "Render scale", "Scene resolution relative to the window; the UI always draws at full size.",
     QualitySettingKind::Scale, kMinRenderScale, 1.0, false, HE_GET(renderScale), HE_SET(renderScale, double)},
    {"upscaler", "Upscaler", "What enlarges a scene drawn below full size: 0 the engine's own, 1 AMD FSR 1, 2 AMD FSR 3.1.",
     QualitySettingKind::Count, 0, 2, false, HE_GET(upscaler), HE_SET(upscaler, Upscaler)},
    {"dynamicResolution", "Dynamic resolution", "Lowers the render scale, down to the minimum below, while the graphics card misses the target frame rate.",
     QualitySettingKind::Toggle, 0, 1, false, HE_GET(dynamicResolution), HE_TOGGLE(dynamicResolution)},
    {"minimumRenderScale", "Dynamic resolution minimum", "The smallest render scale dynamic resolution uses.",
     QualitySettingKind::Scale, 0.33, 1.0, false, HE_GET(minimumRenderScale), HE_SET(minimumRenderScale, double)},
    {"targetFps", "Target frame rate", "What dynamic resolution holds, in frames per second.",
     QualitySettingKind::Count, 20, 360, false, HE_GET(targetFps), HE_SET(targetFps, uint32_t)},
    {"meshDetailError", "Mesh detail error", "Distant meshes draw fewer triangles while that moves nothing by more than this many pixels; 0 always draws all of them.",
     QualitySettingKind::Scale, 0, 8, false, HE_GET(meshDetailError), HE_SET(meshDetailError, double)},
    {"maxTextureSize", "Maximum texture size", "Longer side of material textures; 0 keeps them at full size.",
     QualitySettingKind::PowerOfTwo, 64, 16384, true, HE_GET(maxTextureSize), HE_SET(maxTextureSize, uint32_t)},
    {"skySize", "Sky size", "Width of the HDRI sky as it is drawn, never more than the image has. A sky prepared by the editor or a build is compressed and twice as wide, up to 8192.",
     QualitySettingKind::PowerOfTwo, 512, 8192, false, HE_GET(skySize), HE_SET(skySize, uint32_t)},
    {"reflectionSize", "Reflection size", "Width of the smaller sky that surfaces reflect.",
     QualitySettingKind::PowerOfTwo, 64, 2048, false, HE_GET(reflectionSize), HE_SET(reflectionSize, uint32_t)},
    {"softSunShadows", "Soft sun shadows", "Shadow edges widen with the distance to what casts them; off uses one width.",
     QualitySettingKind::Toggle, 0, 1, false, HE_GET(softSunShadows), HE_TOGGLE(softSunShadows)},
    {"temporal", "Temporal accumulation", "Blends frames to smooth edges and steady noisy shadows and reflections. Also what the engine's own upscaler works with.",
     QualitySettingKind::Toggle, 0, 1, false, HE_GET(temporal), HE_TOGGLE(temporal)},
    {"dynamicGi", "Dynamic global illumination", "Ray-traced bounce light around the camera, without placed probes: 0 off, 1 standard, 2 denser. Needs hardware ray tracing.",
     QualitySettingKind::Count, 0, 2, false, HE_GET(dynamicGi), HE_SET(dynamicGi, uint32_t)},
    {"rayTracedReflections", "Ray-traced reflections", "0 off, 1 mirror-like surfaces, 2 glossy surfaces too. Needs hardware ray tracing.",
     QualitySettingKind::Count, 0, 2, false, HE_GET(rayTracedReflections), HE_SET(rayTracedReflections, uint32_t)},
    {"screenSpaceReflections", "Screen-space reflections", "Reflections of what is on screen, where they are not ray traced.",
     QualitySettingKind::Toggle, 0, 1, false, HE_GET(screenSpaceReflections), HE_TOGGLE(screenSpaceReflections)},
};
#undef HE_GET
#undef HE_SET
#undef HE_TOGGLE

std::string Canonical(const std::string& id)
{
    const RendererProfile* profile = FindRendererProfile(id);
    return profile ? profile->id : id;
}

bool Contains(const std::vector<std::string>& list, std::string_view value)
{
    return std::find(list.begin(), list.end(), value) != list.end();
}

std::string ReadText(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

/// Writes beside the file and renames, so an interrupted save never leaves half a file.
bool WriteText(const std::filesystem::path& path, const std::string& text, std::string& error)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << text;
        out.flush();
        if (!out) {
            error = "Could not write " + path.string();
            return false;
        }
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec) error = "Could not write " + path.string() + ": " + ec.message();
    return !ec;
}

bool ReadStrings(const json& document, const char* key, std::vector<std::string>& out, std::string& error)
{
    const auto it = document.find(key);
    if (it == document.end()) return true;
    out.clear();
    bool valid = it->is_array();
    if (valid) {
        for (const json& value : *it) {
            if ((valid = valid && value.is_string())) out.push_back(value.get<std::string>());
        }
    }
    if (!valid) error = std::string("\"") + key + "\" must be a list of text values";
    return valid;
}

bool ReadString(const json& document, const char* key, std::string& out, std::string& error)
{
    const auto it = document.find(key);
    if (it == document.end()) return true;
    if (!it->is_string()) {
        error = std::string("\"") + key + "\" must be text";
        return false;
    }
    out = it->get<std::string>();
    return true;
}

std::string Lowered(std::string_view text)
{
    std::string name;
    for (const char c : text) {
        if (!std::isspace(static_cast<unsigned char>(c))) name += char(std::tolower(static_cast<unsigned char>(c)));
    }
    return name;
}

/// "low" to "ultra" from an older engine's tier name, whatever its case and spacing; empty for anything else.
std::string LegacyTier(std::string_view text)
{
    std::string name = Lowered(text);
    return IsQualityProfile(name) && name != kCustomQualityProfile ? name : std::string();
}

/// What an older engine drew with at a tier. Its High and Ultra lit as Medium without hardware ray tracing, which is
/// what these settings do there: screen-space reflections stand in for traced ones.
RendererQualitySettings LegacyTierQuality(const std::string& tier)
{
    RendererQualitySettings s; // no tier changed shadow map sizes or textures
    s.temporal = true;
    s.rayTracing = tier == "high" || tier == "ultra";
    s.screenSpaceReflections = tier != "low";
    s.softSunShadows = tier != "low";
    s.dynamicGi = s.rayTracedReflections = tier == "ultra" ? 2 : tier == "high" ? 1 : 0;
    if (tier == "low") s.shadowedPointLights = s.shadowedSpotLights = 0;
    if (tier == "medium") {
        s.shadowedPointLights = 2;
        s.shadowedSpotLights = 4;
    }
    return s;
}

constexpr UpscalingMode kUpscalingModes[] = {{"Native", 1.0, false, false},      {"NativeAA", 1.0, true, false},
                                             {"Quality", 0.667, true, false},    {"Balanced", 0.58, true, false},
                                             {"Performance", 0.5, true, false},  {"Dynamic", 1.0, true, true}};

/// The resolution and mesh detail an older engine stored as text ("upscaling = Dynamic", "dynamic_min = 50"), as setting
/// overrides. What a project or player who never chose has is left out.
void ImportLegacyResolution(json& settings, const std::string& key, const std::string& value)
{
    const double number = std::atof(value.c_str());
    Upscaler upscaler;
    if (key == "upscaling") {
        const UpscalingMode* mode = FindUpscalingMode(value);
        if (mode && mode != kUpscalingModes) SetUpscalingMode(settings, *mode);
    } else if (key == "upscaler" && ParseUpscaler(value, upscaler) && upscaler != Upscaler::Engine) {
        settings["upscaler"] = uint32_t(upscaler);
    } else if ((key == "target_fps" || key == "targetFps") && number >= 20.0 && uint32_t(number) != 60) {
        settings["targetFps"] = std::min(uint32_t(number), 360u);
    } else if ((key == "dynamic_min" || key == "dynamicMin") && number > 0.0 && number != 50.0) {
        settings["minimumRenderScale"] = std::clamp(number / 100.0, 0.33, 1.0);
    } else if ((key == "dynamic_max" || key == "dynamicMax") && number > 0.0 && number < 100.0) {
        settings["dynamicMax"] = std::clamp(number / 100.0, kMinRenderScale, 1.0); // FinishLegacyResolution
    } else if (key == "mesh_detail" || key == "meshDetail") {
        const std::string detail = Lowered(value);
        if (detail == "fine") settings["meshDetailError"] = 0.5;
        else if (detail == "balanced") settings["meshDetailError"] = 1.0;
        else if (detail == "fast") settings["meshDetailError"] = 2.0;
    }
}

/// Dynamic resolution's old upper limit is the render scale it starts from.
void FinishLegacyResolution(json& settings)
{
    const auto highest = settings.find("dynamicMax");
    if (highest == settings.end()) return;
    const double scale = highest->get<double>();
    settings.erase(highest);
    if (settings.value("dynamicResolution", false)) settings["renderScale"] = scale;
}

bool ImportLegacyProjectQuality(const std::string& root, GraphicsConfig& config)
{
    const char* const file = ".hephaestus/project_settings.json";
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::path(root) / file, ec)) return false;
    const json document = json::parse(ReadText(std::filesystem::path(root) / file), nullptr, false);
    const json stored = document.is_object() ? document.value("rendering", json::object()) : json::object();
    const auto quality = stored.is_object() ? stored.find("quality") : stored.end();
    const std::string tier =
        stored.is_object() && quality != stored.end() && quality->is_string() ? LegacyTier(quality->get<std::string>()) : "";
    json resolution = json::object();
    if (stored.is_object()) {
        for (const auto& [key, value] : stored.items()) {
            if (value.is_string()) ImportLegacyResolution(resolution, key, value.get<std::string>());
        }
    }
    FinishLegacyResolution(resolution);
    if (tier.empty() && resolution.empty()) return false;
    if (!tier.empty()) config.defaultProfile = tier;
    for (const char* profile : {"low", "medium", "high", "ultra"}) {
        if (!resolution.empty()) config.profiles[profile].settings = resolution;
        if (tier.empty()) continue;
        const RendererQualitySettings drew = LegacyTierQuality(profile);
        const RendererQualitySettings now = BuiltInQuality(StandardRendererProfile(), profile);
        const json wanted = QualityToJson(drew);
        for (const QualitySettingInfo& info : kSettings) {
            if (info.get(drew) != info.get(now) && !resolution.contains(info.key)) {
                config.profiles[profile].settings[info.key] = wanted[info.key];
            }
        }
    }
    config.importedFrom = std::string(file) + (tier.empty() ? std::string(" (resolution settings)")
                                                            : " (visual quality " + quality->get<std::string>() + ")");
    return true;
}
} // namespace

std::span<const QualitySettingInfo> QualitySettings() { return kSettings; }

const QualitySettingInfo* FindQualitySetting(std::string_view key)
{
    for (const QualitySettingInfo& info : kSettings) {
        if (key == info.key) return &info;
    }
    return nullptr;
}

void SetQualitySetting(RendererQualitySettings& settings, const QualitySettingInfo& info, double value)
{
    if (!std::isfinite(value)) return;
    if (info.zeroAllowed && value <= 0.0) {
        info.set(settings, 0.0);
        return;
    }
    value = std::clamp(value, info.minimum, info.maximum);
    if (info.kind == QualitySettingKind::PowerOfTwo) value = double(std::bit_floor(uint32_t(value)));
    if (info.kind == QualitySettingKind::Count) value = std::floor(value);
    info.set(settings, value);
}

std::span<const UpscalingMode> UpscalingModes() { return kUpscalingModes; }

const UpscalingMode* FindUpscalingMode(std::string_view name)
{
    const std::string wanted = Lowered(name);
    for (const UpscalingMode& mode : kUpscalingModes) {
        if (wanted == Lowered(mode.name)) return &mode;
    }
    return nullptr;
}

const UpscalingMode* UpscalingModeOf(const RendererQualitySettings& settings)
{
    for (const UpscalingMode& mode : kUpscalingModes) {
        if (settings.dynamicResolution ? mode.dynamic
                                       : !mode.dynamic && std::abs(settings.renderScale - mode.renderScale) < 0.005 &&
                                             (mode.renderScale < 1.0 || settings.temporal == mode.temporal)) {
            return &mode;
        }
    }
    return nullptr;
}

void SetUpscalingMode(json& overrides, const UpscalingMode& mode)
{
    if (!overrides.is_object()) overrides = json::object();
    overrides["renderScale"] = mode.renderScale;
    overrides["dynamicResolution"] = mode.dynamic;
    if (mode.temporal) overrides["temporal"] = true;
    else overrides.erase("temporal");
}

const char* UpscalerName(Upscaler upscaler)
{
    return upscaler == Upscaler::Fsr1 ? "FSR1" : upscaler == Upscaler::Fsr3 ? "FSR3" : "Engine";
}

bool ParseUpscaler(std::string_view name, Upscaler& upscaler)
{
    const std::string wanted = Lowered(name);
    if (wanted == "engine") upscaler = Upscaler::Engine;
    else if (wanted == "fsr1") upscaler = Upscaler::Fsr1;
    else if (wanted == "fsr3" || wanted == "fsr3.1") upscaler = Upscaler::Fsr3;
    else return false;
    return true;
}

void ApplyQualityOverrides(RendererQualitySettings& settings, const json& overrides, std::vector<std::string>& messages)
{
    if (!overrides.is_object()) return;
    for (const auto& [key, value] : overrides.items()) {
        const QualitySettingInfo* info = FindQualitySetting(key);
        if (!info) {
            messages.push_back("Unknown graphics setting \"" + key + "\" is ignored");
        } else if (value.is_boolean() && info->kind == QualitySettingKind::Toggle) {
            info->set(settings, value.get<bool>() ? 1.0 : 0.0);
        } else if (value.is_number() && info->kind != QualitySettingKind::Toggle) {
            SetQualitySetting(settings, *info, value.get<double>());
            if (info->get(settings) != value.get<double>()) {
                messages.push_back("Graphics setting \"" + key + "\" is out of range: " +
                                   json(info->get(settings)).dump() + " is used instead of " + value.dump());
            }
        } else {
            messages.push_back("Graphics setting \"" + key + "\" has a value of the wrong type and is ignored");
        }
    }
}

json QualityToJson(const RendererQualitySettings& settings)
{
    json out = json::object();
    for (const QualitySettingInfo& info : kSettings) {
        const double value = info.get(settings);
        if (info.kind == QualitySettingKind::Toggle) out[info.key] = value != 0.0;
        else if (info.kind == QualitySettingKind::Scale) out[info.key] = value;
        else out[info.key] = uint32_t(value);
    }
    return out;
}

std::vector<std::string> QualityChangesNeedingRestart(const RendererQualitySettings& running,
                                                      const RendererQualitySettings& wanted)
{
    std::vector<std::string> changes;
    if (wanted.rayTracing && !running.rayTracing) changes.push_back("rayTracing");
    if (wanted.meshDetailError > 0.0 && running.meshDetailError <= 0.0) changes.push_back("meshDetailError");
    return changes;
}

bool IsQualityProfile(std::string_view id)
{
    return std::any_of(std::begin(kQualityProfiles), std::end(kQualityProfiles), [&](const char* p) { return id == p; });
}

RendererQualitySettings BuiltInQuality(const RendererProfile& renderer, std::string_view profile)
{
    RendererQualitySettings s; // Standard Fidelity, High
    if (profile == "ultra") {
        s.skySize = 8192;
        s.reflectionSize = 1024;
    } else if (profile == "medium") {
        s.skySize = 2048;
        s.reflectionSize = 256;
    } else if (profile == "low") {
        s.skySize = 1024;
        s.reflectionSize = 128;
    }
    if (renderer.id == "standard.performance") {
        s.rayTracing = false;
        s.localLights = 16;
        if (profile == "ultra") return s; // Fidelity's High without ray tracing
        s.sunShadowResolution = 2048;
        s.sunShadowCascades = 3;
        s.localShadowResolution = 256;
        s.shadowedPointLights = 2;
        s.shadowedSpotLights = 4;
        if (profile == "medium") {
            s.sunShadowCascades = 2;
            s.shadowedPointLights = 1;
            s.shadowedSpotLights = 2;
            s.filmEffects = false;
            s.maxTextureSize = 2048;
        } else if (profile == "low") {
            s.sunShadowResolution = 1024;
            s.sunShadowCascades = 2;
            s.localShadowResolution = 128;
            s.shadowedPointLights = 0;
            s.shadowedSpotLights = 1;
            s.localLights = 8;
            s.bloom = false;
            s.filmEffects = false;
            s.maxTextureSize = 1024;
        }
        return s;
    }
    if (profile == "ultra") {
        s.sunShadowResolution = 8192;
        s.localShadowResolution = 1024;
    } else if (profile == "medium") {
        s.sunShadowResolution = 2048;
        s.localShadowResolution = 256;
        s.shadowedPointLights = 2;
        s.shadowedSpotLights = 4;
        s.maxTextureSize = 2048;
    } else if (profile == "low") {
        s.sunShadowResolution = 2048;
        s.sunShadowCascades = 2;
        s.localShadowResolution = 256;
        s.shadowedPointLights = 1;
        s.shadowedSpotLights = 2;
        s.localLights = 8;
        s.rayTracing = false;
        s.bloom = false;
        s.filmEffects = false;
        s.maxTextureSize = 1024;
    }
    return s;
}

bool GraphicsConfigFromJson(const json& document, GraphicsConfig& config, std::string& error)
{
    config = {};
    GraphicsConfig read;
    if (!document.is_object()) {
        error = "it must be a JSON object";
        return false;
    }
    std::vector<std::string> required;
    if (!ReadString(document, "defaultRenderer", read.defaultRenderer, error) ||
        !ReadString(document, "defaultProfile", read.defaultProfile, error)) {
        return false;
    }
    read.allowedRenderers = {read.defaultRenderer}; // without a list, a project supports its default renderer
    if (!ReadStrings(document, "allowedRenderers", read.allowedRenderers, error) ||
        !ReadStrings(document, "fallbackRenderers", read.fallbackRenderers, error) ||
        !ReadStrings(document, "requiredCapabilities", required, error)) {
        return false;
    }
    for (const std::string& name : required) {
        const auto it = std::find_if(std::begin(kDeviceKeys), std::end(kDeviceKeys),
                                     [&](const auto& entry) { return name == entry.first; });
        if (it == std::end(kDeviceKeys)) {
            error = "\"requiredCapabilities\" has \"" + name + "\", which is not a device capability";
            return false;
        }
        read.requiredDevice |= uint32_t(it->second);
    }
    read.defaultRenderer = Canonical(read.defaultRenderer);
    for (std::string& id : read.allowedRenderers) id = Canonical(id);
    for (std::string& id : read.fallbackRenderers) id = Canonical(id);
    if (const auto it = document.find("profiles"); it != document.end()) {
        if (!it->is_object()) {
            error = "\"profiles\" must be an object";
            return false;
        }
        for (const auto& [name, value] : it->items()) {
            QualityProfileConfig profile;
            if (!value.is_object() || !ReadString(value, "renderer", profile.renderer, error) ||
                (value.contains("settings") && !value["settings"].is_object())) {
                error = "profile \"" + name + "\" has the wrong shape";
                return false;
            }
            if (!profile.renderer.empty()) profile.renderer = Canonical(profile.renderer);
            profile.settings = value.value("settings", json::object());
            read.profiles[name] = std::move(profile);
        }
    }
    if (const auto it = document.find("rendererSettings"); it != document.end()) {
        if (!it->is_object() ||
            !std::all_of(it->begin(), it->end(), [](const json& value) { return value.is_object(); })) {
            error = "\"rendererSettings\" must hold one object per renderer";
            return false;
        }
        for (const auto& [id, value] : it->items()) read.rendererSettings[Canonical(id)] = value;
    }
    config = std::move(read);
    return true;
}

json GraphicsConfigToJson(const GraphicsConfig& config)
{
    json required = json::array();
    for (const auto& [name, capability] : kDeviceKeys) {
        if (config.requiredDevice & uint32_t(capability)) required.push_back(name);
    }
    json profiles = json::object();
    for (const auto& [name, profile] : config.profiles) {
        json entry = json::object();
        if (!profile.renderer.empty()) entry["renderer"] = profile.renderer;
        if (!profile.settings.empty()) entry["settings"] = profile.settings;
        if (!entry.empty()) profiles[name] = std::move(entry);
    }
    json rendererSettings = json::object();
    for (const auto& [id, settings] : config.rendererSettings) {
        if (!settings.empty()) rendererSettings[id] = settings;
    }
    return {{"version", 1},
            {"defaultRenderer", config.defaultRenderer},
            {"allowedRenderers", config.allowedRenderers},
            {"fallbackRenderers", config.fallbackRenderers},
            {"defaultProfile", config.defaultProfile},
            {"requiredCapabilities", std::move(required)},
            {"profiles", std::move(profiles)},
            {"rendererSettings", std::move(rendererSettings)}};
}

bool LoadGraphicsConfig(const std::string& root, GraphicsConfig& config, std::string& error)
{
    config = {};
    const std::filesystem::path path = std::filesystem::path(root) / kGraphicsConfigFile;
    std::error_code ec;
    if (root.empty()) return true;
    if (!std::filesystem::exists(path, ec)) {
        ImportLegacyProjectQuality(root, config);
        return true;
    }
    const json document = json::parse(ReadText(path), nullptr, false);
    std::string why = "it is not valid JSON";
    if (!document.is_discarded() && GraphicsConfigFromJson(document, config, why)) return true;
    error = path.string() + " cannot be used: " + why + ". Correct it, or delete it to use the defaults.";
    return false;
}

GraphicsConfig NewProjectGraphicsConfig()
{
    GraphicsConfig config;
    config.profiles["high"].settings["dynamicGi"] = 1;
    config.profiles["ultra"].settings["dynamicGi"] = 2;
    return config;
}

bool SaveGraphicsConfig(const std::string& root, const GraphicsConfig& config, std::string& error)
{
    const std::filesystem::path path = std::filesystem::path(root) / kGraphicsConfigFile;
    json document = json::object();
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        const json existing = json::parse(ReadText(path), nullptr, false);
        if (existing.is_object()) document = existing;
    }
    document.update(GraphicsConfigToJson(config));
    if (!config.importedFrom.empty()) document["importedFrom"] = config.importedFrom;
    return WriteText(path, document.dump(2) + "\n", error);
}

std::vector<std::string> ValidateGraphicsConfig(const GraphicsConfig& config)
{
    std::vector<std::string> problems;
    const auto available = [&](const std::string& id, const std::string& where) {
        const RendererProfile* profile = FindRendererProfile(id);
        if (!profile) problems.push_back(where + " names \"" + id + "\", which is not a renderer");
        else if (!profile->implemented) problems.push_back(where + " names " + profile->name + ", which is not available yet");
    };
    const auto allowed = [&](const std::string& id, const std::string& where) {
        if (!Contains(config.allowedRenderers, id)) {
            problems.push_back(where + " uses \"" + id + "\", which is not one of the allowed renderers");
        }
    };
    if (config.allowedRenderers.empty()) problems.push_back("No renderer is allowed");
    for (const std::string& id : config.allowedRenderers) available(id, "The allowed renderer list");
    allowed(config.defaultRenderer, "The project default");
    for (const std::string& id : config.fallbackRenderers) allowed(id, "The fallback list");
    if (!IsQualityProfile(config.defaultProfile)) {
        problems.push_back("The default quality profile \"" + config.defaultProfile + "\" does not exist");
    }
    const auto settings = [&](const json& overrides, const std::string& where) {
        RendererQualitySettings scratch;
        std::vector<std::string> messages;
        ApplyQualityOverrides(scratch, overrides, messages);
        for (const std::string& message : messages) problems.push_back(where + ": " + message);
    };
    for (const auto& [name, profile] : config.profiles) {
        if (!IsQualityProfile(name)) problems.push_back("Quality profile \"" + name + "\" does not exist");
        if (!profile.renderer.empty()) allowed(profile.renderer, "Quality profile \"" + name + "\"");
        settings(profile.settings, "Quality profile \"" + name + "\"");
    }
    for (const auto& [id, overrides] : config.rendererSettings) {
        available(id, "The renderer settings");
        settings(overrides, "Settings of \"" + id + "\"");
    }
    return problems;
}

bool DrawsMeshLevels(const GraphicsConfig& config)
{
    std::vector<std::string> ignored;
    for (const std::string& id : config.allowedRenderers) {
        const RendererProfile* renderer = FindRendererProfile(id);
        if (!renderer) continue;
        for (const char* profile : kQualityProfiles) {
            if (ResolveQuality(config, *renderer, profile, {}, ignored).meshDetailError > 0.0) return true;
        }
    }
    return false;
}

uint32_t MaterialProgramsFor(const GraphicsConfig& config)
{
    uint32_t programs = 0;
    for (const std::string& id : config.allowedRenderers) {
        if (const RendererProfile* profile = FindRendererProfile(id)) programs |= profile->materialPrograms;
    }
    return programs;
}

UserGraphicsSettings LoadUserGraphicsSettings(const std::string& path, std::string& error)
{
    UserGraphicsSettings settings;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return settings;
    const json document = json::parse(ReadText(path), nullptr, false);
    std::string why = "it is not a JSON object";
    if (document.is_object() && ReadString(document, "renderer", settings.renderer, why) &&
        ReadString(document, "profile", settings.profile, why)) {
        if (const auto it = document.find("custom"); it != document.end() && it->is_object()) settings.custom = *it;
        if (const auto it = document.find("always"); it != document.end() && it->is_object()) settings.always = *it;
        return settings;
    }
    error = "Saved graphics settings are ignored (" + path + ": " + why + ")";
    return {};
}

bool ImportLegacyUserGraphics(const std::string& path, const std::string& legacyIni, UserGraphicsSettings& settings,
                              std::string& error)
{
    std::error_code ec;
    if (std::filesystem::exists(path, ec) || ec || !std::filesystem::exists(legacyIni, ec)) return false;
    std::ifstream in(legacyIni);
    std::string line, tier;
    json upscaling = json::object();
    while (std::getline(in, line)) {
        const size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        std::string key = line.substr(0, equals);
        std::erase_if(key, [](unsigned char c) { return std::isspace(c) != 0; });
        const std::string value = line.substr(equals + 1);
        if (key == "quality") {
            if (tier.empty()) tier = LegacyTier(value);
        } else {
            ImportLegacyResolution(upscaling, key, value);
        }
    }
    FinishLegacyResolution(upscaling);
    if (tier.empty() && upscaling.empty()) return false;
    settings.profile = tier;
    settings.always = upscaling;
    SaveUserGraphicsSettings(path, settings, error);
    return true;
}

bool SaveUserGraphicsSettings(const std::string& path, const UserGraphicsSettings& settings, std::string& error)
{
    json document = {{"version", 1}};
    if (!settings.renderer.empty()) document["renderer"] = settings.renderer;
    if (!settings.profile.empty()) document["profile"] = settings.profile;
    if (!settings.custom.empty()) document["custom"] = settings.custom;
    if (!settings.always.empty()) document["always"] = settings.always;
    return WriteText(path, document.dump(2) + "\n", error);
}

const char* RendererChoiceName(RendererChoice choice)
{
    switch (choice) {
    case RendererChoice::ProjectDefault: return "project default";
    case RendererChoice::QualityProfile: return "quality profile";
    case RendererChoice::UserSettings: return "saved graphics settings";
    case RendererChoice::Override: return "startup override";
    }
    return "";
}

std::string WhyRendererUnavailable(const RendererProfile& renderer, const GraphicsConfig& config, const DeviceProfile* device)
{
    if (!renderer.implemented) return renderer.name + " is not available in this version of the engine";
    if (!device) return {};
    const std::string on = device->name.empty() ? "this graphics device" : device->name;
    if (const uint32_t missing = renderer.requiredDevice & ~device->capabilities) {
        return renderer.name + " needs " + DeviceCapabilityNames(missing) + ", which " + on + " does not support";
    }
    if (const uint32_t missing = config.requiredDevice & ~device->capabilities) {
        return "This project needs " + DeviceCapabilityNames(missing) + ", which " + on + " does not support";
    }
    return {};
}

RendererQualitySettings ResolveQuality(const GraphicsConfig& config, const RendererProfile& renderer,
                                       const std::string& profile, const UserGraphicsSettings& user,
                                       std::vector<std::string>& messages)
{
    RendererQualitySettings settings = BuiltInQuality(renderer, profile);
    if (const auto it = config.rendererSettings.find(renderer.id); it != config.rendererSettings.end()) {
        ApplyQualityOverrides(settings, it->second, messages);
    }
    if (const auto it = config.profiles.find(profile); it != config.profiles.end()) {
        ApplyQualityOverrides(settings, it->second.settings, messages);
    }
    if (profile == kCustomQualityProfile) ApplyQualityOverrides(settings, user.custom, messages);
    ApplyQualityOverrides(settings, user.always, messages);
    for (const std::string& key : renderer.unsupportedSettings) {
        const QualitySettingInfo* info = FindQualitySetting(key);
        if (!info || info->get(settings) == 0.0) continue;
        info->set(settings, 0.0);
        messages.push_back(renderer.name + " does not provide \"" + key + "\"; it is off");
    }
    return settings;
}

void AddEnvironmentOverrides(GraphicsRequest& request)
{
    if (const char* renderer = std::getenv("HEPHAESTUS_RENDERER"); renderer && request.rendererOverride.empty()) {
        request.rendererOverride = renderer;
    }
    if (const char* profile = std::getenv("HEPHAESTUS_QUALITY"); profile && request.profileOverride.empty()) {
        request.profileOverride = profile;
    }
}

GraphicsSelection ResolveGraphics(const GraphicsRequest& request)
{
    const GraphicsConfig& config = request.config;
    GraphicsSelection out;

    out.profile = config.defaultProfile;
    for (const std::string& wanted : {request.user.profile, request.profileOverride}) {
        if (wanted.empty()) continue;
        if (IsQualityProfile(wanted)) out.profile = wanted;
        else out.messages.push_back("Quality profile \"" + wanted + "\" does not exist; \"" + out.profile + "\" is used");
    }
    if (!IsQualityProfile(out.profile)) {
        out.messages.push_back("Quality profile \"" + out.profile + "\" does not exist; \"high\" is used");
        out.profile = "high";
    }

    const auto mapped = config.profiles.find(out.profile);
    if (!request.rendererOverride.empty()) {
        out.choice = RendererChoice::Override;
        out.requested = request.rendererOverride;
    } else if (!request.user.renderer.empty()) {
        out.choice = RendererChoice::UserSettings;
        out.requested = request.user.renderer;
    } else if (mapped != config.profiles.end() && !mapped->second.renderer.empty()) {
        out.choice = RendererChoice::QualityProfile;
        out.requested = mapped->second.renderer;
    } else {
        out.requested = config.defaultRenderer;
    }
    out.requested = Canonical(out.requested);

    std::vector<std::string> candidates{out.requested};
    candidates.insert(candidates.end(), config.fallbackRenderers.begin(), config.fallbackRenderers.end());
    // A player's or profile's choice is a preference: the project default always remains. An override is a demand.
    if (out.choice == RendererChoice::UserSettings || out.choice == RendererChoice::QualityProfile) {
        candidates.push_back(config.defaultRenderer);
    }

    std::string reasons;
    std::vector<std::string> tried;
    for (const std::string& id : candidates) {
        if (Contains(tried, id)) continue;
        tried.push_back(id);
        const RendererProfile* profile = FindRendererProfile(id);
        std::string why;
        const bool allowed = Contains(config.allowedRenderers, id);
        if (!profile) {
            why = "\"" + id + "\" is not a renderer";
        } else if (why = WhyRendererUnavailable(*profile, config, request.device); why.empty() && !allowed) {
            if (request.packaged || out.choice != RendererChoice::Override) {
                why = profile->name + " is not one of this project's allowed renderers";
            } else {
                out.messages.push_back(profile->name + " is not one of this project's allowed renderers; it runs because "
                                       "this is an unpackaged project, and a package would not include it");
            }
        }
        if (why.empty()) {
            out.renderer = profile;
            out.fallback = id != out.requested;
            if (out.fallback) {
                out.messages.insert(out.messages.begin(), "Renderer fallback: " + profile->name + " is used instead of \"" +
                                                              out.requested + "\" (" + RendererChoiceName(out.choice) +
                                                              "). " + reasons);
            }
            out.settings = ResolveQuality(config, *profile, out.profile, request.user, out.messages);
            ApplyQualityOverrides(out.settings, request.settingOverrides, out.messages);
            return out;
        }
        reasons += (reasons.empty() ? "" : " ") + why + ".";
    }
    out.error = "No renderer can run. " + reasons;
    if (config.fallbackRenderers.empty()) out.error += " The project configures no fallback renderer.";
    out.error += " Update the graphics driver, use a device with the missing features, or choose another renderer in "
                 "Project Settings > Graphics (.hephaestus/graphics.json) or with --renderer.";
    return out;
}

} // namespace Hephaestus

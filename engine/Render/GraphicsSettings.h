#pragma once

// Renderer selection and graphics quality, shared by the editor, the packaged game, the cooker and the validator.
// Pure: no device, window or Qt. A project's choices live in <project>/.hephaestus/graphics.json, which packages carry;
// a project without that file uses Standard Fidelity at High, which is what the engine drew before renderers could be
// chosen. docs/universal-rendering/MULTI_RENDERER_ARCHITECTURE.md describes the contract and the precedence.

#include "../Material/MaterialCompatibility.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Hephaestus {

inline constexpr uint32_t kMaxLocalLights = 512;
inline constexpr double kMinRenderScale = 0.5;

/// What makes the full-size picture when the scene is drawn smaller (UpscalerName, "engine", "fsr1", "fsr3").
/// Engine: temporal accumulation where it is on, otherwise bilinear. Fsr1: AMD FSR 1, spatial. Fsr3: AMD FSR 3.1,
/// temporal; needs amd_fidelityfx_vk.dll, otherwise the engine's is used.
enum class Upscaler : uint32_t { Engine, Fsr1, Fsr3 };

/// What a renderer draws with, independent of which renderer it is. The defaults are Standard Fidelity's High.
/// Every setting changes live except enabling ray tracing, whose shaders are chosen when the renderer starts.
struct RendererQualitySettings {
    uint32_t sunShadowResolution = 4096;  ///< the sun's shadow atlas, 2x2 cascades
    uint32_t sunShadowCascades = 4;       ///< 0: the sun casts no shadow-mapped shadows
    uint32_t localShadowResolution = 512; ///< one spot light's or point light face's tile
    uint32_t shadowedPointLights = 4;     ///< the ones that light most of the view (LightImportance.h)
    uint32_t shadowedSpotLights = 8;      ///< area lights count as spot lights
    uint32_t localLights = kMaxLocalLights; ///< point lights, and as many spot lights, that light the scene; lower limits keep the nearest
    bool globalIllumination = true;       ///< probe volumes
    bool reflections = true;              ///< environment reflections
    bool rayTracing = true;               ///< hardware ray queries where the device and the scene use them
    bool bloom = true;
    bool filmEffects = true;              ///< vignette, grain and scanlines
    double renderScale = 1.0;             ///< of the target's size; below 1 the image is upscaled
    Upscaler upscaler = Upscaler::Engine; ///< only used while the scene is drawn smaller than the target
    bool dynamicResolution = false;       ///< lowers the scale from renderScale, to minimumRenderScale, to hold targetFps
    double minimumRenderScale = kMinRenderScale;
    uint32_t targetFps = 60;
    /// Meshes draw a coarser version of themselves while it strays at most this many pixels; 0: always the original.
    /// The coarser versions are made as meshes load, so turning it on needs a restart.
    double meshDetailError = 0.0;
    uint32_t maxTextureSize = 0;          ///< longer side of material textures; 0: full size
    uint32_t skySize = 4096;              ///< an HDRI sky's width as drawn; twice that (at most 8192) where it is compressed
    uint32_t reflectionSize = 512;        ///< the width of the smaller sky that surfaces reflect
    bool softSunShadows = true;           ///< the sun's shadow edges widen with distance, from its angular size
    // Off unless a project or player asks for them; nothing is allocated, compiled in or recorded for one that is off.
    bool temporal = false;                ///< accumulates jittered frames: smooth edges, steady shadows and reflections
    uint32_t dynamicGi = 0;               ///< camera-following probe grids, ray traced: 1 24x12x24 probes, 2 32x16x32
    uint32_t rayTracedReflections = 0;    ///< 1 mirrors, 2 glossy surfaces too
    bool screenSpaceReflections = false;  ///< from the previous frame, where reflections are not ray traced
    bool operator==(const RendererQualitySettings&) const = default;
};

enum class QualitySettingKind : uint8_t { Toggle, Count, PowerOfTwo, Scale }; ///< Scale: any number in the range

/// One setting's description: files, the editor, scripts and the resolver all go through this table.
struct QualitySettingInfo {
    const char* key;
    const char* label;
    const char* description;
    QualitySettingKind kind;
    double minimum;
    double maximum;
    bool zeroAllowed; ///< PowerOfTwo: 0 means "no limit"
    double (*get)(const RendererQualitySettings&);
    void (*set)(RendererQualitySettings&, double);
};
std::span<const QualitySettingInfo> QualitySettings();
const QualitySettingInfo* FindQualitySetting(std::string_view key);
/// Clamped to the setting's range (powers of two are rounded down).
void SetQualitySetting(RendererQualitySettings& settings, const QualitySettingInfo& info, double value);
/// Applies {"key": value} overrides; unknown keys and values of the wrong type are reported and skipped.
void ApplyQualityOverrides(RendererQualitySettings& settings, const nlohmann::json& overrides,
                           std::vector<std::string>& messages);
nlohmann::json QualityToJson(const RendererQualitySettings& settings);

/// A player-facing way to choose renderScale, temporal and dynamicResolution together. No profile uses anything but
/// Native, and nothing picks another one by itself.
struct UpscalingMode {
    const char* name; ///< Native, NativeAA, Quality, Balanced, Performance, Dynamic
    double renderScale;
    bool temporal;    ///< false: as the profile has it
    bool dynamic;
};
std::span<const UpscalingMode> UpscalingModes();
/// By name, ignoring case and spaces; null when unknown.
const UpscalingMode* FindUpscalingMode(std::string_view name);
/// The mode these settings amount to; null for a scale no mode has.
const UpscalingMode* UpscalingModeOf(const RendererQualitySettings& settings);
/// Puts the mode's settings into overrides, replacing an earlier mode's.
void SetUpscalingMode(nlohmann::json& overrides, const UpscalingMode& mode);
const char* UpscalerName(Upscaler upscaler);
/// "Engine", "FSR1" ("FSR 1"), "FSR3" ("FSR 3.1"), ignoring case and spaces; false when unknown.
bool ParseUpscaler(std::string_view name, Upscaler& upscaler);

/// Wanted settings a renderer still does not run with after SetQuality: they take effect when it restarts.
std::vector<std::string> QualityChangesNeedingRestart(const RendererQualitySettings& running,
                                                      const RendererQualitySettings& wanted);

inline constexpr const char* kQualityProfiles[] = {"low", "medium", "high", "ultra", "custom"};
inline constexpr const char* kCustomQualityProfile = "custom";
bool IsQualityProfile(std::string_view id);
/// A renderer's own defaults for a profile ("custom" starts from "high").
RendererQualitySettings BuiltInQuality(const RendererProfile& renderer, std::string_view profile);

/// A profile as a project configures it.
struct QualityProfileConfig {
    std::string renderer;    ///< empty: the project's default renderer
    nlohmann::json settings = nlohmann::json::object(); ///< overrides of the renderer's own defaults
};

/// A project's graphics configuration.
struct GraphicsConfig {
    std::string defaultRenderer = "standard.fidelity";
    std::vector<std::string> allowedRenderers = {"standard.fidelity"}; ///< what packages support
    std::vector<std::string> fallbackRenderers; ///< tried in order when the requested one cannot run; empty: none
    std::string defaultProfile = "high";
    uint32_t requiredDevice = 0;                ///< DeviceCapability bits the project cannot run without
    std::map<std::string, QualityProfileConfig> profiles;
    std::map<std::string, nlohmann::json> rendererSettings; ///< overrides per renderer, in every profile
    std::string importedFrom;                   ///< set when an older engine's settings were read; see LoadGraphicsConfig
};

inline constexpr const char* kGraphicsConfigFile = ".hephaestus/graphics.json";

/// Reads a project's or package's configuration. True with the defaults when it has no file; false with `error` when
/// the file is unreadable or has the wrong shape (config is then the defaults).
/// A project without the file that stored one visual quality tier (rendering.quality in project_settings.json) gets
/// profiles that draw what those tiers drew, and importedFrom says so. Only saving makes that permanent; the file, once
/// there, always wins, and the old setting is left alone.
bool LoadGraphicsConfig(const std::string& root, GraphicsConfig& config, std::string& error);
/// What a new project starts with: the defaults, with ray-traced global illumination in High and Ultra on devices that
/// can. Existing projects keep what they had.
GraphicsConfig NewProjectGraphicsConfig();
/// Writes it, keeping keys this version does not know.
bool SaveGraphicsConfig(const std::string& root, const GraphicsConfig& config, std::string& error);
bool GraphicsConfigFromJson(const nlohmann::json& document, GraphicsConfig& config, std::string& error);
nlohmann::json GraphicsConfigToJson(const GraphicsConfig& config);
/// What would fail at startup or package something unusable; empty when the configuration is sound.
std::vector<std::string> ValidateGraphicsConfig(const GraphicsConfig& config);
/// MaterialProgramKind bits the allowed renderers draw with: what cooking ships.
uint32_t MaterialProgramsFor(const GraphicsConfig& config);
/// Whether any allowed renderer draws simpler mesh versions (meshDetailError) in any profile: what a package prepares.
bool DrawsMeshLevels(const GraphicsConfig& config);

/// What a player chose, kept in the game's user data.
struct UserGraphicsSettings {
    std::string renderer; ///< empty: not chosen
    std::string profile;  ///< empty: not chosen
    nlohmann::json custom = nlohmann::json::object(); ///< settings of the custom profile
    nlohmann::json always = nlohmann::json::object(); ///< settings that hold in every profile (the upscaling choice)
};
/// A missing or damaged file is an empty choice (damage is reported in `error`).
UserGraphicsSettings LoadUserGraphicsSettings(const std::string& path, std::string& error);
/// Once, for a player of a game made with an older engine: when `path` does not exist and the graphics.ini at `legacyIni`
/// holds a quality tier or an upscaling choice, `settings` becomes that choice and is saved to `path`. The ini is never changed, and never read
/// again once `path` exists. True when a choice was imported; `error` when it could not be saved (it is tried again next
/// time).
bool ImportLegacyUserGraphics(const std::string& path, const std::string& legacyIni, UserGraphicsSettings& settings,
                              std::string& error);
bool SaveUserGraphicsSettings(const std::string& path, const UserGraphicsSettings& settings, std::string& error);

enum class RendererChoice : uint8_t { ProjectDefault, QualityProfile, UserSettings, Override };
const char* RendererChoiceName(RendererChoice choice);

struct GraphicsRequest {
    GraphicsConfig config;
    UserGraphicsSettings user;
    std::string rendererOverride; ///< command line or environment
    std::string profileOverride;
    nlohmann::json settingOverrides = nlohmann::json::object(); ///< command line; apply after everything else
    const DeviceProfile* device = nullptr; ///< null: the device is not considered
    /// Packages: only allowed renderers can run, their data is all that was cooked. Unpackaged projects may override it.
    bool packaged = false;
};

/// What to start, or why nothing can.
struct GraphicsSelection {
    const RendererProfile* renderer = nullptr; ///< null: `error` says why and what to do
    std::string requested;                     ///< the canonical id asked for
    RendererChoice choice = RendererChoice::ProjectDefault;
    bool fallback = false;                     ///< renderer is not the requested one; `messages` says why
    std::string profile;
    RendererQualitySettings settings;
    std::vector<std::string> messages; ///< for the log: fallbacks and ignored settings
    std::string error;
};

/// Adds the HEPHAESTUS_RENDERER and HEPHAESTUS_QUALITY environment overrides (tests and diagnostics) where the request
/// has none of its own.
void AddEnvironmentOverrides(GraphicsRequest& request);

/// What a running game needs to offer its player graphics options (Lua's Graphics table).
struct GraphicsSession {
    GraphicsRequest request; ///< as resolved at startup; `user` follows the player's choices
    DeviceProfile device;    ///< request.device points here
    std::string profile;     ///< in effect
    std::string userPath;    ///< where choices are saved; empty: they last for this session (Play in the editor)
};

/// Renderer: override, then the player's choice, then the active profile's mapping, then the project default.
/// Profile: override, then the player's choice, then the project default. A renderer that cannot run is replaced only
/// by the project's fallback list (and, for a player's or profile's choice, the project default), with the reason.
GraphicsSelection ResolveGraphics(const GraphicsRequest& request);
/// Settings of a renderer in a profile: its own defaults, then the project's renderer and profile overrides, then the
/// player's (UserGraphicsSettings). Unsupported settings are turned off.
RendererQualitySettings ResolveQuality(const GraphicsConfig& config, const RendererProfile& renderer,
                                       const std::string& profile, const UserGraphicsSettings& user,
                                       std::vector<std::string>& messages);
/// Why a renderer cannot run here; empty when it can.
std::string WhyRendererUnavailable(const RendererProfile& renderer, const GraphicsConfig& config,
                                   const DeviceProfile* device);

} // namespace Hephaestus

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace Hephaestus {

// One visual quality tier chooses the whole lighting path.
enum class RenderQuality { Low, Medium, High, Ultra };

// What a tier turns on once the GPU's ray tracing support is known.
struct RenderQualityProfile {
    RenderQuality requested = RenderQuality::High;
    RenderQuality lighting = RenderQuality::High;  // what GI, reflections and traced shadows actually run as
    bool rayTracing = false;           // ray-traced GI, reflections and per-light ray-traced shadows
    bool softSunShadows = true;        // PCSS from the sun's angular size
    bool localShadows = true;          // shadow maps for point and spot lights
    // Shadow-map budget for point and spot lights (a point light takes six 512 tiles, a spot one; the atlas holds 32).
    // The most important lights in view get them (EngineFrameRenderer LightImportance).
    int shadowedPointLights = 4;
    int shadowedSpotLights = 8;
    // Environment (EnvironmentResources): the visible sky's and the reflection map's widths, from the source HDRI.
    uint32_t skyWidth = 4096;
    uint32_t reflectionWidth = 512;
    // The sky's width when it is BC6H (an eighth of half floats' memory), so lower tiers keep a sharper sky.
    uint32_t compressedSkyWidth = 8192;
};

const char* RenderQualityName(RenderQuality quality);
// Case-insensitive "Low", "Medium", "High" or "Ultra".
std::optional<RenderQuality> ParseRenderQuality(std::string_view text);
// High on GPUs with hardware ray tracing, Medium otherwise.
RenderQuality DefaultRenderQuality(bool rayTracingAvailable);
// High and Ultra run as Medium for lighting on GPUs without hardware ray tracing.
RenderQualityProfile ResolveRenderQuality(RenderQuality requested, bool rayTracingAvailable);

// How the picture is made from what the scene is drawn at, independent of the quality tier. Native draws at full
// size as before; Native AA adds temporal anti-aliasing; Quality, Balanced and Performance draw at 67%, 58% and 50%
// of each side and upscale temporally; Dynamic moves between 50% and full size to hold the target frame rate.
enum class UpscaleMode { Native, NativeAA, Quality, Balanced, Performance, Dynamic };

const char* UpscaleModeName(UpscaleMode mode);
// Case-insensitive; "NativeAA" also reads "Native AA".
std::optional<UpscaleMode> ParseUpscaleMode(std::string_view text);
// The fraction of each side drawn (Dynamic's largest).
float UpscaleRenderScale(UpscaleMode mode);

// What makes the full-size picture from the smaller one: the engine's own temporal upscaler, AMD FSR 1 (spatial:
// sharp and cheap, no temporal anti-aliasing) or AMD FSR 3.1 (temporal; needs amd_fidelityfx_vk.dll, otherwise the
// engine's is used).
enum class Upscaler { Engine, Fsr1, Fsr3 };

const char* UpscalerName(Upscaler upscaler);
// Case-insensitive: "Engine", "FSR1" ("FSR 1"), "FSR3" ("FSR 3", "FSR 3.1").
std::optional<Upscaler> ParseUpscaler(std::string_view text);

struct UpscaleSettings {
    UpscaleMode mode = UpscaleMode::Native;
    Upscaler upscaler = Upscaler::Engine;
    float targetFps = 60.0f; ///< what Dynamic holds
    float dynamicMin = 0.5f; ///< Dynamic's smallest share of each side drawn
    float dynamicMax = 1.0f; ///< and its largest
};

// A player's saved tier: an ini file with "quality = <name>" (the packaged game's graphics.ini).
std::optional<RenderQuality> ReadRenderQualityFile(const std::filesystem::path& file);
bool WriteRenderQualityFile(const std::filesystem::path& file, RenderQuality quality);
// The same file's "upscaling = <mode>", "upscaler = <name>" and "target_fps = <n>"; `defaults` for keys absent
// (the project's own, from game.ini, under a player's saved choices).
UpscaleSettings ReadUpscaleSettings(const std::filesystem::path& file, UpscaleSettings defaults = {});
// Writes every setting (quality, upscaling, target frame rate).
bool WriteGraphicsSettings(const std::filesystem::path& file, RenderQuality quality, const UpscaleSettings& upscale);

} // namespace Hephaestus

#include "RenderQuality.h"

#include <cctype>
#include <fstream>
#include <algorithm>
#include <cmath>
#include <string>

namespace Hephaestus {

const char* RenderQualityName(RenderQuality quality) {
    switch (quality) {
    case RenderQuality::Low: return "Low";
    case RenderQuality::Medium: return "Medium";
    case RenderQuality::High: return "High";
    case RenderQuality::Ultra: return "Ultra";
    }
    return "High";
}

std::optional<RenderQuality> ParseRenderQuality(std::string_view text) {
    std::string lower;
    for (char c : text) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    if (lower == "low") return RenderQuality::Low;
    if (lower == "medium") return RenderQuality::Medium;
    if (lower == "high") return RenderQuality::High;
    if (lower == "ultra") return RenderQuality::Ultra;
    return std::nullopt;
}

RenderQuality DefaultRenderQuality(bool rayTracingAvailable) {
    return rayTracingAvailable ? RenderQuality::High : RenderQuality::Medium;
}

RenderQualityProfile ResolveRenderQuality(RenderQuality requested, bool rayTracingAvailable) {
    RenderQualityProfile profile;
    profile.requested = requested;
    const bool wantsRayTracing = requested == RenderQuality::High || requested == RenderQuality::Ultra;
    profile.rayTracing = wantsRayTracing && rayTracingAvailable;
    profile.lighting = wantsRayTracing && !rayTracingAvailable ? RenderQuality::Medium : requested;
    profile.softSunShadows = requested != RenderQuality::Low;
    profile.localShadows = requested != RenderQuality::Low;
    // Medium (the Deck's tier) halves the shadow budget; Low has none.
    profile.shadowedPointLights = requested == RenderQuality::Low ? 0 : requested == RenderQuality::Medium ? 2 : 4;
    profile.shadowedSpotLights = requested == RenderQuality::Low ? 0 : requested == RenderQuality::Medium ? 4 : 8;
    // An 8k sky is 256 MB as half floats; each tier down quarters it.
    profile.skyWidth = requested == RenderQuality::Low ? 1024 : requested == RenderQuality::Medium ? 2048
                     : requested == RenderQuality::High ? 4096 : 8192;
    profile.reflectionWidth = requested == RenderQuality::Low ? 128 : requested == RenderQuality::Medium ? 256
                            : requested == RenderQuality::High ? 512 : 1024;
    // BC6H: Low's 2048 sky is 2 MB (its 1024 half-float sky is 4 MB), Ultra's 8192 32 MB instead of 256.
    profile.compressedSkyWidth = requested == RenderQuality::Low ? 2048 : requested == RenderQuality::Medium ? 4096 : 8192;
    return profile;
}

std::optional<RenderQuality> ReadRenderQualityFile(const std::filesystem::path& file) {
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        key.erase(0, key.find_first_not_of(" \t"));
        key.erase(key.find_last_not_of(" \t") + 1);
        if (key == "quality") return ParseRenderQuality(line.substr(eq + 1));
    }
    return std::nullopt;
}

bool WriteRenderQualityFile(const std::filesystem::path& file, RenderQuality quality) {
    // The upscaling settings in the file are kept.
    return WriteGraphicsSettings(file, quality, ReadUpscaleSettings(file));
}

const char* UpscaleModeName(UpscaleMode mode) {
    switch (mode) {
    case UpscaleMode::NativeAA: return "NativeAA";
    case UpscaleMode::Quality: return "Quality";
    case UpscaleMode::Balanced: return "Balanced";
    case UpscaleMode::Performance: return "Performance";
    case UpscaleMode::Dynamic: return "Dynamic";
    default: return "Native";
    }
}

std::optional<UpscaleMode> ParseUpscaleMode(std::string_view text) {
    std::string t;
    for (char c : text) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    for (UpscaleMode m : {UpscaleMode::Native, UpscaleMode::NativeAA, UpscaleMode::Quality, UpscaleMode::Balanced,
                          UpscaleMode::Performance, UpscaleMode::Dynamic}) {
        std::string name = UpscaleModeName(m);
        for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (t == name) return m;
    }
    return std::nullopt;
}

const char* UpscalerName(Upscaler upscaler) {
    switch (upscaler) {
    case Upscaler::Fsr1: return "FSR1";
    case Upscaler::Fsr3: return "FSR3";
    default: return "Engine";
    }
}

std::optional<Upscaler> ParseUpscaler(std::string_view text) {
    std::string t;
    for (char c : text) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (t == "engine") return Upscaler::Engine;
    if (t == "fsr1") return Upscaler::Fsr1;
    if (t == "fsr3" || t == "fsr3.1") return Upscaler::Fsr3;
    return std::nullopt;
}

float UpscaleRenderScale(UpscaleMode mode) {
    switch (mode) {
    case UpscaleMode::Quality: return 0.667f;
    case UpscaleMode::Balanced: return 0.58f;
    case UpscaleMode::Performance: return 0.5f;
    default: return 1.0f;
    }
}

UpscaleSettings ReadUpscaleSettings(const std::filesystem::path& file, UpscaleSettings defaults) {
    UpscaleSettings settings = defaults;
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        key.erase(0, key.find_first_not_of(" \t"));
        key.erase(key.find_last_not_of(" \t") + 1);
        const std::string value = line.substr(eq + 1);
        if (key == "upscaling") {
            if (const auto mode = ParseUpscaleMode(value)) settings.mode = *mode;
        } else if (key == "upscaler") {
            if (const auto upscaler = ParseUpscaler(value)) settings.upscaler = *upscaler;
        } else if (key == "target_fps") {
            try {
                settings.targetFps = std::clamp(std::stof(value), 20.0f, 360.0f);
            } catch (...) {
            }
        } else if (key == "dynamic_min" || key == "dynamic_max") {
            try {
                // Percent of each side; kept in 33..100 and min <= max.
                const float share = std::clamp(std::stof(value) / 100.0f, 0.33f, 1.0f);
                (key == "dynamic_min" ? settings.dynamicMin : settings.dynamicMax) = share;
            } catch (...) {
            }
        }
    }
    settings.dynamicMin = std::min(settings.dynamicMin, settings.dynamicMax);
    return settings;
}

bool WriteGraphicsSettings(const std::filesystem::path& file, RenderQuality quality, const UpscaleSettings& upscale) {
    std::error_code ec;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::trunc);
    out << "[Graphics]\nquality = " << RenderQualityName(quality) << "\nupscaling = " << UpscaleModeName(upscale.mode)
        << "\nupscaler = " << UpscalerName(upscale.upscaler) << "\ntarget_fps = " << upscale.targetFps
        << "\ndynamic_min = " << std::lround(upscale.dynamicMin * 100.0f) << "\ndynamic_max = " << std::lround(upscale.dynamicMax * 100.0f)
        << "\n";
    return static_cast<bool>(out);
}

} // namespace Hephaestus

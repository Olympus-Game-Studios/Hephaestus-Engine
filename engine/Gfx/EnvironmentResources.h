#pragma once

/**
 * @file EnvironmentResources.h
 * @brief What a scene's HDRI becomes at run time: a visible sky, a smaller reflection map with a blur chain, and
 *        diffuse irradiance (order-2 SH), each sized by the quality tier. The source HDRI is never changed; the
 *        derived set is cached (derived data) so a known sky is not decoded and filtered again.
 */

#include "SkyIrradiance.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

class DerivedDataCache;

namespace Hephaestus {

struct EnvironmentResourceSettings {
    uint32_t skyWidth = 4096;        ///< the visible sky's width (height is half); never larger than the source
    uint32_t reflectionWidth = 512;  ///< the reflection map's width; rougher surfaces sample its smaller levels
};

struct EnvironmentResources {
    uint32_t skyWidth = 0, skyHeight = 0;
    std::vector<uint16_t> sky; ///< RGBA16F, bottom row first, one level
    uint32_t reflectionWidth = 0, reflectionHeight = 0, reflectionLevels = 0;
    std::vector<uint16_t> reflection; ///< RGBA16F, every level one after another
    IrradianceSH irradiance{};
    size_t GpuBytes() const { return (sky.size() + reflection.size()) * sizeof(uint16_t); }
};

/// From source RGBA floats (bottom row first): the sky and reflection map box-reduced to the settings' widths (never
/// enlarged), the reflection map's chain of halved levels, and the irradiance of the whole source.
EnvironmentResources BuildEnvironmentResources(const float* rgba, uint32_t width, uint32_t height,
                                               const EnvironmentResourceSettings& settings);

/// The derived-data key: the source file (path, size and time) and the settings. Empty when the file is missing.
std::string EnvironmentCacheKey(const std::filesystem::path& source, const EnvironmentResourceSettings& settings);
std::vector<uint8_t> EncodeEnvironmentResources(const EnvironmentResources& resources);
bool DecodeEnvironmentResources(const std::vector<uint8_t>& bytes, EnvironmentResources& out);

/// From the cache when it has this source and settings, else decoded and built (and stored when `writable`).
bool PrepareEnvironmentResources(const std::filesystem::path& source, const EnvironmentResourceSettings& settings,
                                 DerivedDataCache* cache, bool writable, EnvironmentResources& out, std::string& error,
                                 bool* fromCache = nullptr);

} // namespace Hephaestus

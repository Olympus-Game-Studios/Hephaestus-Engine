#include "Assets/DerivedDataCache.h"
#include "Gfx/EnvironmentResources.h"
#include "Gfx/HdrImage.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "../../extern/tinyusdz/src/external/tinyexr.h" // SaveEXR, compiled in HdrImage.cpp

using namespace Hephaestus;
namespace fs = std::filesystem;

namespace {

bool Check(bool condition, const std::string& message)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    return condition;
}

float HalfToFloat(uint16_t h)
{
    const uint32_t sign = (h & 0x8000u) << 16, exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
    if (exponent == 0) return (sign ? -1.0f : 1.0f) * std::ldexp(static_cast<float>(mantissa), -24);
    if (exponent == 31) return sign ? -INFINITY : INFINITY;
    return (sign ? -1.0f : 1.0f) * std::ldexp(1.0f + static_cast<float>(mantissa) / 1024.0f, static_cast<int>(exponent) - 15);
}

} // namespace

int main()
{
    bool ok = true;
    // A 1024x512 sky: grey with a bright band, so averages are easy to check.
    const uint32_t w = 1024, h = 512;
    std::vector<float> sky(static_cast<size_t>(w) * h * 4);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            float* p = &sky[(static_cast<size_t>(y) * w + x) * 4];
            const float v = y >= 256 && y < 320 ? 4.0f : 0.5f;
            p[0] = p[1] = p[2] = v;
            p[3] = 1.0f;
        }
    }
    double sourceMean = 0.0;
    for (size_t i = 0; i < sky.size(); i += 4) sourceMean += sky[i];
    sourceMean /= static_cast<double>(w) * h;

    const EnvironmentResources r = BuildEnvironmentResources(sky.data(), w, h, {256, 64});
    ok &= Check(r.skyWidth == 256 && r.skyHeight == 128 && r.sky.size() == 256u * 128 * 4, "the sky is reduced to its tier's width");
    ok &= Check(r.reflectionWidth == 64 && r.reflectionHeight == 32 && r.reflectionLevels == 7,
                "the reflection map has its own width and halved levels down to 1x1");
    size_t expected = 0;
    for (uint32_t lw = 64, lh = 32, l = 0; l < r.reflectionLevels; ++l, lw = std::max(1u, lw / 2), lh = std::max(1u, lh / 2)) {
        expected += static_cast<size_t>(lw) * lh * 4;
    }
    ok &= Check(r.reflection.size() == expected, "every level is stored");
    double skyMean = 0.0;
    for (size_t i = 0; i < r.sky.size(); i += 4) skyMean += HalfToFloat(r.sky[i]);
    skyMean /= static_cast<double>(r.skyWidth) * r.skyHeight;
    const float lastLevel = HalfToFloat(r.reflection[r.reflection.size() - 4]);
    ok &= Check(std::fabs(skyMean - sourceMean) < 0.01 && std::fabs(lastLevel - sourceMean) < 0.02,
                "reducing keeps the sky's brightness (the last level is its average)");
    ok &= Check(r.GpuBytes() == (r.sky.size() + r.reflection.size()) * 2, "GPU memory is the half-float texels");

    const EnvironmentResources big = BuildEnvironmentResources(sky.data(), w, h, {8192, 1024});
    ok &= Check(big.skyWidth == w && big.reflectionWidth == w, "a tier larger than the source keeps the source's size");

    // Derived data: written once, read back the same, and a changed source or tier is another key.
    const fs::path dir = fs::temp_directory_path() / "hephaestus_environment_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path exr = dir / "sky.exr";
    const char* error = nullptr;
    ok &= Check(SaveEXR(sky.data(), static_cast<int>(w), static_cast<int>(h), 4, 0, exr.string().c_str(), &error) == TINYEXR_SUCCESS,
                "a test EXR is written");
    DerivedDataCache cache;
    cache.SetRoot(dir);
    EnvironmentResources first, second;
    bool fromCache = true;
    std::string message;
    ok &= Check(PrepareEnvironmentResources(exr, {256, 64}, &cache, true, first, message, &fromCache) && !fromCache,
                "the first time it is derived from the source");
    ok &= Check(PrepareEnvironmentResources(exr, {256, 64}, &cache, true, second, message, &fromCache) && fromCache &&
                    second.sky == first.sky && second.reflection == first.reflection && second.irradiance == first.irradiance,
                "the second time it comes from derived data, the same");
    ok &= Check(EnvironmentCacheKey(exr, {256, 64}) != EnvironmentCacheKey(exr, {512, 64}), "another tier is another key");
    ok &= Check(PrepareEnvironmentResources(exr, {512, 64}, &cache, false, second, message, &fromCache) && !fromCache &&
                    second.skyWidth == 512,
                "another tier is derived again");
    std::vector<uint8_t> bytes = EncodeEnvironmentResources(first);
    bytes.resize(bytes.size() - 2);
    ok &= Check(!DecodeEnvironmentResources(bytes, second), "a truncated cache entry is rejected");
    ok &= Check(!PrepareEnvironmentResources(dir / "missing.exr", {256, 64}, &cache, true, second, message) && !message.empty(),
                "a missing source fails with a message");
    fs::remove_all(dir);
    return ok ? 0 : 1;
}

#include "EnvironmentResources.h"

#include "HdrImage.h"
#include "../Assets/DerivedDataCache.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>

namespace Hephaestus {
namespace {

constexpr uint32_t kFormatVersion = 2; // 2: compressed sky and reflections
constexpr char kMagic[4] = {'H', 'E', 'N', 'V'};

// Box-reduces RGBA floats by a whole factor so the width is at most `maxWidth` (unchanged when it already is).
std::vector<float> Reduce(const float* rgba, uint32_t width, uint32_t height, uint32_t maxWidth, uint32_t& outWidth,
                          uint32_t& outHeight)
{
    const uint32_t factor = std::max(1u, (width + std::max(1u, maxWidth) - 1) / std::max(1u, maxWidth));
    outWidth = std::max(1u, width / factor);
    outHeight = std::max(1u, height / factor);
    std::vector<float> out(static_cast<size_t>(outWidth) * outHeight * 4, 0.0f);
    if (factor == 1) {
        std::memcpy(out.data(), rgba, out.size() * sizeof(float));
        return out;
    }
    for (uint32_t y = 0; y < outHeight * factor && y < height; ++y) {
        const float* src = rgba + static_cast<size_t>(y) * width * 4;
        float* dst = out.data() + static_cast<size_t>(y / factor) * outWidth * 4;
        for (uint32_t x = 0; x < outWidth * factor; ++x) {
            for (int c = 0; c < 4; ++c) dst[(x / factor) * 4 + c] += src[x * 4 + c];
        }
    }
    // Each output texel averages the source rows it had (a level only a texel or two tall has fewer than `factor`).
    for (uint32_t oy = 0; oy < outHeight; ++oy) {
        const uint32_t rows = std::max(1u, std::min(factor, height - std::min(height, oy * factor)));
        const float scale = 1.0f / static_cast<float>(factor * rows);
        float* row = out.data() + static_cast<size_t>(oy) * outWidth * 4;
        for (size_t i = 0; i < static_cast<size_t>(outWidth) * 4; ++i) row[i] *= scale;
    }
    return out;
}

void AppendHalves(const std::vector<float>& values, std::vector<uint16_t>& out)
{
    const size_t start = out.size();
    out.resize(start + values.size());
    for (size_t i = 0; i < values.size(); ++i) out[start + i] = FloatToHalf(values[i]);
}

template <typename T>
void Put(std::vector<uint8_t>& bytes, const T& value)
{
    const auto* p = reinterpret_cast<const uint8_t*>(&value);
    bytes.insert(bytes.end(), p, p + sizeof(T));
}

template <typename T>
bool Get(const std::vector<uint8_t>& bytes, size_t& at, T& value)
{
    if (at + sizeof(T) > bytes.size()) return false;
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    at += sizeof(T);
    return true;
}

} // namespace

EnvironmentResources BuildEnvironmentResources(const float* rgba, uint32_t width, uint32_t height,
                                               const EnvironmentResourceSettings& settings)
{
    EnvironmentResources out;
    if (!rgba || width == 0 || height == 0) return out;
    out.irradiance = ProjectEquirectIrradianceSH(rgba, width, height);
    AppendHalves(Reduce(rgba, width, height, settings.skyWidth, out.skyWidth, out.skyHeight), out.sky);
    // The reflection map and its halved levels: rougher surfaces read blurrier levels (triangle.frag).
    std::vector<float> level = Reduce(rgba, width, height, settings.reflectionWidth, out.reflectionWidth, out.reflectionHeight);
    uint32_t w = out.reflectionWidth, h = out.reflectionHeight;
    for (;;) {
        AppendHalves(level, out.reflection);
        ++out.reflectionLevels;
        if (w == 1 && h == 1) break;
        uint32_t nw = 0, nh = 0;
        level = Reduce(level.data(), w, h, std::max(1u, w / 2), nw, nh);
        if (nw == w && nh == h) break; // a 1-texel-wide map cannot halve further
        w = nw;
        h = nh;
    }
    return out;
}

std::string EnvironmentCacheKey(const std::filesystem::path& source, const EnvironmentResourceSettings& settings)
{
    std::error_code ec;
    const auto size = std::filesystem::file_size(source, ec);
    if (ec) return {};
    const auto time = std::filesystem::last_write_time(source, ec);
    if (ec) return {};
    const std::string id = std::filesystem::absolute(source, ec).lexically_normal().generic_string() + "|" +
                           std::to_string(size) + "|" + std::to_string(time.time_since_epoch().count()) + "|" +
                           std::to_string(settings.skyWidth) + "|" + std::to_string(settings.reflectionWidth) + "|" +
                           (settings.compressed ? "bc6h|" : "") + std::to_string(kFormatVersion);
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(std::hash<std::string>{}(id)));
    return std::string("environment/") + hex;
}

std::vector<uint8_t> EncodeEnvironmentResources(const EnvironmentResources& r)
{
    std::vector<uint8_t> bytes;
    bytes.reserve(64 + r.GpuBytes());
    bytes.insert(bytes.end(), kMagic, kMagic + 4);
    Put(bytes, kFormatVersion);
    Put(bytes, r.skyWidth);
    Put(bytes, r.skyHeight);
    Put(bytes, r.reflectionWidth);
    Put(bytes, r.reflectionHeight);
    Put(bytes, r.reflectionLevels);
    Put(bytes, r.irradiance);
    Put(bytes, static_cast<uint64_t>(r.sky.size()));
    Put(bytes, static_cast<uint64_t>(r.reflection.size()));
    const auto* sky = reinterpret_cast<const uint8_t*>(r.sky.data());
    bytes.insert(bytes.end(), sky, sky + r.sky.size() * sizeof(uint16_t));
    const auto* refl = reinterpret_cast<const uint8_t*>(r.reflection.data());
    bytes.insert(bytes.end(), refl, refl + r.reflection.size() * sizeof(uint16_t));
    for (const PreparedTexture* t : {&r.compressedSky, &r.compressedReflection}) {
        const std::vector<uint8_t> blob = t->levels > 0 ? EncodePreparedTexture(*t) : std::vector<uint8_t>();
        Put(bytes, static_cast<uint64_t>(blob.size()));
        bytes.insert(bytes.end(), blob.begin(), blob.end());
    }
    return bytes;
}

bool DecodeEnvironmentResources(const std::vector<uint8_t>& bytes, EnvironmentResources& out)
{
    if (bytes.size() < 4 || std::memcmp(bytes.data(), kMagic, 4) != 0) return false;
    size_t at = 4;
    uint32_t version = 0;
    uint64_t skyCount = 0, reflectionCount = 0;
    EnvironmentResources r;
    if (!Get(bytes, at, version) || version != kFormatVersion || !Get(bytes, at, r.skyWidth) || !Get(bytes, at, r.skyHeight) ||
        !Get(bytes, at, r.reflectionWidth) || !Get(bytes, at, r.reflectionHeight) || !Get(bytes, at, r.reflectionLevels) ||
        !Get(bytes, at, r.irradiance) || !Get(bytes, at, skyCount) || !Get(bytes, at, reflectionCount)) {
        return false;
    }
    if ((skyCount != 0 && skyCount != static_cast<uint64_t>(r.skyWidth) * r.skyHeight * 4) ||
        at + (skyCount + reflectionCount) * sizeof(uint16_t) > bytes.size()) {
        return false;
    }
    r.sky.resize(static_cast<size_t>(skyCount));
    std::memcpy(r.sky.data(), bytes.data() + at, r.sky.size() * sizeof(uint16_t));
    at += r.sky.size() * sizeof(uint16_t);
    r.reflection.resize(static_cast<size_t>(reflectionCount));
    std::memcpy(r.reflection.data(), bytes.data() + at, r.reflection.size() * sizeof(uint16_t));
    at += r.reflection.size() * sizeof(uint16_t);
    for (PreparedTexture* t : {&r.compressedSky, &r.compressedReflection}) {
        uint64_t size = 0;
        if (!Get(bytes, at, size) || at + size > bytes.size()) return false;
        if (size > 0 && !DecodePreparedTexture(std::vector<uint8_t>(bytes.begin() + at, bytes.begin() + at + size), *t)) return false;
        at += size;
    }
    if (at != bytes.size() || (r.sky.empty() != r.Compressed()) || (r.Compressed() != (r.compressedReflection.levels > 0))) {
        return false;
    }
    out = std::move(r);
    return true;
}

EnvironmentResourceSettings CompressedEnvironmentSettings(RenderQuality tier)
{
    const RenderQualityProfile profile = ResolveRenderQuality(tier, false);
    return EnvironmentResourceSettings{profile.compressedSkyWidth, profile.reflectionWidth, true};
}

std::filesystem::path PackagedEnvironmentPath(const std::filesystem::path& source, const EnvironmentResourceSettings& settings)
{
    std::filesystem::path p = source;
    p += "." + std::to_string(settings.skyWidth) + "_" + std::to_string(settings.reflectionWidth) +
         (settings.compressed ? "_bc6h" : "") + ".hcenv"; // cooked
    return p;
}

bool PrepareEnvironmentResources(const std::filesystem::path& source, const EnvironmentResourceSettings& settings,
                                 DerivedDataCache* cache, bool writable, EnvironmentResources& out, std::string& error,
                                 bool* fromCache, EnvironmentCompressor compress)
{
    if (fromCache) *fromCache = false;
    {
        std::ifstream packaged(PackagedEnvironmentPath(source, settings), std::ios::binary);
        if (packaged) {
            const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(packaged)), std::istreambuf_iterator<char>());
            if (DecodeEnvironmentResources(bytes, out) && out.Compressed() == settings.compressed) {
                if (fromCache) *fromCache = true;
                return true;
            }
        }
    }
    const std::string key = cache && cache->HasRoot() ? EnvironmentCacheKey(source, settings) : std::string();
    std::vector<uint8_t> bytes;
    if (!key.empty() && cache->Load(key, bytes) && DecodeEnvironmentResources(bytes, out)) {
        if (fromCache) *fromCache = true;
        return true;
    }
    if (settings.compressed && !compress) {
        error = "compressed environment resources for " + source.string() + " were not prepared";
        return false;
    }
    std::vector<float> pixels;
    int width = 0, height = 0;
    if (!LoadHdrImageRgba(source.string(), pixels, width, height) || width <= 0 || height <= 0) {
        error = "cannot read " + source.string();
        return false;
    }
    out = BuildEnvironmentResources(pixels.data(), static_cast<uint32_t>(width), static_cast<uint32_t>(height), settings);
    if (settings.compressed && !compress(out, error)) return false;
    if (!key.empty() && writable) cache->Store(key, EncodeEnvironmentResources(out));
    return true;
}

} // namespace Hephaestus

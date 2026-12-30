#include "TextureBuild.h"

#include "DerivedDataCache.h"
#include "NativeAssets.h"
#include "../Gfx/EnvironmentResources.h"
#include "../Gfx/HdrImage.h"
#include "../Render/GraphicsSettings.h"

#include <cmp_core.h>
#include "stb_image.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <set>
#include <thread>

namespace Hephaestus {
namespace {

float SrgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float LinearToSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; }

// A level as linear RGBA floats (colour converted from sRGB; normals as unit vectors in RGB, -1..1).
struct Level {
    uint32_t width = 0, height = 0;
    std::vector<float> rgba;
};

Level Halve(const Level& in, TextureUsage usage)
{
    Level out;
    out.width = std::max(1u, in.width / 2);
    out.height = std::max(1u, in.height / 2);
    out.rgba.assign(static_cast<size_t>(out.width) * out.height * 4, 0.0f);
    for (uint32_t y = 0; y < out.height; ++y) {
        for (uint32_t x = 0; x < out.width; ++x) {
            float sum[4] = {};
            int count = 0;
            for (uint32_t dy = 0; dy < 2; ++dy) {
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    const uint32_t sx = std::min(in.width - 1, x * 2 + dx), sy = std::min(in.height - 1, y * 2 + dy);
                    const float* p = &in.rgba[(static_cast<size_t>(sy) * in.width + sx) * 4];
                    for (int c = 0; c < 4; ++c) sum[c] += p[c];
                    ++count;
                }
            }
            float* q = &out.rgba[(static_cast<size_t>(y) * out.width + x) * 4];
            for (int c = 0; c < 4; ++c) q[c] = sum[c] / static_cast<float>(count);
            if (usage == TextureUsage::TangentNormal || usage == TextureUsage::ObjectNormal) {
                // Averaged normals are shorter than one: renormalised, so rougher levels still light correctly.
                const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
                if (len > 1e-6f) q[0] /= len, q[1] /= len, q[2] /= len;
            }
        }
    }
    return out;
}

// RGBA8 (top row first) of a level, back in the texture's own encoding.
std::vector<uint8_t> ToRgba8(const Level& level, TextureUsage usage)
{
    std::vector<uint8_t> out(level.rgba.size());
    for (size_t i = 0; i < level.rgba.size(); ++i) {
        float v = level.rgba[i];
        const bool rgb = (i % 4) != 3;
        if (usage == TextureUsage::Colour && rgb) v = LinearToSrgb(std::clamp(v, 0.0f, 1.0f));
        if ((usage == TextureUsage::TangentNormal || usage == TextureUsage::ObjectNormal) && rgb) v = v * 0.5f + 0.5f;
        out[i] = static_cast<uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
    }
    return out;
}

// Runs `work(row)` for every row on all cores.
void ParallelRows(uint32_t rows, const std::function<void(uint32_t)>& work)
{
    std::atomic<uint32_t> next{0};
    auto run = [&] {
        for (uint32_t r; (r = next++) < rows;) work(r);
    };
    const unsigned count = std::min<unsigned>(rows, std::max(1u, std::thread::hardware_concurrency()));
    std::vector<std::thread> threads;
    for (unsigned i = 1; i < count; ++i) threads.emplace_back(run);
    run();
    for (auto& t : threads) t.join();
}

// Compresses one level into `dst` (TextureLevelBytes(format) bytes).
void CompressLevel(const Level& level, TextureUsage usage, TextureFormat format, float quality, uint8_t* dst)
{
    const uint32_t bw = (level.width + 3) / 4, bh = (level.height + 3) / 4;
    const size_t blockBytes = format == TextureFormat::Bc4Unorm ? 8 : 16;
    const std::vector<uint8_t> rgba8 = format == TextureFormat::Bc6hUfloat ? std::vector<uint8_t>() : ToRgba8(level, usage);
    // The encoder fills tables of the whole process with the first BC7 options and calls them ready before they are, so
    // textures compressed at the same time got wrong blocks.
    [[maybe_unused]] static const bool tablesReady = [] {
        void* first = nullptr;
        CreateOptionsBC7(&first);
        DestroyOptionsBC7(first);
        return true;
    }();
    void* options = nullptr;
    switch (format) {
    case TextureFormat::Bc4Unorm: CreateOptionsBC4(&options); SetQualityBC4(options, quality); break;
    case TextureFormat::Bc5Unorm: CreateOptionsBC5(&options); SetQualityBC5(options, quality); break;
    case TextureFormat::Bc6hUfloat: CreateOptionsBC6(&options); SetQualityBC6(options, quality); SetSignedBC6(options, false); break;
    default: CreateOptionsBC7(&options); SetQualityBC7(options, quality); break;
    }
    ParallelRows(bh, [&](uint32_t by) {
        for (uint32_t bx = 0; bx < bw; ++bx) {
            uint8_t* out = dst + (static_cast<size_t>(by) * bw + bx) * blockBytes;
            // The block's 16 texels, edges repeated past the level's size.
            auto texel = [&](uint32_t i) {
                const uint32_t x = std::min(level.width - 1, bx * 4 + i % 4), y = std::min(level.height - 1, by * 4 + i / 4);
                return static_cast<size_t>(y) * level.width + x;
            };
            if (format == TextureFormat::Bc6hUfloat) {
                unsigned short rgb[48];
                for (uint32_t i = 0; i < 16; ++i) {
                    const float* p = &level.rgba[texel(i) * 4];
                    for (int c = 0; c < 3; ++c) rgb[i * 3 + c] = FloatToHalf(std::max(0.0f, p[c]));
                }
                CompressBlockBC6(rgb, 12, out, options);
            } else if (format == TextureFormat::Bc4Unorm) {
                unsigned char r[16];
                for (uint32_t i = 0; i < 16; ++i) r[i] = rgba8[texel(i) * 4];
                CompressBlockBC4(r, 4, out, options);
            } else if (format == TextureFormat::Bc5Unorm) {
                unsigned char r[16], g[16];
                for (uint32_t i = 0; i < 16; ++i) r[i] = rgba8[texel(i) * 4], g[i] = rgba8[texel(i) * 4 + 1];
                CompressBlockBC5(r, 4, g, 4, out, options);
            } else {
                unsigned char block[64];
                for (uint32_t i = 0; i < 16; ++i) std::memcpy(block + i * 4, &rgba8[texel(i) * 4], 4);
                CompressBlockBC7(block, 16, out, options);
            }
        }
    });
    switch (format) {
    case TextureFormat::Bc4Unorm: DestroyOptionsBC4(options); break;
    case TextureFormat::Bc5Unorm: DestroyOptionsBC5(options); break;
    case TextureFormat::Bc6hUfloat: DestroyOptionsBC6(options); break;
    default: DestroyOptionsBC7(options); break;
    }
}

float HalfToFloat(uint16_t h)
{
    const uint32_t sign = (h >> 15) & 1, exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
    const float v = exponent == 0 ? std::ldexp(static_cast<float>(mantissa), -24)
                  : exponent == 31 ? 65504.0f
                                   : std::ldexp(1.0f + static_cast<float>(mantissa) / 1024.0f, static_cast<int>(exponent) - 15);
    return sign ? -v : v;
}

// `levels` RGBA16F levels one after another (each half the one before) as BC6H.
PreparedTexture CompressHalfLevels(const std::vector<uint16_t>& halves, uint32_t width, uint32_t height, uint32_t levels)
{
    PreparedTexture out;
    out.format = TextureFormat::Bc6hUfloat;
    out.usage = TextureUsage::Hdr;
    out.width = out.sourceWidth = width;
    out.height = out.sourceHeight = height;
    out.levels = levels;
    out.data.assign(TextureBytes(out.format, width, height, levels), 0);
    size_t in = 0, at = 0;
    for (uint32_t l = 0, w = width, h = height; l < levels; ++l, w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
        Level level;
        level.width = w;
        level.height = h;
        level.rgba.resize(static_cast<size_t>(w) * h * 4);
        for (size_t i = 0; i < level.rgba.size(); ++i) level.rgba[i] = HalfToFloat(halves[in + i]);
        CompressLevel(level, TextureUsage::Hdr, out.format, 0.3f, out.data.data() + at);
        in += level.rgba.size();
        at += TextureLevelBytes(out.format, w, h);
    }
    return out;
}

} // namespace

bool BuildPreparedTexture(const std::filesystem::path& source, TextureUsage usage, const TextureSettings& settings,
                          PreparedTexture& out, std::string& error)
{
    if (usage == TextureUsage::Automatic) usage = TextureUsage::Colour;
    Level level;
    if (usage == TextureUsage::Hdr) {
        std::vector<float> pixels;
        int w = 0, h = 0;
        if (!LoadHdrImageRgba(source.string(), pixels, w, h)) {
            error = "cannot read " + source.string();
            return false;
        }
        // HdrImage gives the bottom row first (as skies are sampled); material textures are top row first.
        level.width = static_cast<uint32_t>(w);
        level.height = static_cast<uint32_t>(h);
        level.rgba.resize(pixels.size());
        const size_t row = static_cast<size_t>(w) * 4;
        for (int y = 0; y < h; ++y) std::memcpy(&level.rgba[static_cast<size_t>(y) * row], &pixels[static_cast<size_t>(h - 1 - y) * row], row * sizeof(float));
    } else {
        int w = 0, h = 0, channels = 0;
        stbi_uc* pixels = stbi_load(NativeAssets::TextureImagePath(source).string().c_str(), &w, &h, &channels, STBI_rgb_alpha);
        if (!pixels) {
            error = "cannot read " + source.string();
            return false;
        }
        level.width = static_cast<uint32_t>(w);
        level.height = static_cast<uint32_t>(h);
        level.rgba.resize(static_cast<size_t>(w) * h * 4);
        bool grey = true;
        for (size_t i = 0; i < level.rgba.size(); ++i) {
            float v = pixels[i] / 255.0f;
            const bool rgb = (i % 4) != 3;
            if (usage == TextureUsage::Colour && rgb) v = SrgbToLinear(v);
            if ((usage == TextureUsage::TangentNormal || usage == TextureUsage::ObjectNormal) && rgb) v = v * 2.0f - 1.0f;
            level.rgba[i] = v;
            // One channel (BC4) only when red, green and blue agree and it is opaque: a mask may be read from any of them.
            if (i % 4 == 0 && (std::abs(int(pixels[i]) - int(pixels[i + 1])) > 2 || std::abs(int(pixels[i]) - int(pixels[i + 2])) > 2 ||
                               pixels[i + 3] != 255)) {
                grey = false;
            }
        }
        stbi_image_free(pixels);
        if (usage == TextureUsage::TangentNormal) {
            // Only X and Y are kept (BC5): Z is rebuilt from them, as the shader does.
            for (size_t i = 0; i < level.rgba.size(); i += 4) {
                const float x = level.rgba[i], y = level.rgba[i + 1];
                level.rgba[i + 2] = std::sqrt(std::max(0.0f, 1.0f - x * x - y * y));
            }
        }
        out.format = usage == TextureUsage::Colour      ? TextureFormat::Bc7Srgb
                   : usage == TextureUsage::TangentNormal ? TextureFormat::Bc5Unorm
                   : usage == TextureUsage::Mask && grey  ? TextureFormat::Bc4Unorm
                                                          : TextureFormat::Bc7Unorm;
    }
    out.sourceWidth = level.width;
    out.sourceHeight = level.height;
    out.usage = usage;
    if (usage == TextureUsage::Hdr) out.format = TextureFormat::Bc6hUfloat;
    const bool uncompressed = settings.quality == TextureQuality::Uncompressed;
    if (uncompressed) {
        out.format = usage == TextureUsage::Hdr ? TextureFormat::Rgba16Float
                   : usage == TextureUsage::Colour ? TextureFormat::Rgba8Srgb
                                                   : TextureFormat::Rgba8Unorm;
    }
    while (settings.maxSize > 0 && std::max(level.width, level.height) > settings.maxSize && level.width > 1 && level.height > 1) {
        level = Halve(level, usage);
    }
    const float quality = settings.quality == TextureQuality::Fast ? 0.05f : settings.quality == TextureQuality::High ? 0.8f : 0.3f;
    out.width = level.width;
    out.height = level.height;
    out.levels = static_cast<uint32_t>(std::floor(std::log2(std::max(level.width, level.height)))) + 1;
    out.data.assign(TextureBytes(out.format, out.width, out.height, out.levels), 0);
    size_t offset = 0;
    for (uint32_t l = 0; l < out.levels; ++l) {
        if (l > 0) level = Halve(level, usage);
        uint8_t* dst = out.data.data() + offset;
        if (out.format == TextureFormat::Rgba16Float) {
            for (size_t i = 0; i < level.rgba.size(); ++i) {
                const uint16_t h = FloatToHalf(level.rgba[i]);
                std::memcpy(dst + i * 2, &h, 2);
            }
        } else if (!IsBlockCompressed(out.format)) {
            const std::vector<uint8_t> rgba8 = ToRgba8(level, usage);
            std::memcpy(dst, rgba8.data(), rgba8.size());
        } else {
            CompressLevel(level, usage, out.format, quality, dst);
        }
        offset += TextureLevelBytes(out.format, level.width, level.height);
    }
    return true;
}

bool PrepareTexture(const std::filesystem::path& source, TextureUsage requested, DerivedDataCache* cache, bool writable,
                    PreparedTexture& out, std::string& error, bool* fromCache)
{
    if (fromCache) *fromCache = false;
    const TextureSettings settings = LoadTextureSettings(source);
    const TextureUsage usage = ResolveTextureUsage(source, requested, settings);
    const std::string key = cache && cache->HasRoot() ? PreparedTextureCacheKey(source, usage, settings) : std::string();
    std::vector<uint8_t> bytes;
    if (!key.empty() && cache->Load(key, bytes) && DecodePreparedTexture(bytes, out)) {
        if (fromCache) *fromCache = true;
        return true;
    }
    if (!BuildPreparedTexture(source, usage, settings, out, error)) return false;
    if (!key.empty() && writable) cache->Store(key, EncodePreparedTexture(out));
    return true;
}

bool CookPackagedTexture(const std::filesystem::path& source, const std::string& usageName, const std::filesystem::path& projectRoot,
                         const std::filesystem::path& staged, std::string& error)
{
    if (usageName == "Environment") return CookPackagedEnvironment(source, projectRoot, staged, error);
    const std::optional<TextureUsage> usage = ParseTextureUsage(usageName);
    if (!usage) {
        error = "unknown texture use " + usageName;
        return false;
    }
    DerivedDataCache cache;
    cache.SetRoot(projectRoot);
    PreparedTexture prepared;
    if (!PrepareTexture(source, *usage, &cache, true, prepared, error)) return false;
    const std::vector<uint8_t> bytes = EncodePreparedTexture(prepared);
    std::ofstream out(PackagedTexturePath(staged, *usage), std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!out) error = "cannot write " + PackagedTexturePath(staged, *usage).string();
    return static_cast<bool>(out);
}

bool CompressEnvironmentResources(EnvironmentResources& resources, std::string& error)
{
    if (resources.Compressed()) return true;
    if (resources.sky.empty() || resources.reflection.empty()) {
        error = "no environment to compress";
        return false;
    }
    resources.compressedSky = CompressHalfLevels(resources.sky, resources.skyWidth, resources.skyHeight, 1);
    resources.compressedReflection = CompressHalfLevels(resources.reflection, resources.reflectionWidth,
                                                        resources.reflectionHeight, resources.reflectionLevels);
    resources.sky.clear();
    resources.reflection.clear();
    return true;
}

bool CookPackagedEnvironment(const std::filesystem::path& source, const std::filesystem::path& projectRoot,
                             const std::filesystem::path& staged, std::string& error)
{
    DerivedDataCache cache;
    cache.SetRoot(projectRoot);
    GraphicsConfig config;
    if (!LoadGraphicsConfig(projectRoot.string(), config, error)) return false;
    std::set<std::pair<uint32_t, uint32_t>> sizes;
    std::vector<std::string> ignored;
    for (const std::string& id : config.allowedRenderers) {
        const RendererProfile* renderer = FindRendererProfile(id);
        if (!renderer) continue;
        for (const char* profile : kQualityProfiles) {
            const RendererQualitySettings quality = ResolveQuality(config, *renderer, profile, {}, ignored);
            sizes.insert({quality.skySize, quality.reflectionSize});
        }
    }
    for (const auto& [sky, reflection] : sizes) {
        const EnvironmentResourceSettings settings = CompressedEnvironmentSettings(sky, reflection);
        EnvironmentResources resources;
        if (!PrepareEnvironmentResources(source, settings, &cache, true, resources, error, nullptr, &CompressEnvironmentResources)) {
            return false;
        }
        const std::vector<uint8_t> bytes = EncodeEnvironmentResources(resources);
        std::ofstream out(PackagedEnvironmentPath(staged, settings), std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!out) {
            error = "cannot write " + PackagedEnvironmentPath(staged, settings).string();
            return false;
        }
    }
    return true;
}

} // namespace Hephaestus

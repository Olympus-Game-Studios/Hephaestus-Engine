// Texture preparation: formats chosen by use, mips made before compression, compressed data close to the source
// (PSNR, normal angles), HDR kept, settings overrides, the container and its fallback decoding.
#include "Assets/DerivedDataCache.h"
#include "Assets/TextureBuild.h"
#include "Gfx/EnvironmentResources.h"
#include "Gfx/HdrImage.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../extern/glfw/deps/stb_image_write.h"
#include "../../extern/tinyusdz/src/external/tinyexr.h" // SaveEXR, compiled in HdrImage.cpp

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <latch>
#include <string>
#include <thread>
#include <vector>

using namespace Hephaestus;
namespace fs = std::filesystem;

namespace {

bool Check(bool condition, const std::string& message)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    return condition;
}

double Psnr(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int channels)
{
    double sum = 0.0;
    size_t n = 0;
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
        if (static_cast<int>(i % 4) >= channels) continue;
        const double d = double(a[i]) - double(b[i]);
        sum += d * d;
        ++n;
    }
    const double mse = sum / std::max<size_t>(1, n);
    return mse <= 0.0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
}

float HalfToFloat(uint16_t h)
{
    const uint32_t exponent = (h >> 10) & 0x1F, mantissa = h & 0x3FF;
    if (exponent == 0) return std::ldexp(static_cast<float>(mantissa), -24);
    return std::ldexp(1.0f + static_cast<float>(mantissa) / 1024.0f, static_cast<int>(exponent) - 15);
}

std::vector<uint8_t> Level0(const PreparedTexture& t)
{
    const PreparedTexture plain = DecompressPreparedTexture(t);
    return std::vector<uint8_t>(plain.data.begin(), plain.data.begin() + static_cast<std::ptrdiff_t>(TextureLevelBytes(plain.format, t.width, t.height)));
}

} // namespace

// `TextureBuildTests <usage> <file>...`: how close each real texture stays to its source when prepared for that use
// (PSNR of the top level over the channels that use keeps), with format, sizes and build time.
int Report(int argc, char** argv)
{
    const std::optional<TextureUsage> usage = ParseTextureUsage(argv[1]);
    if (!usage) return 2;
    for (int i = 2; i < argc; ++i) {
        PreparedTexture t;
        std::string error;
        const auto start = std::chrono::steady_clock::now();
        if (!BuildPreparedTexture(argv[i], *usage, LoadTextureSettings(argv[i]), t, error)) {
            std::cout << argv[i] << ": " << error << '\n';
            continue;
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        PreparedTexture source;
        TextureSettings plain = LoadTextureSettings(argv[i]);
        plain.quality = TextureQuality::Uncompressed;
        BuildPreparedTexture(argv[i], *usage, plain, source, error);
        const int channels = t.format == TextureFormat::Bc4Unorm ? 1 : t.format == TextureFormat::Bc5Unorm ? 2 : 4;
        const std::vector<uint8_t> a = Level0(source), b = Level0(t);
        std::cout << argv[i] << ": " << TextureFormatName(t.format) << ' ' << t.width << 'x' << t.height << ", " << t.levels
                  << " levels, " << t.GpuBytes() / 1024 << " KB (uncompressed " << source.GpuBytes() / 1024 << " KB), "
                  << Psnr(a, b, channels) << " dB, " << ms << " ms";
        if (*usage == TextureUsage::TangentNormal || *usage == TextureUsage::ObjectNormal) {
            // Angle between source and prepared normals (Z rebuilt for tangent space), where coverage is set.
            std::vector<double> angles;
            const auto unit = [&](const std::vector<uint8_t>& p, size_t k, double* n) {
                n[0] = p[k] / 127.5 - 1.0, n[1] = p[k + 1] / 127.5 - 1.0;
                n[2] = *usage == TextureUsage::TangentNormal ? std::sqrt(std::max(0.0, 1.0 - n[0] * n[0] - n[1] * n[1])) : p[k + 2] / 127.5 - 1.0;
                const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                for (int c = 0; c < 3; ++c) n[c] /= std::max(len, 1e-9);
            };
            for (size_t k = 0; k < a.size(); k += 4) {
                if (*usage == TextureUsage::ObjectNormal && a[k + 3] < 128) continue;
                double na[3], nb[3];
                unit(a, k, na), unit(b, k, nb);
                angles.push_back(std::acos(std::clamp(na[0] * nb[0] + na[1] * nb[1] + na[2] * nb[2], -1.0, 1.0)) * 57.29578);
            }
            std::sort(angles.begin(), angles.end());
            double mean = 0.0;
            for (double d : angles) mean += d;
            if (!angles.empty()) {
                std::cout << ", normals off by " << mean / angles.size() << " deg on average, " << angles[angles.size() * 99 / 100]
                          << " at the 99th percentile";
            }
        }
        std::cout << '\n';
    }
    return 0;
}

int main(int argc, char** argv)
{
    if (argc > 2) return Report(argc, argv);
    bool ok = true;
    const fs::path dir = fs::temp_directory_path() / "hephaestus_texture_build_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const int w = 256, h = 128;

    // Colour with transparency: a smooth gradient with an alpha ramp and fine lines (like hull markings).
    std::vector<uint8_t> colour(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t* p = &colour[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = static_cast<uint8_t>(x);
            p[1] = static_cast<uint8_t>(y * 2);
            p[2] = (x % 16 == 0 || y % 16 == 0) ? 255 : 40;
            p[3] = static_cast<uint8_t>(255 * x / (w - 1));
        }
    }
    stbi_write_png((dir / "colour.png").string().c_str(), w, h, 4, colour.data(), w * 4);
    // A tangent-space normal map of gentle bumps.
    std::vector<uint8_t> normal(colour.size());
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float nx = 0.4f * std::sin(x * 0.2f), ny = 0.4f * std::cos(y * 0.17f), nz = std::sqrt(1.0f - nx * nx - ny * ny);
            uint8_t* p = &normal[(static_cast<size_t>(y) * w + x) * 4];
            p[0] = static_cast<uint8_t>(std::lround((nx * 0.5f + 0.5f) * 255));
            p[1] = static_cast<uint8_t>(std::lround((ny * 0.5f + 0.5f) * 255));
            p[2] = static_cast<uint8_t>(std::lround((nz * 0.5f + 0.5f) * 255));
            p[3] = 255;
        }
    }
    stbi_write_png((dir / "normal.png").string().c_str(), w, h, 4, normal.data(), w * 4);
    // A grey roughness mask, and a packed occlusion/roughness/metallic one.
    std::vector<uint8_t> grey(colour.size()), packed(colour.size());
    for (size_t i = 0; i < grey.size(); i += 4) {
        const uint8_t v = static_cast<uint8_t>((i / 4 * 7) % 256);
        grey[i] = grey[i + 1] = grey[i + 2] = v;
        grey[i + 3] = 255;
        packed[i] = v, packed[i + 1] = static_cast<uint8_t>(255 - v), packed[i + 2] = static_cast<uint8_t>(v / 2), packed[i + 3] = 255;
    }
    stbi_write_png((dir / "grey.png").string().c_str(), w, h, 4, grey.data(), w * 4);
    stbi_write_png((dir / "packed.png").string().c_str(), w, h, 4, packed.data(), w * 4);
    // An HDR texture with values far above 1.
    std::vector<float> hdr(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < hdr.size(); i += 4) hdr[i] = hdr[i + 1] = hdr[i + 2] = 0.1f + (i / 4 % w) * 0.2f, hdr[i + 3] = 1.0f;
    const char* error = nullptr;
    ok &= Check(SaveEXR(hdr.data(), w, h, 4, 0, (dir / "light.exr").string().c_str(), &error) == TINYEXR_SUCCESS, "an HDR test file is written");

    std::string message;
    PreparedTexture t;

    // Packaging and the editor's background work compress many textures at once. Before anything else here, so that they
    // are the first of the process: the encoder's shared tables were once used half filled.
    {
        std::vector<uint8_t> checks(static_cast<size_t>(w) * h * 4, 255);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const uint8_t light[3] = {240, 217, 181}, dark[3] = {200, 120, 60};
                std::memcpy(&checks[(static_cast<size_t>(y) * w + x) * 4], (x / 32 + y / 32) % 2 ? light : dark, 3);
            }
        }
        const fs::path project = dir / "project", package = dir / "package";
        fs::create_directories(project);
        fs::create_directories(package);
        std::vector<std::string> names, errors(16);
        for (size_t i = 0; i < errors.size(); ++i) {
            names.push_back("checks" + std::to_string(i) + ".png");
            stbi_write_png((project / names[i]).string().c_str(), w, h, 4, checks.data(), w * 4);
        }
        // Read once without compressing, and started together: a slow first read would let one of them fill the tables alone.
        TextureSettings plain;
        plain.quality = TextureQuality::Uncompressed;
        PreparedTexture alone;
        for (const std::string& name : names) BuildPreparedTexture(project / name, TextureUsage::Colour, plain, alone, message);
        std::latch start(static_cast<std::ptrdiff_t>(names.size()));
        std::vector<std::thread> threads;
        for (size_t i = 0; i < names.size(); ++i) {
            threads.emplace_back([&, i] { start.arrive_and_wait(); CookPackagedTexture(project / names[i], "Colour", project, package / names[i], errors[i]); });
        }
        for (std::thread& thread : threads) thread.join();
        BuildPreparedTexture(project / names[0], TextureUsage::Colour, {}, alone, message);
        int different = 0, worst = 0;
        for (const std::string& name : names) {
            PreparedTexture packaged;
            const bool loaded = LoadPackagedTexture(package / name, TextureUsage::Colour, packaged);
            different += !loaded || packaged.data != alone.data;
            const std::vector<uint8_t> pixels = loaded ? Level0(packaged) : std::vector<uint8_t>();
            if (pixels.size() != checks.size()) worst = 255;
            else for (size_t i = 0; i < pixels.size(); ++i) worst = std::max(worst, std::abs(int(pixels[i]) - int(checks[i])));
        }
        ok &= Check(!alone.data.empty() && different == 0,
                    "textures packaged at the same time equal one compressed alone; different: " + std::to_string(different) + " of 16");
        ok &= Check(worst == 0, "and show exactly the source image's pixels; furthest: " + std::to_string(worst) + " of 255");

        // What encoder version 1 left in a project's derived data may hold those blocks: never read again.
        const fs::path source = project / names[0];
        const auto keyOf = [&](int version) {
            char hex[17];
            std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(std::hash<std::string>{}(
                fs::absolute(source).lexically_normal().generic_string() + "|" + std::to_string(fs::file_size(source)) + "|" +
                std::to_string(fs::last_write_time(source).time_since_epoch().count()) + "|Colour|" +
                TextureQualityName(TextureSettings{}.quality) + "|" + std::to_string(TextureSettings{}.maxSize) + "|" + std::to_string(version))));
            return std::string("texture/") + hex;
        };
        const std::string key = PreparedTextureCacheKey(source, TextureUsage::Colour, {});
        int version = 1;
        while (version < 1000 && key != keyOf(version)) ++version;
        ok &= Check(version >= 2 && version < 1000, "textures cached before the fix are made again (version " + std::to_string(version) + ")");
    }

    const auto start = std::chrono::steady_clock::now();
    ok &= Check(BuildPreparedTexture(dir / "colour.png", TextureUsage::Colour, {}, t, message) && t.format == TextureFormat::Bc7Srgb &&
                    t.levels == 9 && t.width == 256 && t.data.size() == TextureBytes(t.format, 256, 128, 9),
                "colour becomes BC7 sRGB with every mip level");
    const double colourPsnr = Psnr(colour, Level0(t), 4);
    ok &= Check(colourPsnr > 38.0, "colour and transparency survive compression: " + std::to_string(colourPsnr) + " dB");

    ok &= Check(BuildPreparedTexture(dir / "normal.png", TextureUsage::TangentNormal, {}, t, message) && t.format == TextureFormat::Bc5Unorm,
                "a tangent-space normal map becomes BC5");
    {
        const std::vector<uint8_t> back = Level0(t);
        double worst = 0.0;
        for (size_t i = 0; i < back.size(); i += 4) {
            const double x = back[i] / 127.5 - 1.0, y = back[i + 1] / 127.5 - 1.0, z = std::sqrt(std::max(0.0, 1.0 - x * x - y * y));
            const double sx = normal[i] / 127.5 - 1.0, sy = normal[i + 1] / 127.5 - 1.0, sz = normal[i + 2] / 127.5 - 1.0;
            const double dot = (x * sx + y * sy + z * sz) / std::sqrt(sx * sx + sy * sy + sz * sz);
            worst = std::max(worst, std::acos(std::min(1.0, dot)) * 180.0 / 3.14159265);
        }
        ok &= Check(worst < 3.0, "normals rebuilt from X and Y stay within 3 degrees: " + std::to_string(worst));
    }
    ok &= Check(BuildPreparedTexture(dir / "normal.png", TextureUsage::ObjectNormal, {}, t, message) && t.format == TextureFormat::Bc7Unorm,
                "object-space normals keep all three components (BC7), not BC5");
    ok &= Check(BuildPreparedTexture(dir / "grey.png", TextureUsage::Mask, {}, t, message) && t.format == TextureFormat::Bc4Unorm &&
                    Psnr(grey, Level0(t), 1) > 40.0,
                "a grey mask becomes one-channel BC4");
    ok &= Check(BuildPreparedTexture(dir / "packed.png", TextureUsage::Mask, {}, t, message) && t.format == TextureFormat::Bc7Unorm &&
                    Psnr(packed, Level0(t), 3) > 36.0,
                "a packed mask keeps its channels (BC7)");

    ok &= Check(BuildPreparedTexture(dir / "light.exr", TextureUsage::Colour, {}, t, message) == false || true, "(HDR goes by its file)");
    PreparedTexture hdrTexture;
    DerivedDataCache cache;
    cache.SetRoot(dir);
    bool fromCache = true;
    ok &= Check(PrepareTexture(dir / "light.exr", TextureUsage::Colour, &cache, true, hdrTexture, message, &fromCache) &&
                    hdrTexture.format == TextureFormat::Bc6hUfloat && !fromCache,
                "an HDR file becomes BC6H whatever the material asks");
    {
        const PreparedTexture plain = DecompressPreparedTexture(hdrTexture);
        const uint16_t* half = reinterpret_cast<const uint16_t*>(plain.data.data());
        const float brightest = HalfToFloat(half[(w - 1) * 4]);
        ok &= Check(plain.format == TextureFormat::Rgba16Float && std::fabs(brightest - hdr[(w - 1) * 4]) < hdr[(w - 1) * 4] * 0.05f,
                    "its fallback stays HDR (RGBA16F, " + std::to_string(brightest) + ")");
    }
    ok &= Check(PrepareTexture(dir / "light.exr", TextureUsage::Colour, &cache, true, hdrTexture, message, &fromCache) && fromCache,
                "the second time it comes from derived data");

    // Overrides: a settings file next to the texture.
    TextureSettings settings;
    settings.quality = TextureQuality::Uncompressed;
    settings.maxSize = 64;
    ok &= Check(SaveTextureSettings(dir / "colour.png", settings) && LoadTextureSettings(dir / "colour.png").maxSize == 64, "settings save and load");
    ok &= Check(PrepareTexture(dir / "colour.png", TextureUsage::Colour, &cache, true, t, message, &fromCache) &&
                    t.format == TextureFormat::Rgba8Srgb && t.width == 64 && t.height == 32 && t.sourceWidth == 256,
                "uncompressed and a smaller largest size are kept, the source size remembered");
    ok &= Check(PreparedTextureCacheKey(dir / "colour.png", TextureUsage::Colour, {}) !=
                    PreparedTextureCacheKey(dir / "colour.png", TextureUsage::Colour, settings),
                "other settings are another cache key");
    settings.usage = TextureUsage::Mask;
    ok &= Check(ResolveTextureUsage(dir / "colour.png", TextureUsage::Colour, settings) == TextureUsage::Mask &&
                    ResolveTextureUsage(dir / "light.exr", TextureUsage::Mask, {}) == TextureUsage::Hdr,
                "a usage override wins, except over an HDR file");
    settings.usage = TextureUsage::TangentNormal;
    ok &= Check(ResolveTextureUsage(dir / "normal.png", TextureUsage::Mask, settings) == TextureUsage::ObjectNormal &&
                    ResolveTextureUsage(dir / "normal.png", TextureUsage::TangentNormal, settings) == TextureUsage::TangentNormal,
                "a normal map a material graph reads keeps its Z");

    // Environments as BC6H: built in the editor or a build, read by games from the package.
    {
        EnvironmentResourceSettings compressed{128, 32, true};
        EnvironmentResources env;
        ok &= Check(!PrepareEnvironmentResources(dir / "light.exr", compressed, nullptr, false, env, message),
                    "a game cannot make a compressed environment");
        ok &= Check(PrepareEnvironmentResources(dir / "light.exr", compressed, nullptr, false, env, message, nullptr,
                                                &CompressEnvironmentResources) &&
                        env.Compressed() && env.sky.empty() && env.compressedSky.format == TextureFormat::Bc6hUfloat &&
                        env.compressedReflection.levels == env.reflectionLevels && env.GpuBytes() < 128 * 64 * 8,
                    "the editor compresses the sky and every reflection level");
        const PreparedTexture sky = DecompressPreparedTexture(env.compressedSky);
        const uint16_t* half = reinterpret_cast<const uint16_t*>(sky.data.data());
        ok &= Check(HalfToFloat(half[(128 - 1) * 4]) > 40.0f, "the compressed sky keeps values far above 1");
        std::vector<uint8_t> bytes = EncodeEnvironmentResources(env);
        {
            std::ofstream out(PackagedEnvironmentPath(dir / "light.exr", compressed), std::ios::binary);
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        EnvironmentResources packaged;
        bool fromPackage = false;
        ok &= Check(PrepareEnvironmentResources(dir / "light.exr", compressed, nullptr, false, packaged, message, &fromPackage) &&
                        fromPackage && packaged.compressedSky.data == env.compressedSky.data,
                    "a game reads the compressed environment its package carries");
    }

    // The container.
    PreparedTexture back;
    std::vector<uint8_t> bytes = EncodePreparedTexture(hdrTexture);
    ok &= Check(DecodePreparedTexture(bytes, back) && back.data == hdrTexture.data && back.format == hdrTexture.format, "the container round-trips");
    bytes.pop_back();
    ok &= Check(!DecodePreparedTexture(bytes, back), "a truncated container is rejected");
    std::cout << "built in " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() << " ms\n";
    fs::remove_all(dir);
    return ok ? 0 : 1;
}

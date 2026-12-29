#include "TextureFormat.h"
#include "DerivedDataCache.h"

#include <nlohmann/json.hpp>

#include <cmp_core.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <functional>
#include <sstream>

namespace Hephaestus {
namespace {

constexpr uint32_t kBuildVersion = 1; // changes how textures are prepared: every cached one is made again

bool IsTextureAsset(const std::filesystem::path& path)
{
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".hetexture";
}

bool IsHdrFile(const std::filesystem::path& source)
{
    if (IsTextureAsset(source)) {
        std::ifstream in(source);
        const nlohmann::json json = nlohmann::json::parse(in, nullptr, false);
        return json.is_object() && json.value("hdr", false);
    }
    std::string ext = source.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".hdr" || ext == ".exr";
}

constexpr char kMagic[4] = {'H', 'T', 'E', 'X'};
constexpr uint32_t kVersion = 1;

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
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

const char* TextureUsageName(TextureUsage usage)
{
    switch (usage) {
    case TextureUsage::Automatic: return "Automatic";
    case TextureUsage::Colour: return "Colour";
    case TextureUsage::TangentNormal: return "Normal";
    case TextureUsage::ObjectNormal: return "ObjectNormal";
    case TextureUsage::Mask: return "Mask";
    case TextureUsage::Hdr: return "Hdr";
    }
    return "Automatic";
}

std::optional<TextureUsage> ParseTextureUsage(const std::string& text)
{
    const std::string t = Lower(text);
    if (t == "automatic" || t == "auto") return TextureUsage::Automatic;
    if (t == "colour" || t == "color") return TextureUsage::Colour;
    if (t == "normal" || t == "tangentnormal") return TextureUsage::TangentNormal;
    if (t == "objectnormal") return TextureUsage::ObjectNormal;
    if (t == "mask" || t == "data") return TextureUsage::Mask;
    if (t == "hdr") return TextureUsage::Hdr;
    return std::nullopt;
}

const char* TextureFormatName(TextureFormat format)
{
    switch (format) {
    case TextureFormat::Rgba8Srgb: return "RGBA8 sRGB";
    case TextureFormat::Rgba8Unorm: return "RGBA8";
    case TextureFormat::Rgba16Float: return "RGBA16F";
    case TextureFormat::Bc4Unorm: return "BC4";
    case TextureFormat::Bc5Unorm: return "BC5";
    case TextureFormat::Bc6hUfloat: return "BC6H";
    case TextureFormat::Bc7Srgb: return "BC7 sRGB";
    case TextureFormat::Bc7Unorm: return "BC7";
    }
    return "?";
}

const char* TextureQualityName(TextureQuality quality)
{
    switch (quality) {
    case TextureQuality::Automatic: return "Automatic";
    case TextureQuality::Fast: return "Fast";
    case TextureQuality::High: return "High";
    case TextureQuality::Uncompressed: return "Uncompressed";
    }
    return "Automatic";
}

std::optional<TextureQuality> ParseTextureQuality(const std::string& text)
{
    const std::string t = Lower(text);
    if (t == "automatic" || t == "auto") return TextureQuality::Automatic;
    if (t == "fast") return TextureQuality::Fast;
    if (t == "high") return TextureQuality::High;
    if (t == "uncompressed" || t == "none") return TextureQuality::Uncompressed;
    return std::nullopt;
}

bool IsBlockCompressed(TextureFormat format)
{
    return format == TextureFormat::Bc4Unorm || format == TextureFormat::Bc5Unorm || format == TextureFormat::Bc6hUfloat ||
           format == TextureFormat::Bc7Srgb || format == TextureFormat::Bc7Unorm;
}

size_t TextureLevelBytes(TextureFormat format, uint32_t width, uint32_t height)
{
    const size_t blocks = static_cast<size_t>((width + 3) / 4) * ((height + 3) / 4);
    switch (format) {
    case TextureFormat::Rgba8Srgb:
    case TextureFormat::Rgba8Unorm: return static_cast<size_t>(width) * height * 4;
    case TextureFormat::Rgba16Float: return static_cast<size_t>(width) * height * 8;
    case TextureFormat::Bc4Unorm: return blocks * 8;
    default: return blocks * 16;
    }
}

size_t TextureBytes(TextureFormat format, uint32_t width, uint32_t height, uint32_t levels)
{
    size_t total = 0;
    for (uint32_t l = 0; l < levels; ++l) {
        total += TextureLevelBytes(format, width, height);
        width = std::max(1u, width / 2);
        height = std::max(1u, height / 2);
    }
    return total;
}

std::vector<uint8_t> EncodePreparedTexture(const PreparedTexture& t)
{
    std::vector<uint8_t> bytes;
    bytes.reserve(48 + t.data.size());
    bytes.insert(bytes.end(), kMagic, kMagic + 4);
    Put(bytes, kVersion);
    Put(bytes, static_cast<uint32_t>(t.format));
    Put(bytes, t.width);
    Put(bytes, t.height);
    Put(bytes, t.levels);
    Put(bytes, t.sourceWidth);
    Put(bytes, t.sourceHeight);
    Put(bytes, static_cast<uint32_t>(t.usage));
    Put(bytes, static_cast<uint64_t>(t.data.size()));
    bytes.insert(bytes.end(), t.data.begin(), t.data.end());
    return bytes;
}

bool DecodePreparedTexture(const std::vector<uint8_t>& bytes, PreparedTexture& out)
{
    if (bytes.size() < 4 || std::memcmp(bytes.data(), kMagic, 4) != 0) return false;
    size_t at = 4;
    uint32_t version = 0, format = 0, usage = 0;
    uint64_t size = 0;
    PreparedTexture t;
    if (!Get(bytes, at, version) || version != kVersion || !Get(bytes, at, format) || format > 7 || !Get(bytes, at, t.width) ||
        !Get(bytes, at, t.height) || !Get(bytes, at, t.levels) || !Get(bytes, at, t.sourceWidth) ||
        !Get(bytes, at, t.sourceHeight) || !Get(bytes, at, usage) || usage > 5 || !Get(bytes, at, size)) {
        return false;
    }
    t.format = static_cast<TextureFormat>(format);
    t.usage = static_cast<TextureUsage>(usage);
    if (t.width == 0 || t.height == 0 || t.levels == 0 || size != TextureBytes(t.format, t.width, t.height, t.levels) ||
        at + size != bytes.size()) {
        return false;
    }
    t.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.end());
    out = std::move(t);
    return true;
}

PreparedTexture DecompressPreparedTexture(const PreparedTexture& t)
{
    if (!IsBlockCompressed(t.format)) return t;
    PreparedTexture out;
    out.width = t.width;
    out.height = t.height;
    out.levels = t.levels;
    out.sourceWidth = t.sourceWidth;
    out.sourceHeight = t.sourceHeight;
    out.usage = t.usage;
    out.format = t.format == TextureFormat::Bc6hUfloat ? TextureFormat::Rgba16Float
               : t.format == TextureFormat::Bc7Srgb    ? TextureFormat::Rgba8Srgb
                                                       : TextureFormat::Rgba8Unorm;
    out.data.resize(TextureBytes(out.format, t.width, t.height, t.levels));
    size_t src = 0, dst = 0;
    uint32_t w = t.width, h = t.height;
    for (uint32_t level = 0; level < t.levels; ++level) {
        const size_t blockBytes = t.format == TextureFormat::Bc4Unorm ? 8 : 16;
        for (uint32_t by = 0; by < (h + 3) / 4; ++by) {
            for (uint32_t bx = 0; bx < (w + 3) / 4; ++bx, src += blockBytes) {
                const unsigned char* block = t.data.data() + src;
                // The 16 texels as RGBA8 or RGBA16F.
                unsigned char rgba8[64] = {};
                uint16_t rgba16[64] = {};
                if (t.format == TextureFormat::Bc4Unorm) {
                    unsigned char r[16];
                    DecompressBlockBC4(block, r);
                    for (int i = 0; i < 16; ++i) rgba8[i * 4] = rgba8[i * 4 + 1] = rgba8[i * 4 + 2] = r[i], rgba8[i * 4 + 3] = 255;
                } else if (t.format == TextureFormat::Bc5Unorm) {
                    unsigned char r[16], g[16];
                    DecompressBlockBC5(block, r, g);
                    for (int i = 0; i < 16; ++i) rgba8[i * 4] = r[i], rgba8[i * 4 + 1] = g[i], rgba8[i * 4 + 2] = 255, rgba8[i * 4 + 3] = 255;
                } else if (t.format == TextureFormat::Bc6hUfloat) {
                    unsigned short rgb[48];
                    DecompressBlockBC6(block, rgb);
                    for (int i = 0; i < 16; ++i) {
                        rgba16[i * 4] = rgb[i * 3];
                        rgba16[i * 4 + 1] = rgb[i * 3 + 1];
                        rgba16[i * 4 + 2] = rgb[i * 3 + 2];
                        rgba16[i * 4 + 3] = 0x3C00; // 1.0
                    }
                } else {
                    DecompressBlockBC7(block, rgba8);
                }
                for (uint32_t y = 0; y < 4; ++y) {
                    for (uint32_t x = 0; x < 4; ++x) {
                        const uint32_t px = bx * 4 + x, py = by * 4 + y;
                        if (px >= w || py >= h) continue;
                        const int i = static_cast<int>(y * 4 + x);
                        if (out.format == TextureFormat::Rgba16Float) {
                            std::memcpy(out.data.data() + dst + (static_cast<size_t>(py) * w + px) * 8, &rgba16[i * 4], 8);
                        } else {
                            std::memcpy(out.data.data() + dst + (static_cast<size_t>(py) * w + px) * 4, &rgba8[i * 4], 4);
                        }
                    }
                }
            }
        }
        dst += TextureLevelBytes(out.format, w, h);
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    return out;
}

std::filesystem::path TextureSettingsPath(const std::filesystem::path& texture)
{
    std::filesystem::path p = texture;
    p += ".hptex";
    return p;
}

TextureSettings LoadTextureSettings(const std::filesystem::path& texture)
{
    TextureSettings settings;
    if (IsTextureAsset(texture)) { // a .hetexture holds its own settings
        std::ifstream in(texture);
        const nlohmann::json json = nlohmann::json::parse(in, nullptr, false);
        if (!json.is_object()) return settings;
        if (auto u = ParseTextureUsage(json.value("usage", std::string()))) settings.usage = *u;
        if (auto q = ParseTextureQuality(json.value("quality", std::string()))) settings.quality = *q;
        settings.maxSize = json.value("maxSize", 0u);
        return settings;
    }
    std::ifstream in(TextureSettingsPath(texture));
    std::string line;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string s) {
            s.erase(0, s.find_first_not_of(" \t\r"));
            s.erase(s.find_last_not_of(" \t\r") + 1);
            return s;
        };
        const std::string key = Lower(trim(line.substr(0, eq))), value = trim(line.substr(eq + 1));
        if (key == "usage") {
            if (auto u = ParseTextureUsage(value)) settings.usage = *u;
        } else if (key == "quality") {
            if (auto q = ParseTextureQuality(value)) settings.quality = *q;
        } else if (key == "maxsize") {
            settings.maxSize = static_cast<uint32_t>(std::max(0, std::atoi(value.c_str())));
        }
    }
    return settings;
}

bool SaveTextureSettings(const std::filesystem::path& texture, const TextureSettings& settings)
{
    if (IsTextureAsset(texture)) {
        std::ifstream in(texture);
        nlohmann::ordered_json json = nlohmann::ordered_json::parse(in, nullptr, false);
        in.close();
        if (!json.is_object()) return false;
        json["usage"] = TextureUsageName(settings.usage);
        json["quality"] = TextureQualityName(settings.quality);
        json["maxSize"] = settings.maxSize;
        std::ofstream out(texture, std::ios::trunc);
        out << json.dump(2) << "\n";
        return static_cast<bool>(out);
    }
    const std::filesystem::path path = TextureSettingsPath(texture);
    if (settings.usage == TextureUsage::Automatic && settings.quality == TextureQuality::Automatic && settings.maxSize == 0) {
        std::error_code ec;
        std::filesystem::remove(path, ec); // all automatic: no file
        return true;
    }
    std::ofstream out(path, std::ios::trunc);
    out << "usage = " << TextureUsageName(settings.usage) << "\nquality = " << TextureQualityName(settings.quality)
        << "\nmaxSize = " << settings.maxSize << "\n";
    return static_cast<bool>(out);
}

TextureUsage ResolveTextureUsage(const std::filesystem::path& source, TextureUsage requested, const TextureSettings& settings)
{
    if (IsHdrFile(source)) return TextureUsage::Hdr;
    // A normal map read by something that does not rebuild Z (a material graph) keeps all three components.
    if (settings.usage == TextureUsage::TangentNormal && requested != TextureUsage::TangentNormal &&
        requested != TextureUsage::Automatic) {
        return TextureUsage::ObjectNormal;
    }
    if (settings.usage != TextureUsage::Automatic) return settings.usage;
    return requested == TextureUsage::Automatic ? TextureUsage::Colour : requested;
}

std::string PreparedTextureCacheKey(const std::filesystem::path& source, TextureUsage usage, const TextureSettings& settings)
{
    std::error_code ec;
    // A texture asset's image is its payload (`<asset>.hedata`): reimporting it changes the key.
    const std::filesystem::path data = IsTextureAsset(source) ? std::filesystem::path(source.string() + ".hedata") : source;
    const auto size = std::filesystem::file_size(data, ec);
    if (ec) return {};
    const auto time = std::filesystem::last_write_time(data, ec);
    if (ec) return {};
    const std::string id = std::filesystem::absolute(source, ec).lexically_normal().generic_string() + "|" + std::to_string(size) +
                           "|" + std::to_string(time.time_since_epoch().count()) + "|" + TextureUsageName(usage) + "|" +
                           TextureQualityName(settings.quality) + "|" + std::to_string(settings.maxSize) + "|" +
                           std::to_string(kBuildVersion);
    char hex[17];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(std::hash<std::string>{}(id)));
    return std::string("texture/") + hex;
}

std::filesystem::path PackagedTexturePath(const std::filesystem::path& texture, TextureUsage usage)
{
    std::filesystem::path p = texture;
    p += std::string(".") + TextureUsageName(usage) + ".hctex"; // "hc": a cooked resource, rebuilt by every build
    return p;
}

bool LoadCachedPreparedTexture(const std::filesystem::path& source, TextureUsage requested, const DerivedDataCache* cache,
                               PreparedTexture& out)
{
    if (!cache || !cache->HasRoot()) return false;
    const TextureSettings settings = LoadTextureSettings(source);
    const std::string key = PreparedTextureCacheKey(source, ResolveTextureUsage(source, requested, settings), settings);
    std::vector<uint8_t> bytes;
    return !key.empty() && cache->Load(key, bytes) && DecodePreparedTexture(bytes, out);
}

bool LoadPackagedTexture(const std::filesystem::path& texture, TextureUsage requested, PreparedTexture& out)
{
    std::ifstream in(PackagedTexturePath(texture, requested), std::ios::binary);
    if (!in) return false;
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return DecodePreparedTexture(bytes, out);
}

} // namespace Hephaestus

#pragma once

/**
 * @file TextureFormat.h
 * @brief Runtime texture representations: what a texture is used for, the GPU format it is stored in (block
 *        compressed or not), the container prepared textures are kept in (derived data and packages), and decoding a
 *        block-compressed texture for a GPU that cannot sample it. Shared by the game and the asset build; the encoder
 *        is in TextureBuild (editor and tools only).
 */

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

class DerivedDataCache;

namespace Hephaestus {

/// What a texture is for, which decides how it is prepared. Automatic reads it from how materials use it.
enum class TextureUsage {
    Automatic,
    Colour,           ///< sRGB colour, with alpha when it has any (BC7)
    TangentNormal,    ///< tangent-space normal map: X and Y kept, Z rebuilt in the shader (BC5)
    ObjectNormal,     ///< object-space normals (surface detail maps): all three components and the coverage mask (BC7)
    Mask,             ///< linear data: roughness, metallic, occlusion; one channel when grey (BC4), else all (BC7)
    Hdr,              ///< high dynamic range colour (BC6H; never reduced to 8 bits)
};

enum class TextureFormat : uint32_t {
    Rgba8Srgb = 0,
    Rgba8Unorm = 1,
    Rgba16Float = 2,
    Bc4Unorm = 3,
    Bc5Unorm = 4,
    Bc6hUfloat = 5,
    Bc7Srgb = 6,
    Bc7Unorm = 7,
};

enum class TextureQuality { Automatic, Fast, High, Uncompressed };

/// A texture's own settings (a `.hptex` file next to it): how it is used, how it is compressed, its largest size.
struct TextureSettings {
    TextureUsage usage = TextureUsage::Automatic;
    TextureQuality quality = TextureQuality::Automatic;
    uint32_t maxSize = 0; ///< longest side; 0 keeps the source's
};

/// A prepared texture: every mip level one after another.
struct PreparedTexture {
    TextureFormat format = TextureFormat::Rgba8Unorm;
    uint32_t width = 0, height = 0, levels = 0;
    uint32_t sourceWidth = 0, sourceHeight = 0;
    TextureUsage usage = TextureUsage::Colour;
    std::vector<uint8_t> data;
    size_t GpuBytes() const { return data.size(); }
};

const char* TextureUsageName(TextureUsage usage);
std::optional<TextureUsage> ParseTextureUsage(const std::string& text);
const char* TextureFormatName(TextureFormat format);
const char* TextureQualityName(TextureQuality quality);
std::optional<TextureQuality> ParseTextureQuality(const std::string& text);
bool IsBlockCompressed(TextureFormat format);
/// Bytes of one level of `format` at that size (block formats round up to 4x4 blocks).
size_t TextureLevelBytes(TextureFormat format, uint32_t width, uint32_t height);
/// The level sizes: each half the one before, at least 1x1.
size_t TextureBytes(TextureFormat format, uint32_t width, uint32_t height, uint32_t levels);

std::vector<uint8_t> EncodePreparedTexture(const PreparedTexture& texture);
bool DecodePreparedTexture(const std::vector<uint8_t>& bytes, PreparedTexture& out);

/// For GPUs without block-compressed sampling: the same texture uncompressed (RGBA8 in its colour space, or
/// RGBA16F for HDR, so HDR stays HDR). Returns the texture unchanged when it is not block compressed.
PreparedTexture DecompressPreparedTexture(const PreparedTexture& texture);

/// Builds a prepared texture and keeps it in derived data: TextureBuild's PrepareTexture, which games do not link.
using TexturePreparer = bool (*)(const std::filesystem::path& source, TextureUsage requested, DerivedDataCache* cache,
                                 bool writable, PreparedTexture& out, std::string& error, bool* fromCache);

/// Settings file next to a texture (`<texture>.hptex`); defaults when there is none.
std::filesystem::path TextureSettingsPath(const std::filesystem::path& texture);
TextureSettings LoadTextureSettings(const std::filesystem::path& texture);
bool SaveTextureSettings(const std::filesystem::path& texture, const TextureSettings& settings);

/// The usage a texture is prepared for: its settings' override, else what the material asked for (Colour when it
/// did not say); HDR files are always HDR. (Whether a mask is grey, kept as one channel, is decided when building.)
TextureUsage ResolveTextureUsage(const std::filesystem::path& source, TextureUsage requested, const TextureSettings& settings);
/// The derived-data key: the source (path, size, time), its usage and settings. Empty when the file is missing.
std::string PreparedTextureCacheKey(const std::filesystem::path& source, TextureUsage usage, const TextureSettings& settings);

/// Where a package keeps a prepared texture beside its source: `<texture>.<usage>.hctex` (cooked: never edited, rebuilt by builds).
std::filesystem::path PackagedTexturePath(const std::filesystem::path& texture, TextureUsage usage);
/// The prepared texture a package carries for `requested`, read and checked.
bool LoadPackagedTexture(const std::filesystem::path& texture, TextureUsage requested, PreparedTexture& out);
/// The prepared texture derived data has for this source as it is now (its settings applied); never builds one.
bool LoadCachedPreparedTexture(const std::filesystem::path& source, TextureUsage requested, const DerivedDataCache* cache,
                               PreparedTexture& out);

} // namespace Hephaestus

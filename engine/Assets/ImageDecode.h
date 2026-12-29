#pragma once

/**
 * @file ImageDecode.h
 * @brief Decoding an image file held in memory to RGBA8: CRN (crunch), DDS (BC1 to BC5, BC7 and 32-bit RGBA or
 *        BGRA) and whatever stb_image reads (PNG, JPEG, TGA, BMP, PSD, GIF). Only the top level of a mipmapped or
 *        cube file is decoded. Channels come out as stored: a swizzled format (DXT5 xGxR, DXN YX) is not unswizzled,
 *        a BC4 image is grey and a BC5 image has blue 0. Game modules reach it through HPScriptHostAPI.imageDecode.
 */

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Hephaestus {

struct DecodedImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba; ///< width * height * 4 bytes, rows top to bottom
};

/// Decodes `data`, recognised by its signature. Returns false with a message in `error` when the format is not one of
/// those above or the file is damaged; nothing reads past `size`.
bool DecodeImageToRgba8(const uint8_t* data, size_t size, DecodedImage& out, std::string& error);

} // namespace Hephaestus

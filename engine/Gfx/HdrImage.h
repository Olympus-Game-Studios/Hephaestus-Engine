#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Hephaestus {

/// A high dynamic range image (an HDRI): Radiance .hdr through stb_image, OpenEXR .exr through tinyexr.
/// RGBA floats, bottom row first (as VulkanTexture::LoadHDRFromFile and the sky's SH projection expect).
bool LoadHdrImageRgba(const std::string& path, std::vector<float>& outPixels, int& outWidth, int& outHeight);

/// Whether a file extension (".hdr", ".EXR", ...) is one LoadHdrImageRgba reads.
bool IsHdrImageExtension(std::string extension);

/// A float as a 16-bit half (round to nearest even). Values past the largest half (65504), such as an HDRI's sun,
/// become 65504 rather than infinity, so they stay the brightest finite value when filtered.
uint16_t FloatToHalf(float value);

} // namespace Hephaestus

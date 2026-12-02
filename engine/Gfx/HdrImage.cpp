#include "HdrImage.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "stb_image.h"

// tinyexr is vendored with tinyusdz (v1 single-header API); nanozlib, beside it, decompresses ZIP-coded EXRs, so it
// needs neither miniz nor zlib.
#define TINYEXR_USE_MINIZ 0
#define TINYEXR_USE_STB_ZLIB 0
#define TINYEXR_USE_NANOZLIB 1
#define TINYEXR_USE_THREAD 1 // decodes an EXR's blocks on every core (std::thread): an 8k sky was 1.6 s on one
#define TINYEXR_USE_OPENMP 0
#define TINYEXR_IMPLEMENTATION
#include "../../extern/tinyusdz/src/external/tinyexr.h"

namespace Hephaestus {

uint16_t FloatToHalf(float value) {
    uint32_t f = 0;
    std::memcpy(&f, &value, sizeof(f));
    const uint32_t sign = (f >> 16) & 0x8000u;
    const uint32_t magnitude = f & 0x7FFFFFFFu;
    if (magnitude >= 0x7F800000u) return static_cast<uint16_t>(sign | (magnitude > 0x7F800000u ? 0x7E00u : 0x7C00u)); // NaN, inf
    if (magnitude >= 0x477FF000u) return static_cast<uint16_t>(sign | 0x7BFFu); // would round past 65504
    if (magnitude < 0x38800000u) { // a half subnormal, or zero
        if (magnitude < 0x33000000u) return static_cast<uint16_t>(sign);
        const uint32_t exponent = magnitude >> 23;
        const uint32_t mantissa = (magnitude & 0x7FFFFFu) | 0x800000u;
        const uint32_t shift = 126u - exponent;
        uint32_t h = mantissa >> shift;
        const uint32_t rest = mantissa & ((1u << shift) - 1u), halfway = 1u << (shift - 1u);
        if (rest > halfway || (rest == halfway && (h & 1u))) ++h;
        return static_cast<uint16_t>(sign | h);
    }
    uint32_t h = (magnitude - 0x38000000u) >> 13; // exponent bias 127 to 15
    const uint32_t rest = magnitude & 0x1FFFu;
    if (rest > 0x1000u || (rest == 0x1000u && (h & 1u))) ++h;
    return static_cast<uint16_t>(sign | h);
}

bool IsHdrImageExtension(std::string extension) {
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".hdr" || extension == ".exr";
}

bool LoadHdrImageRgba(const std::string& named, std::vector<float>& outPixels, int& outWidth, int& outHeight) {
    // A texture asset's image is its payload (NativeAssets::TextureImagePath; not included here: HdrImage stays light).
    std::string extension = std::filesystem::path(named).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::string path = extension == ".hetexture" ? named + ".hedata" : named;
    // EXR by its first bytes (a texture asset's payload has no .exr extension).
    unsigned char magic[4] = {};
    {
        std::FILE* file = std::fopen(path.c_str(), "rb");
        if (file) {
            if (std::fread(magic, 1, 4, file) != 4) magic[0] = 0;
            std::fclose(file);
        }
    }
    if (magic[0] == 0x76 && magic[1] == 0x2f && magic[2] == 0x31 && magic[3] == 0x01) {
        float* rgba = nullptr;
        const char* error = nullptr;
        if (LoadEXR(&rgba, &outWidth, &outHeight, path.c_str(), &error) != TINYEXR_SUCCESS) {
            if (error) FreeEXRErrorMessage(error);
            return false;
        }
        // tinyexr gives the top row first; the HDRI path wants the bottom row first, as stbi_loadf flipped gives it.
        const size_t row = static_cast<size_t>(outWidth) * 4;
        outPixels.resize(row * static_cast<size_t>(outHeight));
        for (int y = 0; y < outHeight; ++y) {
            std::memcpy(&outPixels[row * static_cast<size_t>(outHeight - 1 - y)], rgba + row * static_cast<size_t>(y),
                        row * sizeof(float));
        }
        std::free(rgba);
        return true;
    }
    int channels = 0;
    stbi_set_flip_vertically_on_load(true);
    float* pixels = stbi_loadf(path.c_str(), &outWidth, &outHeight, &channels, STBI_rgb_alpha);
    stbi_set_flip_vertically_on_load(false);
    if (!pixels) {
        return false;
    }
    outPixels.assign(pixels, pixels + static_cast<size_t>(outWidth) * outHeight * 4);
    stbi_image_free(pixels);
    return true;
}

} // namespace Hephaestus

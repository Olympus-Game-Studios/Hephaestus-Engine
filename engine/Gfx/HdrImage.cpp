#include "HdrImage.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "stb_image.h"

// tinyexr is vendored with tinyusdz (v1 single-header API); nanozlib, beside it, decompresses ZIP-coded EXRs, so it
// needs neither miniz nor zlib.
#define TINYEXR_USE_MINIZ 0
#define TINYEXR_USE_STB_ZLIB 0
#define TINYEXR_USE_NANOZLIB 1
#define TINYEXR_USE_THREAD 0
#define TINYEXR_USE_OPENMP 0
#define TINYEXR_IMPLEMENTATION
#include "../../extern/tinyusdz/src/external/tinyexr.h"

namespace Hephaestus {

bool IsHdrImageExtension(std::string extension) {
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".hdr" || extension == ".exr";
}

bool LoadHdrImageRgba(const std::string& path, std::vector<float>& outPixels, int& outWidth, int& outHeight) {
    std::string extension = std::filesystem::path(path).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".exr") {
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

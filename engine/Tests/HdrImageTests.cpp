#include "Gfx/HdrImage.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "../../extern/tinyusdz/src/external/tinyexr.h" // SaveEXR, compiled in HdrImage.cpp

namespace {

bool Check(bool condition, const std::string& message) {
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    return condition;
}

} // namespace

int main() {
    bool ok = true;
    ok &= Check(Hephaestus::IsHdrImageExtension(".EXR") && Hephaestus::IsHdrImageExtension(".hdr") &&
                    !Hephaestus::IsHdrImageExtension(".png"),
                "hdr and exr are HDR image extensions, any case; png is not");

    // A 2x2 OpenEXR, its top row bright red (beyond 1, as an HDRI's sun is) and its bottom row green.
    const std::vector<float> rgba = {8.0f, 0, 0, 1, 8.0f, 0, 0, 1, 0, 1.0f, 0, 1, 0, 1.0f, 0, 1};
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "hephaestus_hdr_image_test.exr";
    const char* error = nullptr;
    ok &= Check(SaveEXR(rgba.data(), 2, 2, 4, 0, file.string().c_str(), &error) == TINYEXR_SUCCESS, "a test EXR is written");

    std::vector<float> pixels;
    int width = 0, height = 0;
    ok &= Check(Hephaestus::LoadHdrImageRgba(file.string(), pixels, width, height) && width == 2 && height == 2 &&
                    pixels.size() == 16,
                "the EXR loads as 2x2 RGBA floats");
    if (pixels.size() == 16) {
        ok &= Check(std::fabs(pixels[1] - 1.0f) < 1e-3f && pixels[0] < 1e-3f, "the bottom row comes first (green)");
        ok &= Check(std::fabs(pixels[8] - 8.0f) < 1e-2f, "values above 1 are kept (the top row's red is 8)");
    }
    ok &= Check(!Hephaestus::LoadHdrImageRgba((file.parent_path() / "no_such_file.exr").string(), pixels, width, height),
                "a missing file fails");
    std::filesystem::remove(file);

    using Hephaestus::FloatToHalf;
    ok &= Check(FloatToHalf(1.0f) == 0x3C00 && FloatToHalf(0.5f) == 0x3800 && FloatToHalf(-2.0f) == 0xC000 &&
                    FloatToHalf(0.0f) == 0 && FloatToHalf(65504.0f) == 0x7BFF,
                "halves of ordinary values");
    ok &= Check(FloatToHalf(1.0f + 1.0f / 1024.0f) == 0x3C01 && FloatToHalf(1.0f + 1.0f / 2048.0f) == 0x3C00 &&
                    FloatToHalf(1.0f + 3.0f / 2048.0f) == 0x3C02,
                "halves round to nearest, ties to even");
    ok &= Check(FloatToHalf(1.0e6f) == 0x7BFF && FloatToHalf(INFINITY) == 0x7C00 && FloatToHalf(std::ldexp(1.0f, -24)) == 0x0001 &&
                    FloatToHalf(std::ldexp(1.0f, -26)) == 0,
                "a sun past the half range stays finite; subnormals and underflow");
    return ok ? 0 : 1;
}

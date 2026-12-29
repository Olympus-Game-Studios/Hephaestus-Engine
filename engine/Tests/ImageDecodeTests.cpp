#include "Assets/ImageDecode.h"

#include <cmath>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool Check(bool condition, const std::string& message)
{
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

// An 8x8 image of four flat 4x4 quadrants (red alpha 255, green alpha 128 / blue alpha 64, white alpha 0), made with
// crunch's own compressor at quality 255 and no mipmaps: `crunch -file quads.tga -DXT5` and `-DXT1`.
const uint8_t kQuadsDxt5[] = {
    0x48, 0x78, 0x00, 0x4a, 0xc5, 0x7b, 0x00, 0x00, 0x00, 0xbf, 0x91, 0xb6, 0x00, 0x08, 0x00, 0x08,
    0x01, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x4a, 0x00, 0x00, 0x18, 0x00, 0x02, 0x00, 0x00, 0x62, 0x00, 0x00, 0x0e, 0x00,
    0x02, 0x00, 0x00, 0x70, 0x00, 0x00, 0x0e, 0x00, 0x02, 0x00, 0x00, 0x7e, 0x00, 0x00, 0x0e, 0x00,
    0x02, 0x00, 0x31, 0x00, 0x00, 0x8c, 0x00, 0x00, 0x00, 0xbd, 0x00, 0x82, 0x60, 0x80, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x14, 0x98, 0x04, 0x09, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x8d, 0x95,
    0x80, 0xb8, 0x00, 0xc6, 0x60, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0xd4, 0x60, 0x03, 0xfc,
    0x04, 0x02, 0x60, 0x80, 0x00, 0x00, 0x00, 0x00, 0x08, 0x23, 0x6c, 0xce, 0x73, 0xf4, 0x03, 0x86,
    0x60, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1e, 0x57, 0x20, 0x03, 0xfc, 0x00, 0x0a, 0x60, 0x00,
    0x40, 0x00, 0x00, 0x00, 0x00, 0x14, 0x00, 0x29, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40,
    0x00, 0xa6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x02, 0x98, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x04, 0x00, 0x0a, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x29, 0xd8
};
const uint8_t kQuadsDxt1[] = {
    0x48, 0x78, 0x00, 0x4a, 0xaf, 0x97, 0x00, 0x00, 0x00, 0x8f, 0x67, 0x9b, 0x00, 0x08, 0x00, 0x08,
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x4a, 0x00, 0x00, 0x18, 0x00, 0x02, 0x00, 0x00, 0x62, 0x00, 0x00, 0x0e, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x1e, 0x00, 0x00, 0x70, 0x00, 0x00, 0x00, 0x8e, 0x00, 0x82, 0x60, 0x80, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x14, 0x98, 0x04, 0x09, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x8d, 0x95,
    0x80, 0xb8, 0x00, 0xc6, 0x60, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0xd4, 0x60, 0x03, 0xfc,
    0x00, 0x0a, 0x60, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x14, 0x00, 0x29, 0x80, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x40, 0x00, 0xa6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x2a
};

struct Rgba {
    uint8_t r, g, b, a;
};
const Rgba kQuadrants[4] = {{255, 0, 0, 255}, {0, 255, 0, 128}, {0, 0, 255, 64}, {255, 255, 255, 0}};

Rgba Pixel(const Hephaestus::DecodedImage& image, uint32_t x, uint32_t y)
{
    const uint8_t* p = &image.rgba[(size_t(y) * image.width + x) * 4];
    return {p[0], p[1], p[2], p[3]};
}

// Pixels in quadrants `first` to `last` match their quadrant's colour; alpha too when `withAlpha`.
bool QuadrantsMatch(const Hephaestus::DecodedImage& image, int first, int last, bool withAlpha)
{
    if (image.width != 8 || image.height != 8 || image.rgba.size() != 8 * 8 * 4) return false;
    for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 8; ++x) {
            const int q = int(y / 4) * 2 + int(x / 4);
            if (q < first || q > last) continue;
            const Rgba p = Pixel(image, x, y), e = kQuadrants[q];
            if (p.r != e.r || p.g != e.g || p.b != e.b || (withAlpha && p.a != e.a)) return false;
        }
    }
    return true;
}

std::vector<uint8_t> DdsHeader(uint32_t width, uint32_t height, const char* fourCC)
{
    std::vector<uint8_t> h(128, 0);
    auto put = [&](size_t at, uint32_t v) { std::memcpy(&h[at], &v, 4); };
    std::memcpy(h.data(), "DDS ", 4);
    put(4, 124);
    put(12, height);
    put(16, width);
    put(76, 32);
    if (fourCC) {
        put(80, 0x4);
        std::memcpy(&h[84], fourCC, 4);
    } else {
        put(80, 0x41); // RGB with alpha
        put(88, 32);
        put(92, 0x00ff0000);
        put(96, 0x0000ff00);
        put(100, 0x000000ff);
        put(104, 0xff000000);
    }
    return h;
}

bool Decode(const std::vector<uint8_t>& bytes, Hephaestus::DecodedImage& image, std::string& error)
{
    error.clear();
    return Hephaestus::DecodeImageToRgba8(bytes.data(), bytes.size(), image, error);
}

bool TestCrn()
{
    bool ok = true;
    Hephaestus::DecodedImage image;
    std::string error;
    ok &= Check(Hephaestus::DecodeImageToRgba8(kQuadsDxt5, sizeof kQuadsDxt5, image, error) &&
                    QuadrantsMatch(image, 0, 3, true),
                "a DXT5 CRN decodes to its size, colours and alpha: " + error);
    // DXT1 alpha is one bit: the opaque quadrant keeps alpha, the others are compared by colour only, and the
    // transparent one not at all.
    ok &= Check(Hephaestus::DecodeImageToRgba8(kQuadsDxt1, sizeof kQuadsDxt1, image, error) &&
                    QuadrantsMatch(image, 0, 0, true) && QuadrantsMatch(image, 1, 2, false),
                "a DXT1 CRN decodes to its colours: " + error);

    bool truncatedFail = true;
    for (size_t size = 1; size < sizeof kQuadsDxt5; ++size) {
        truncatedFail &= !Hephaestus::DecodeImageToRgba8(kQuadsDxt5, size, image, error) && !error.empty();
    }
    ok &= Check(truncatedFail, "a CRN cut short anywhere is rejected");
    std::vector<uint8_t> damaged(kQuadsDxt5, kQuadsDxt5 + sizeof kQuadsDxt5);
    damaged[18] = 11; // the format byte: ETC1, which is not decoded
    ok &= Check(!Decode(damaged, image, error) && !error.empty(), "an unsupported CRN format is rejected");
    return ok;
}

bool TestDds()
{
    bool ok = true;
    Hephaestus::DecodedImage image;
    std::string error;

    // 6x6 BC1: 2x2 blocks, each solid red (colour 0 is 565 red, every index 0).
    std::vector<uint8_t> bc1 = DdsHeader(6, 6, "DXT1");
    for (int i = 0; i < 4; ++i) bc1.insert(bc1.end(), {0x00, 0xF8, 0x00, 0x00, 0, 0, 0, 0});
    bool red = Decode(bc1, image, error) && image.width == 6 && image.height == 6 && image.rgba.size() == 6 * 6 * 4;
    for (uint32_t y = 0; red && y < 6; ++y) {
        for (uint32_t x = 0; red && x < 6; ++x) {
            const Rgba p = Pixel(image, x, y);
            red = p.r == 255 && p.g == 0 && p.b == 0 && p.a == 255;
        }
    }
    ok &= Check(red, "a BC1 DDS whose size is not a multiple of 4 decodes to its colour: " + error);

    std::vector<uint8_t> shortBc1(bc1.begin(), bc1.end() - 1);
    ok &= Check(!Decode(shortBc1, image, error) && !error.empty(), "a DDS that ends inside its top level is rejected");

    std::vector<uint8_t> bgra = DdsHeader(2, 1, nullptr);
    bgra.insert(bgra.end(), {10, 20, 30, 40, 50, 60, 70, 80});
    ok &= Check(Decode(bgra, image, error) && image.width == 2 && Pixel(image, 0, 0).r == 30 &&
                    Pixel(image, 0, 0).b == 10 && Pixel(image, 1, 0).a == 80,
                "a 32-bit BGRA DDS comes out as RGBA: " + error);

    std::vector<uint8_t> unknown = DdsHeader(4, 4, "ABCD");
    unknown.resize(unknown.size() + 16);
    ok &= Check(!Decode(unknown, image, error) && error.find("ABCD") != std::string::npos,
                "an unknown FourCC is rejected");
    std::vector<uint8_t> header(bc1.begin(), bc1.begin() + 100);
    ok &= Check(!Decode(header, image, error) && !error.empty(), "a truncated DDS header is rejected");
    return ok;
}

bool TestOther()
{
    bool ok = true;
    Hephaestus::DecodedImage image;
    std::string error;
    const std::vector<uint8_t> junk = {'n', 'o', 't', ' ', 'a', 'n', ' ', 'i', 'm', 'a', 'g', 'e'};
    ok &= Check(!Decode(junk, image, error) && !error.empty() && image.rgba.empty(),
                "bytes that are no image are rejected");
    ok &= Check(!Hephaestus::DecodeImageToRgba8(nullptr, 0, image, error), "no data is rejected");
    return ok;
}

bool ReadFile(const char* path, std::vector<uint8_t>& bytes)
{
    std::ifstream in(path, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return in.good() || in.eof();
}

// `ImageDecodeTests <image> <reference>`: decodes both and reports how far apart they are, per channel.
int Compare(const char* imagePath, const char* referencePath)
{
    std::vector<uint8_t> bytes[2];
    Hephaestus::DecodedImage images[2];
    std::string error;
    const char* paths[2] = {imagePath, referencePath};
    for (int i = 0; i < 2; ++i) {
        if (!ReadFile(paths[i], bytes[i]) || !Hephaestus::DecodeImageToRgba8(bytes[i].data(), bytes[i].size(), images[i], error)) {
            std::cerr << paths[i] << ": " << (error.empty() ? "cannot be read" : error) << '\n';
            return 1;
        }
    }
    if (images[0].width != images[1].width || images[0].height != images[1].height) {
        std::cerr << "sizes differ: " << images[0].width << 'x' << images[0].height << " and " << images[1].width << 'x'
                  << images[1].height << '\n';
        return 1;
    }
    std::cout << images[0].width << 'x' << images[0].height << '\n';
    for (int c = 0; c < 4; ++c) {
        int largest = 0;
        double squares = 0.0;
        for (size_t i = c; i < images[0].rgba.size(); i += 4) {
            const int d = std::abs(int(images[0].rgba[i]) - int(images[1].rgba[i]));
            largest = std::max(largest, d);
            squares += double(d) * d;
        }
        const double mse = squares / (images[0].rgba.size() / 4);
        std::cout << "RGBA"[c] << ": largest difference " << largest << ", PSNR "
                  << (mse == 0.0 ? std::string("exact") : std::to_string(10.0 * std::log10(255.0 * 255.0 / mse)) + " dB") << '\n';
    }
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 3) return Compare(argv[1], argv[2]);
    bool ok = TestCrn();
    ok &= TestDds();
    ok &= TestOther();
    std::cout << (ok ? "ImageDecode tests passed\n" : "ImageDecode tests FAILED\n");
    return ok ? 0 : 1;
}

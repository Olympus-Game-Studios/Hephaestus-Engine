// ImageCompare: how far one picture is from another, for automated rendering checks (optimised geometry against the
// original, upscalers against native, a build against a reference capture).
//
//   ImageCompare <reference.png> <test.png> [--region x y w h] [--threshold <0-255>] [--max-differing <percent>]
//                [--min-psnr <dB>] [--diff <out.png>]
//
// Prints the mean absolute difference, the PSNR and the share of pixels whose largest channel difference is over the
// threshold (default 16). Exits 1 when a --max-differing or --min-psnr limit is broken, 2 on bad input. --diff writes
// the difference, amplified four times, so a person can see where the pictures part.

#define STB_IMAGE_IMPLEMENTATION
#include "../../extern/stb_image.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../extern/glfw/deps/stb_image_write.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: ImageCompare <reference.png> <test.png> [--region x y w h] [--threshold n] "
                             "[--max-differing percent] [--min-psnr dB] [--diff out.png]\n");
        return 2;
    }
    int rx = 0, ry = 0, rw = -1, rh = -1, threshold = 16;
    double maxDiffering = -1.0, minPsnr = -1.0;
    std::string diffPath;
    for (int i = 3; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--region" && i + 4 < argc) {
            rx = std::atoi(argv[++i]);
            ry = std::atoi(argv[++i]);
            rw = std::atoi(argv[++i]);
            rh = std::atoi(argv[++i]);
        } else if (arg == "--threshold" && i + 1 < argc) {
            threshold = std::atoi(argv[++i]);
        } else if (arg == "--max-differing" && i + 1 < argc) {
            maxDiffering = std::atof(argv[++i]);
        } else if (arg == "--min-psnr" && i + 1 < argc) {
            minPsnr = std::atof(argv[++i]);
        } else if (arg == "--diff" && i + 1 < argc) {
            diffPath = argv[++i];
        } else {
            std::fprintf(stderr, "unknown option %s\n", arg.c_str());
            return 2;
        }
    }
    int w = 0, h = 0, n = 0, w2 = 0, h2 = 0, n2 = 0;
    unsigned char* a = stbi_load(argv[1], &w, &h, &n, 3);
    unsigned char* b = stbi_load(argv[2], &w2, &h2, &n2, 3);
    if (!a || !b || w != w2 || h != h2) {
        std::fprintf(stderr, "cannot compare: %s\n", !a || !b ? "could not read a picture" : "the sizes differ");
        return 2;
    }
    if (rw < 0) rw = w - rx;
    if (rh < 0) rh = h - ry;
    rx = std::clamp(rx, 0, w);
    ry = std::clamp(ry, 0, h);
    rw = std::clamp(rw, 0, w - rx);
    rh = std::clamp(rh, 0, h - ry);
    const size_t pixels = static_cast<size_t>(rw) * rh;
    if (pixels == 0) {
        std::fprintf(stderr, "the region is empty\n");
        return 2;
    }
    double absSum = 0.0, sqSum = 0.0;
    size_t differing = 0;
    std::vector<unsigned char> diff(diffPath.empty() ? 0 : pixels * 3);
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            const size_t i = (static_cast<size_t>(ry + y) * w + (rx + x)) * 3;
            int largest = 0;
            for (int c = 0; c < 3; ++c) {
                const int d = std::abs(int(a[i + c]) - int(b[i + c]));
                largest = std::max(largest, d);
                absSum += d;
                sqSum += double(d) * d;
                if (!diff.empty()) diff[(static_cast<size_t>(y) * rw + x) * 3 + c] = static_cast<unsigned char>(std::min(255, d * 4));
            }
            if (largest > threshold) ++differing;
        }
    }
    const double mean = absSum / (pixels * 3.0);
    const double mse = sqSum / (pixels * 3.0);
    const double psnr = mse > 0.0 ? 10.0 * std::log10(255.0 * 255.0 / mse) : 99.0;
    const double differingPercent = 100.0 * differing / pixels;
    std::printf("mean %.3f  psnr %.2f dB  differing %.3f%% (over %d)  region %d %d %d %d\n", mean, psnr, differingPercent,
                threshold, rx, ry, rw, rh);
    if (!diff.empty()) stbi_write_png(diffPath.c_str(), rw, rh, 3, diff.data(), rw * 3);
    stbi_image_free(a);
    stbi_image_free(b);
    const bool failed = (maxDiffering >= 0.0 && differingPercent > maxDiffering) || (minPsnr >= 0.0 && psnr < minPsnr);
    return failed ? 1 : 0;
}

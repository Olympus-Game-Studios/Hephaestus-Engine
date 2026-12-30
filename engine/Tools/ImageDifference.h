#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace Hephaestus {

struct ImageDifference {
    double meanAbsolute = 0.0;
    double psnr = 99.0;
    double differingPercent = 0.0;
    int largestChannelDifference = 0;
    std::vector<uint8_t> amplified;
};

inline ImageDifference CompareImages(const uint8_t* a, const uint8_t* b, int width, int channels,
                                     int rx, int ry, int rw, int rh, int threshold, bool keepAmplified)
{
    ImageDifference result;
    const size_t pixels = static_cast<size_t>(rw) * rh;
    if (pixels == 0) return result;
    double absSum = 0.0, sqSum = 0.0;
    size_t differing = 0;
    if (keepAmplified) result.amplified.resize(pixels * 3);
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            const size_t i = (static_cast<size_t>(ry + y) * width + (rx + x)) * channels;
            int largest = 0;
            for (int c = 0; c < 3; ++c) {
                const int d = std::abs(int(a[i + c]) - int(b[i + c]));
                largest = std::max(largest, d);
                absSum += d;
                sqSum += double(d) * d;
                if (keepAmplified) {
                    result.amplified[(static_cast<size_t>(y) * rw + x) * 3 + c] = static_cast<uint8_t>(std::min(255, d * 4));
                }
            }
            result.largestChannelDifference = std::max(result.largestChannelDifference, largest);
            if (largest > threshold) ++differing;
        }
    }
    result.meanAbsolute = absSum / (pixels * 3.0);
    const double mse = sqSum / (pixels * 3.0);
    result.psnr = mse > 0.0 ? 10.0 * std::log10(255.0 * 255.0 / mse) : 99.0;
    result.differingPercent = 100.0 * differing / pixels;
    return result;
}

} // namespace Hephaestus

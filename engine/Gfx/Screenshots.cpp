#include "Screenshots.h"

#include <algorithm>
#include <filesystem>
#include <vector>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../extern/glfw/deps/stb_image_write.h"

namespace Hephaestus {

ScreenshotRequests& ScreenshotRequests::Instance() {
    static ScreenshotRequests instance;
    return instance;
}

void ScreenshotRequests::Request(const ScreenshotRequest& request) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Requests.push_back(request);
}

bool ScreenshotRequests::Take(ScreenshotRequest& out) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_Requests.empty()) return false;
    out = m_Requests.front();
    m_Requests.pop_front();
    return true;
}

void ScreenshotRequests::Return(const ScreenshotRequest& request) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Requests.push_front(request);
}

bool ScreenshotRequests::Empty()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Requests.empty();
}

void ScreenshotRequests::Clear() {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Requests.clear();
}

bool WriteScaledPng(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t maxWidth, const std::string& path,
                    std::string& error, bool keepAlpha) {
    if (!rgba || width == 0 || height == 0) {
        error = "no pixels";
        return false;
    }
    const uint32_t outW = maxWidth > 0 && width > maxWidth ? maxWidth : width;
    const uint32_t outH = std::max<uint32_t>(1, static_cast<uint32_t>(static_cast<uint64_t>(height) * outW / width));
    std::vector<uint8_t> out(static_cast<size_t>(outW) * outH * 4);
    for (uint32_t y = 0; y < outH; ++y) {
        const uint32_t y0 = static_cast<uint32_t>(static_cast<uint64_t>(y) * height / outH);
        const uint32_t y1 = std::max(y0 + 1, static_cast<uint32_t>(static_cast<uint64_t>(y + 1) * height / outH));
        for (uint32_t x = 0; x < outW; ++x) {
            const uint32_t x0 = static_cast<uint32_t>(static_cast<uint64_t>(x) * width / outW);
            const uint32_t x1 = std::max(x0 + 1, static_cast<uint32_t>(static_cast<uint64_t>(x + 1) * width / outW));
            uint64_t sum[4] = {0, 0, 0, 0};
            for (uint32_t sy = y0; sy < y1; ++sy) {
                for (uint32_t sx = x0; sx < x1; ++sx) {
                    const uint8_t* p = rgba + (static_cast<size_t>(sy) * width + sx) * 4;
                    for (int c = 0; c < 4; ++c) sum[c] += p[c];
                }
            }
            const uint64_t count = static_cast<uint64_t>(x1 - x0) * (y1 - y0);
            uint8_t* o = out.data() + (static_cast<size_t>(y) * outW + x) * 4;
            for (int c = 0; c < 3; ++c) o[c] = static_cast<uint8_t>(sum[c] / count);
            o[3] = keepAlpha ? static_cast<uint8_t>(sum[3] / count) : 255;
        }
    }
    std::error_code ec;
    const std::filesystem::path file = std::filesystem::u8path(path);
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    if (!stbi_write_png(file.string().c_str(), static_cast<int>(outW), static_cast<int>(outH), 4, out.data(),
                        static_cast<int>(outW * 4))) {
        error = "could not write " + path;
        return false;
    }
    return true;
}

} // namespace Hephaestus

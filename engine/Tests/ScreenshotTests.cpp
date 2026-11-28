#include "Gfx/Screenshots.h"

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

namespace {

bool Check(bool condition, const std::string& message) {
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    return condition;
}

} // namespace

int main() {
    using Hephaestus::ScreenshotRequest;
    using Hephaestus::ScreenshotRequests;
    bool ok = true;
    ScreenshotRequests& requests = ScreenshotRequests::Instance();
    requests.Clear();
    requests.Request({"a.png", 320});
    requests.Request({"b.png", 0});
    ScreenshotRequest taken;
    ok &= Check(requests.Take(taken) && taken.path == "a.png" && taken.maxWidth == 320, "requests come out oldest first");
    requests.Return(taken);
    ok &= Check(requests.Take(taken) && taken.path == "a.png", "a request put back comes out first again");
    ok &= Check(requests.Take(taken) && taken.path == "b.png" && !requests.Take(taken), "then the next, then none");

    // A 4x2 image, left half red and right half blue, scaled to 2 across: each half averages to its colour.
    std::vector<uint8_t> pixels;
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 4; ++x) {
            const bool left = x < 2;
            pixels.insert(pixels.end(), {static_cast<uint8_t>(left ? 200 : 0), 0, static_cast<uint8_t>(left ? 0 : 100), 7});
        }
    }
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "hephaestus_screenshot_test";
    std::filesystem::remove_all(folder);
    const std::string path = (folder / "sub" / "shot.png").string();
    std::string error;
    ok &= Check(Hephaestus::WriteScaledPng(pixels.data(), 4, 2, 2, path, error), "a frame is written, its folder made");
    int w = 0, h = 0, n = 0;
    unsigned char* read = stbi_load(path.c_str(), &w, &h, &n, 4);
    ok &= Check(read && w == 2 && h == 1, "scaled down to the width asked for, keeping its shape");
    ok &= Check(read && read[0] == 200 && read[2] == 0 && read[4] == 0 && read[6] == 100 && read[3] == 255,
                "each output pixel averages its block, and is opaque");
    stbi_image_free(read);
    ok &= Check(!Hephaestus::WriteScaledPng(nullptr, 0, 0, 0, path, error), "no pixels is refused");
    std::filesystem::remove_all(folder);
    std::cout << (ok ? "[PASS] ScreenshotTests\n" : "[FAIL] ScreenshotTests\n");
    return ok ? 0 : 1;
}

// VideoPlayer lifetime: repeated playback, stopping mid-video (a skip), destroying a player right after Stop,
// players replacing each other quickly, and exiting with a teardown still running. Windows only (Media Foundation).
#include "Audio/VideoPlayer.h"
#include "UI/HephaestusUI/UIDynamicImages.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#endif

using namespace Hephaestus;
namespace HUI = Hephaestus::HephaestusUI;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

#ifdef _WIN32
// A short H.264 MP4 (64x64, 30 fps) written with Media Foundation, so the test needs no fixture file.
bool WriteTestVideo(const std::filesystem::path& path, int frames) {
    using Microsoft::WRL::ComPtr;
    constexpr UINT32 kSize = 64, kFps = 30;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) || FAILED(MFStartup(MF_VERSION))) return false;
    bool ok = false;
    {
        ComPtr<IMFSinkWriter> writer;
        ComPtr<IMFMediaType> out, in;
        DWORD stream = 0;
        if (SUCCEEDED(MFCreateSinkWriterFromURL(path.wstring().c_str(), nullptr, nullptr, &writer)) &&
            SUCCEEDED(MFCreateMediaType(&out)) && SUCCEEDED(MFCreateMediaType(&in))) {
            out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
            out->SetUINT32(MF_MT_AVG_BITRATE, 200000);
            out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            MFSetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, kSize, kSize);
            MFSetAttributeRatio(out.Get(), MF_MT_FRAME_RATE, kFps, 1);
            MFSetAttributeRatio(out.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, kSize, kSize);
            MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, kFps, 1);
            MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            if (SUCCEEDED(writer->AddStream(out.Get(), &stream)) &&
                SUCCEEDED(writer->SetInputMediaType(stream, in.Get(), nullptr)) && SUCCEEDED(writer->BeginWriting())) {
                ok = true;
                const LONGLONG duration = 10'000'000 / kFps;
                for (int f = 0; f < frames && ok; ++f) {
                    ComPtr<IMFMediaBuffer> buffer;
                    ComPtr<IMFSample> sample;
                    BYTE* data = nullptr;
                    ok = SUCCEEDED(MFCreateMemoryBuffer(kSize * kSize * 4, &buffer)) && SUCCEEDED(buffer->Lock(&data, nullptr, nullptr));
                    if (!ok) break;
                    for (UINT32 i = 0; i < kSize * kSize; ++i) { // a colour that changes each frame
                        data[i * 4 + 0] = static_cast<BYTE>(f * 8);
                        data[i * 4 + 1] = static_cast<BYTE>(255 - f * 8);
                        data[i * 4 + 2] = static_cast<BYTE>(i);
                        data[i * 4 + 3] = 255;
                    }
                    buffer->Unlock();
                    buffer->SetCurrentLength(kSize * kSize * 4);
                    ok = SUCCEEDED(MFCreateSample(&sample)) && SUCCEEDED(sample->AddBuffer(buffer.Get())) &&
                         SUCCEEDED(sample->SetSampleTime(f * duration)) && SUCCEEDED(sample->SetSampleDuration(duration)) &&
                         SUCCEEDED(writer->WriteSample(stream, sample.Get()));
                }
                ok = ok && SUCCEEDED(writer->Finalize());
            }
        }
    }
    MFShutdown();
    CoUninitialize();
    return ok;
}

// Updates until the player shows a real frame (not the 1x1 placeholder) or gives up after `seconds`.
bool PlayUntilFrame(VideoPlayer& player, const std::string& imageId, double seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    HUI::UIDynamicImages::Image image;
    while (std::chrono::steady_clock::now() < end) {
        player.Update();
        if (HUI::UIDynamicImages::Instance().CopyIfNewer(imageId, 0, image) && image.width == 64) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}
#endif

} // namespace

int main() {
#ifndef _WIN32
    std::cout << "VideoPlayerTests skipped: no video backend on this platform\n";
    return 0;
#else
    bool pass = true;
    const std::filesystem::path video = std::filesystem::temp_directory_path() / "hephaestus_videoplayer_test.mp4";
    if (!WriteTestVideo(video, 30)) {
        // No H.264 encoder (some Windows N editions): nothing to play, so nothing to test here.
        std::cout << "VideoPlayerTests skipped: Media Foundation could not write a test video\n";
        return 0;
    }
    const std::string id = "test:video";
    std::string error;

    // Repeated playback to the end through one player.
    VideoPlayer player;
    for (int run = 0; run < 3; ++run) {
        pass &= Check(player.Open(video.string(), id, 0.0f, error), "a video opens again after it ended");
        pass &= Check(PlayUntilFrame(player, id, 5.0), "the video shows a frame each time it plays");
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (player.Update() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        pass &= Check(!player.IsPlaying(), "the video reaches its end");
        player.Stop();
        pass &= Check(HUI::UIDynamicImages::Instance().Version(id) == 0, "stopping removes the video's image");
    }

    // A skip: stop mid-video, then destroy the player straight away and open a new one at once.
    for (int run = 0; run < 5; ++run) {
        auto skipped = std::make_unique<VideoPlayer>();
        pass &= Check(skipped->Open(video.string(), id, 0.0f, error), "a video opens for a skip");
        pass &= Check(PlayUntilFrame(*skipped, id, 5.0), "the skipped video showed a frame first");
        skipped->Stop();
        skipped.reset();
    }

    // Players replacing each other without waiting (a new cutscene over the last one's teardown).
    std::vector<std::unique_ptr<VideoPlayer>> chain;
    for (int run = 0; run < 4; ++run) {
        chain.push_back(std::make_unique<VideoPlayer>());
        pass &= Check(chain.back()->Open(video.string(), id + std::to_string(run), 0.0f, error),
                      "a new player opens while earlier ones are being released");
    }
    chain.clear();  // destructors Stop: the last teardown is still running when main returns

    std::error_code ec;
    std::filesystem::remove(video, ec);
    std::cout << (pass ? "VideoPlayerTests passed\n" : "VideoPlayerTests FAILED\n");
    return pass ? 0 : 1;
#endif
}

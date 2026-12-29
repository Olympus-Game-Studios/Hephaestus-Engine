#pragma once

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

namespace Hephaestus {

/// A picture of the next finished frame, as game code asks for one (a save game's thumbnail): written as a PNG at
/// `path`, scaled down to at most `maxWidth` pixels across (0 keeps its size).
struct ScreenshotRequest {
    std::string path;
    uint32_t maxWidth = 0;
};

/// The screenshots asked for, oldest first. Every frame renderer takes them one at a time, so an editor's Play window
/// and a packaged game both write them.
class ScreenshotRequests {
public:
    static ScreenshotRequests& Instance();

    void Request(const ScreenshotRequest& request);
    /// The oldest request, taken off the queue; false when there is none.
    bool Take(ScreenshotRequest& out);
    /// Puts a request back at the front (its frame could not be read yet).
    void Return(const ScreenshotRequest& request);
    bool Empty();
    void Clear();

private:
    std::mutex m_Mutex;
    std::deque<ScreenshotRequest> m_Requests;
};

/// Writes `width` x `height` RGBA pixels as a PNG at `path`, box-filtered down to at most `maxWidth` across (keeping
/// the shape; 0 keeps the size), opaque unless `keepAlpha`. Creates the folder. False with a message in `error`.
bool WriteScaledPng(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t maxWidth, const std::string& path,
                    std::string& error, bool keepAlpha = false);

} // namespace Hephaestus

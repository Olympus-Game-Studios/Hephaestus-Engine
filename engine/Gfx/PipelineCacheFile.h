#pragma once

// The saved Vulkan pipeline cache as a file: which one an application uses, when it is trusted, and how it stays small.
// The driver's data is opaque: it is kept whole or not at all, never edited or cut.

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Hephaestus {

/// What saved data must have been made by. The driver changes uuid whenever its data stops being compatible.
struct PipelineCacheDevice {
    uint32_t vendor = 0;
    uint32_t device = 0;
    std::array<uint8_t, 16> uuid{};
};

struct PipelineCacheData {
    std::vector<char> data; ///< empty: start with an empty cache
    std::string reason;     ///< why it is empty
    uint64_t size = 0;      ///< of data, kept with the hash when the caller has let go of data
    uint64_t hash = 0;
};

inline constexpr uint64_t kDefaultPipelineCacheBudget = 64ull << 20;

/// One file per GPU and application, so a project does not load what every other project ever compiled.
std::filesystem::path PipelineCacheFileName(const PipelineCacheDevice& device, const std::filesystem::path& application);

/// The file's data when it is intact, from this device and driver, and within budget (bytes). Data only ever grows, with
/// pipelines nothing uses any more, so a file over budget is not loaded: that run starts empty and saves what it used.
/// Unless such a run made it: then the application needs that much.
PipelineCacheData ReadPipelineCacheFile(const std::filesystem::path& path, const PipelineCacheDevice& device, uint64_t budget);

/// Writes data for a run that began with loaded (size 0: none). Nothing is written when nothing was added; the file
/// is only marked as used. A crash while writing leaves the old file. False with an error when it could not be written.
bool WritePipelineCacheFile(const std::filesystem::path& path, const std::vector<char>& data, const PipelineCacheData& loaded,
                            std::string& error);

/// Deletes pipeline caches in directory that no run has used for maxAge, and what interrupted writes left behind. Returns
/// how many.
size_t RemoveStalePipelineCaches(const std::filesystem::path& directory, std::chrono::hours maxAge);

} // namespace Hephaestus

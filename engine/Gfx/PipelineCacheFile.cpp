#include "PipelineCacheFile.h"

#include <chrono>
#include <cstring>
#include <fstream>
#include <random>
#include <utility>

namespace Hephaestus {

namespace {

// The file: this header, then the driver's data.
struct FileHeader {
    char magic[8] = {'H', 'P', 'C', 'A', 'C', 'H', 'E', '2'};
    uint64_t size = 0;
    uint64_t hash = 0;
    uint64_t fresh = 0; // 1: made by one run that started empty, so it holds only what that run used
};

// VkPipelineCacheHeaderVersionOne, which starts the driver's data.
struct DriverHeader {
    uint32_t size;
    uint32_t version;
    uint32_t vendor;
    uint32_t device;
    uint8_t uuid[16];
};
static_assert(sizeof(DriverHeader) == 32);

uint64_t Hash(const std::vector<char>& data)
{
    uint64_t hash = 1469598103934665603ull; // FNV-1a over 8 bytes at a time: the files are megabytes
    size_t i = 0;
    for (; i + 8 <= data.size(); i += 8) {
        uint64_t word;
        std::memcpy(&word, data.data() + i, sizeof(word));
        hash = (hash ^ word) * 1099511628211ull;
        hash ^= hash >> 32;
    }
    for (; i < data.size(); ++i) hash = (hash ^ static_cast<unsigned char>(data[i])) * 1099511628211ull;
    return hash;
}

} // namespace

std::filesystem::path PipelineCacheFileName(const PipelineCacheDevice& device, const std::filesystem::path& application)
{
    std::filesystem::path name = "vk-" + std::to_string(device.vendor) + "-" + std::to_string(device.device) + "-";
    name += application;
    name += ".bin";
    return name;
}

PipelineCacheData ReadPipelineCacheFile(const std::filesystem::path& path, const PipelineCacheDevice& device, uint64_t budget)
{
    const auto empty = [](std::string reason) { return PipelineCacheData{{}, std::move(reason)}; };
    std::ifstream in(path, std::ios::binary);
    if (!in) return empty("no cache file");
    std::error_code ec;
    const uint64_t bytes = std::filesystem::file_size(path, ec);
    const FileHeader expected;
    FileHeader header;
    in.read(reinterpret_cast<char*>(&header), sizeof(header));
    if (!in || std::memcmp(header.magic, expected.magic, sizeof(header.magic)) != 0) return empty("unrecognised cache file");
    if (ec || header.size != bytes - sizeof(header)) return empty("cache file is truncated or corrupt");
    if (header.size > budget && header.fresh == 0) return empty("cache file outgrew its budget");
    PipelineCacheData cache;
    cache.data.resize(static_cast<size_t>(header.size));
    in.read(cache.data.data(), static_cast<std::streamsize>(cache.data.size()));
    cache.size = cache.data.size();
    cache.hash = Hash(cache.data);
    if (!in || cache.hash != header.hash) return empty("cache file is truncated or corrupt");
    DriverHeader driver{};
    if (cache.data.size() < sizeof(driver)) return empty("cache data is too small");
    std::memcpy(&driver, cache.data.data(), sizeof(driver));
    if (driver.size < sizeof(driver) || driver.version != 1 || driver.vendor != device.vendor ||
        driver.device != device.device || std::memcmp(driver.uuid, device.uuid.data(), device.uuid.size()) != 0) {
        return empty("cache was written by a different device or driver");
    }
    return cache;
}

bool WritePipelineCacheFile(const std::filesystem::path& path, const std::vector<char>& data, const PipelineCacheData& loaded,
                            std::string& error)
{
    std::error_code ec;
    FileHeader header;
    header.size = data.size();
    header.hash = Hash(data);
    header.fresh = loaded.size == 0 ? 1 : 0;
    if (loaded.size != 0 && loaded.size == header.size && loaded.hash == header.hash) {
        std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);
        return true;
    }
    std::filesystem::create_directories(path.parent_path(), ec);
    // Written beside the target and renamed. The name is this process's own: an editor and a game may close together.
    std::filesystem::path temp = path;
    temp += "." + std::to_string(std::random_device{}()) + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(&header), sizeof(header));
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.close();
        if (!out) {
            error = "could not write " + temp.string();
            std::filesystem::remove(temp, ec);
            return false;
        }
    }
    std::filesystem::rename(temp, path, ec);
    if (!ec) return true;
    error = "could not replace " + path.string() + ": " + ec.message();
    std::filesystem::remove(temp, ec);
    return false;
}

size_t RemoveStalePipelineCaches(const std::filesystem::path& directory, std::chrono::hours maxAge)
{
    std::error_code ec;
    size_t removed = 0;
    const auto now = std::filesystem::file_time_type::clock::now();
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        const std::u8string name = it->path().filename().u8string();
        const std::filesystem::path extension = it->path().extension();
        std::error_code ignored;
        if (!it->is_regular_file(ignored) || !name.starts_with(u8"vk-")) continue;
        const auto age = now - it->last_write_time(ignored);
        if (ignored) continue;
        const bool stale = (extension == ".bin" && age > maxAge) || (extension == ".tmp" && age > std::chrono::hours(1));
        if (stale && std::filesystem::remove(it->path(), ignored)) ++removed;
    }
    return removed;
}

} // namespace Hephaestus

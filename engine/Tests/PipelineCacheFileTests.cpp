#include "Gfx/PipelineCacheFile.h"

#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>

using namespace Hephaestus;
namespace fs = std::filesystem;

namespace {

int failures = 0;

void Check(bool condition, const char* message)
{
    if (condition) return;
    std::cerr << "[FAIL] " << message << '\n';
    ++failures;
}

PipelineCacheDevice Device() { return {4318, 9860, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}}; }

// Driver data: the header every driver starts with, then bytes only the driver understands.
std::vector<char> DriverData(const PipelineCacheDevice& device, size_t extra)
{
    std::vector<char> data(32 + extra);
    const uint32_t head[4] = {32, 1, device.vendor, device.device};
    std::memcpy(data.data(), head, sizeof(head));
    std::memcpy(data.data() + 16, device.uuid.data(), 16);
    for (size_t i = 32; i < data.size(); ++i) data[i] = static_cast<char>(i * 31 + i / 251);
    return data;
}

size_t Files(const fs::path& directory)
{
    size_t count = 0;
    for ([[maybe_unused]] const auto& entry : fs::directory_iterator(directory)) ++count;
    return count;
}

} // namespace

int main()
{
    const fs::path directory = fs::temp_directory_path() / "HephaestusPipelineCacheFileTests";
    fs::remove_all(directory);
    const PipelineCacheDevice device = Device();
    const fs::path path = directory / PipelineCacheFileName(device, "Game");
    constexpr uint64_t kBudget = 1000;
    std::string error;

    Check(path != directory / PipelineCacheFileName(device, "Other"), "each application has its own file");
    Check(ReadPipelineCacheFile(path, device, kBudget).data.empty(), "a missing file starts empty");

    const std::vector<char> first = DriverData(device, 500);
    Check(WritePipelineCacheFile(path, first, {}, error) && Files(directory) == 1, "it is written, with nothing left beside it");
    const PipelineCacheData loaded = ReadPipelineCacheFile(path, device, kBudget);
    Check(loaded.data == first, "what was written is read back");

    // Nothing new: not written again, but marked as used.
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(24 * 200);
    const uintmax_t size = fs::file_size(path);
    { std::ofstream(path, std::ios::app | std::ios::binary) << 'x'; } // a rewrite would undo this
    fs::last_write_time(path, old);
    Check(WritePipelineCacheFile(path, first, loaded, error) && fs::file_size(path) == size + 1 && fs::last_write_time(path) > old,
          "unchanged data is not written again");

    // Damage of every kind starts empty.
    Check(ReadPipelineCacheFile(path, device, kBudget).data.empty(), "a file of the wrong size is refused");
    fs::resize_file(path, size - 7);
    Check(ReadPipelineCacheFile(path, device, kBudget).data.empty(), "a truncated file is refused");
    WritePipelineCacheFile(path, first, {}, error);
    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp(300);
        file.put('!');
    }
    Check(ReadPipelineCacheFile(path, device, kBudget).data.empty(), "changed bytes are refused");
    { std::ofstream(path, std::ios::binary | std::ios::trunc) << "HPCACHE1 something older"; }
    Check(ReadPipelineCacheFile(path, device, kBudget).data.empty(), "another format is refused");
    Check(WritePipelineCacheFile(path, first, {}, error) && ReadPipelineCacheFile(path, device, kBudget).data == first,
          "and replaced by the next save");

    PipelineCacheDevice other = device;
    other.uuid[3] ^= 1;
    Check(ReadPipelineCacheFile(path, other, kBudget).data.empty(), "another driver's data is refused");
    other = device;
    other.device = 1;
    Check(ReadPipelineCacheFile(path, other, kBudget).data.empty(), "another GPU's data is refused");

    // Grown past its budget over several runs: the next run starts again. A single run that needs more keeps it.
    const std::vector<char> large = DriverData(device, 5000);
    WritePipelineCacheFile(path, large, loaded, error);
    Check(ReadPipelineCacheFile(path, device, kBudget).data.empty(), "a file that outgrew its budget is not loaded");
    WritePipelineCacheFile(path, large, {}, error);
    Check(ReadPipelineCacheFile(path, device, kBudget).data == large, "one run's own pipelines are, whatever their size");

    // Only caches nobody uses go.
    const fs::path unused = directory / PipelineCacheFileName(device, "Uninstalled"), foreign = directory / "notes.bin";
    WritePipelineCacheFile(unused, first, {}, error);
    { std::ofstream(foreign) << 'x'; }
    const fs::path interrupted = directory / "vk-1-1-Game.bin.7.tmp";
    { std::ofstream(interrupted) << 'x'; }
    for (const fs::path& file : {unused, foreign, interrupted}) fs::last_write_time(file, old);
    Check(RemoveStalePipelineCaches(directory, std::chrono::hours(24 * 90)) == 2 && fs::exists(path) && fs::exists(foreign) &&
              !fs::exists(unused) && !fs::exists(interrupted),
          "unused caches and interrupted writes are removed, nothing else");
    Check(RemoveStalePipelineCaches(directory / "missing", std::chrono::hours(1)) == 0, "a missing folder is fine");

    fs::remove_all(directory);
    std::cout << (failures == 0 ? "PipelineCacheFileTests passed\n" : "PipelineCacheFileTests FAILED\n");
    return failures == 0 ? 0 : 1;
}

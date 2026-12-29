#include "Core/AppPaths.h"
#include "Gfx/ShaderBinaries.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <regex>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

bool Expect(bool condition, const std::string& message)
{
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

void WriteFile(const fs::path& path, const std::string& contents)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << contents;
}

std::vector<char> ReadFile(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(in), {});
}

bool LayoutsResolve(const fs::path& scratch)
{
    using Hephaestus::RuntimeResourceRootFor;
    bool ok = true;

    const fs::path app = scratch / "app";
    WriteFile(app / "shaders" / "a.vert.spv", "x");
    WriteFile(scratch / "shaders" / "a.vert.spv", "y");
    ok &= Expect(RuntimeResourceRootFor(app) == app, "an executable's own shaders folder is not preferred");

    const fs::path runtime = scratch / "runtime";
    WriteFile(runtime / "shaders" / "a.vert.spv", "x");
    fs::create_directories(runtime / "tests");
    ok &= Expect(RuntimeResourceRootFor(runtime / "tests") == runtime,
                 "an executable one folder below its runtime root does not find the runtime's shaders");

    const fs::path sourcesOnly = scratch / "sources" / "bin";
    WriteFile(sourcesOnly / "shaders" / "a.vert", "glsl");
    ok &= Expect(RuntimeResourceRootFor(sourcesOnly).empty(), "a folder without SPIR-V is taken as a shaders folder");

    ok &= Expect(RuntimeResourceRootFor({}).empty(), "an unknown executable folder resolves to a shaders folder");
    return ok;
}

bool IgnoresWorkingDirectory(const fs::path& scratch)
{
    const fs::path expected = Hephaestus::RuntimeResourceRootFor(Hephaestus::ExecutableDirectory()) / "shaders";
    if (!Expect(fs::is_directory(expected), "no compiled shaders beside the test executable; build the Shaders target")) {
        return false;
    }
    const fs::path decoy = scratch / "decoy";
    std::error_code ec;
    for (const fs::path& folder : {decoy / "shaders", decoy / "build" / "Release" / "shaders",
                                   decoy / "build" / "Debug" / "shaders"}) {
        for (const auto& entry : fs::directory_iterator(expected, ec)) {
            if (entry.path().extension() == ".spv") WriteFile(folder / entry.path().filename(), "stale");
        }
    }
    const fs::path previous = fs::current_path();
    fs::current_path(decoy);
    const fs::path resolved = Hephaestus::ShaderDirectory();
    const std::vector<char> loaded = Hephaestus::ReadShaderBinary("shadowmap.vert.spv");
    fs::current_path(previous);

    bool ok = Expect(fs::equivalent(resolved, expected, ec),
                     "ShaderDirectory() is " + resolved.string() + ", expected " + expected.string());
    ok &= Expect(loaded == ReadFile(expected / "shadowmap.vert.spv"),
                 "ReadShaderBinary did not return the build's shadowmap.vert.spv");
    uint32_t magic = 0;
    if (loaded.size() >= sizeof(magic)) std::memcpy(&magic, loaded.data(), sizeof(magic));
    ok &= Expect(magic == 0x07230203u, "the loaded shader is not SPIR-V");
    ok &= Expect(Hephaestus::ReadShaderBinary("no_such_shader.spv").empty(), "a missing shader returned data");
    return ok;
}

bool NoWorkingDirectoryShaderPaths(const fs::path& repoRoot)
{
    const std::regex relativePath(
        R"re("(\.\./)?(build/(Release|Debug)/)?(shaders|editor)/[A-Za-z0-9_/]*("\s*\+|\.spv"))re");
    bool ok = true;
    int scanned = 0;
    for (const fs::path& top : {repoRoot / "engine", repoRoot / "Plugins", repoRoot / "editor"}) {
        if (!fs::exists(top)) continue;
        for (const auto& entry : fs::recursive_directory_iterator(top)) {
            const fs::path& path = entry.path();
            if (!entry.is_regular_file() || (path.extension() != ".cpp" && path.extension() != ".h")) continue;
            if (path.parent_path().filename() == "Tests") continue;
            ++scanned;
            std::ifstream in(path);
            std::string line;
            for (int number = 1; std::getline(in, line); ++number) {
                if (std::regex_search(line, relativePath)) {
                    ok = Expect(false, path.string() + ":" + std::to_string(number) +
                                           " resolves shaders against the working directory: " + line);
                }
            }
        }
    }
    return Expect(scanned > 0, "no engine sources were scanned under " + repoRoot.string()) && ok;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: ShaderResolutionTests <repoRoot>\n";
        return 2;
    }
    const fs::path scratch = fs::temp_directory_path() / "hephaestus_shader_resolution";
    std::error_code ec;
    fs::remove_all(scratch, ec);
    bool ok = LayoutsResolve(scratch);
    ok &= IgnoresWorkingDirectory(scratch);
    ok &= NoWorkingDirectoryShaderPaths(fs::absolute(argv[1]));
    fs::remove_all(scratch, ec);
    if (!ok) return 1;
    std::cout << "ShaderResolutionTests passed\n";
    return 0;
}

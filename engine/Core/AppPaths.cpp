#include "AppPaths.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>

namespace Hephaestus {

namespace {
std::filesystem::path& UserDataRootOverride()
{
    static std::filesystem::path root;
    return root;
}
} // namespace

void SetUserDataRootOverride(const std::filesystem::path& root)
{
    UserDataRootOverride() = root;
}

std::filesystem::path ExecutableDirectory()
{
    return ExecutablePath().parent_path();
}

std::filesystem::path ExecutablePath()
{
#ifdef _WIN32
    std::wstring buffer(MAX_PATH, L'\0');
    while (true) {
        DWORD result = GetModuleFileNameW(nullptr, buffer.data(),
                                          static_cast<DWORD>(buffer.size()));
        if (result == 0) {
            return {};
        }
        if (result < buffer.size() - 1) {
            buffer.resize(result);
            return std::filesystem::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
        if (buffer.size() > 32768) {
            return {};
        }
    }
#elif defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof(buffer);
    if (_NSGetExecutablePath(buffer, &size) == 0) {
        std::error_code ec;
        auto exePath = std::filesystem::canonical(buffer, ec);
        if (!ec) {
            return exePath;
        }
    }
    return {};
#else
    std::error_code ec;
    auto exePath = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) {
        return exePath;
    }
    return {};
#endif
}

std::filesystem::path RuntimeResourceRootFor(const std::filesystem::path& executableDirectory)
{
    if (executableDirectory.empty()) return {};
    for (const std::filesystem::path& root : {ResourceRootFor(executableDirectory), executableDirectory.parent_path()}) {
        std::error_code ec;
        for (std::filesystem::directory_iterator it(root / "shaders", ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().extension() == ".spv") return root;
        }
    }
    return {};
}

std::filesystem::path RuntimeResourceRoot()
{
    static const std::filesystem::path root = RuntimeResourceRootFor(ExecutableDirectory());
    return root;
}

std::filesystem::path LocalAppDataFor(const std::filesystem::path& appName)
{
    if (!UserDataRootOverride().empty()) {
        return UserDataRootOverride() / appName;
    }
#ifdef _WIN32
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    wchar_t* localAppData = nullptr;
    std::filesystem::path root;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData))) {
        root = std::filesystem::path(localAppData) / appName;
    }
    CoTaskMemFree(localAppData);
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
    return root;
#else
    (void)appName;
    return {};
#endif
}

std::filesystem::path UserDataFor(const std::filesystem::path& appName)
{
    if (!UserDataRootOverride().empty()) {
        return UserDataRootOverride() / appName;
    }
#ifdef _WIN32
    return LocalAppDataFor(appName);
#elif defined(__APPLE__)
    const char* home = std::getenv("HOME");
    return home ? std::filesystem::path(home) / "Library" / "Application Support" / appName : std::filesystem::path{};
#else
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data) {
        return std::filesystem::path(data) / appName;
    }
    const char* home = std::getenv("HOME");
    return home ? std::filesystem::path(home) / ".local" / "share" / appName : std::filesystem::path{};
#endif
}

bool IsolateUserData(std::string& error)
{
    const char* named = std::getenv("HEPHAESTUS_USER_DATA_ROOT");
    if (!named || !*named) {
        return true;
    }
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::weakly_canonical(std::filesystem::u8path(named), ec);
    const std::filesystem::path local = root / "AppData" / "Local";
    const std::filesystem::path roaming = root / "AppData" / "Roaming";
    for (const std::filesystem::path& folder : {local, roaming, root / "Documents"}) {
        if (!ec) std::filesystem::create_directories(folder, ec);
    }
    if (ec) {
        error = std::string("HEPHAESTUS_USER_DATA_ROOT cannot be used: ") + named + ": " + ec.message();
        return false;
    }
#ifdef _WIN32
    _wputenv_s(L"USERPROFILE", root.c_str());
    _wputenv_s(L"LOCALAPPDATA", local.c_str());
    _wputenv_s(L"APPDATA", roaming.c_str());
    HKEY scratch = nullptr;
    LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\HephaestusTest", 0, nullptr, 0, KEY_ALL_ACCESS, nullptr,
                                     &scratch, nullptr);
    if (status == ERROR_SUCCESS) {
        status = RegOverridePredefKey(HKEY_CURRENT_USER, scratch);
        RegCloseKey(scratch);
    }
    if (status != ERROR_SUCCESS) {
        error = "the registry could not be redirected for this test run (error " + std::to_string(status) + ")";
        return false;
    }
    // Windows resolves these through the redirected registry; anything else would be the user's own folder.
    for (const auto& [id, expected] : {std::pair(FOLDERID_LocalAppData, local), std::pair(FOLDERID_RoamingAppData, roaming)}) {
        wchar_t* found = nullptr;
        const HRESULT known = SHGetKnownFolderPath(id, 0, nullptr, &found);
        const bool moved = SUCCEEDED(known) && std::filesystem::equivalent(found, expected, ec);
        CoTaskMemFree(found);
        if (!moved) {
            error = "Windows still reports the user's own folder instead of " + expected.string();
            return false;
        }
    }
#elif defined(__APPLE__)
    error = "HEPHAESTUS_USER_DATA_ROOT is not supported on macOS: its preferences cannot be redirected";
    return false;
#else
    setenv("HOME", root.c_str(), 1);
    for (const char* name : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"}) {
        unsetenv(name);
    }
#endif
    SetUserDataRootOverride(local);
    return true;
}

} // namespace Hephaestus

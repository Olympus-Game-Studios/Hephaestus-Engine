/**
 * @file EngineLog.cpp
 * @brief File logger that captures startup diagnostics and console output.
 */

#include "EngineLog.h"
#include "AppConfig.h"
#include "AppPaths.h"
#include "ApplicationIdentity.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <streambuf>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace Hephaestus {
namespace {

class TeeStreambuf : public std::streambuf {
public:
    TeeStreambuf(std::streambuf* primary)
        : m_primary(primary)
    {
    }

protected:
    int overflow(int ch) override
    {
        if (ch == EOF) {
            return !EOF;
        }
        const char c = static_cast<char>(ch);
        if (m_primary && m_primary->sputc(c) == EOF) {
            return EOF;
        }
        EngineLog::AppendRaw(&c, 1);
        return ch;
    }

    std::streamsize xsputn(const char* s, std::streamsize n) override
    {
        if (n <= 0) {
            return 0;
        }
        if (m_primary) {
            m_primary->sputn(s, n);
        }
        EngineLog::AppendRaw(s, static_cast<std::size_t>(n));
        return n;
    }

    int sync() override
    {
        int result = 0;
        if (m_primary && m_primary->pubsync() != 0) {
            result = -1;
        }
        EngineLog::AppendRaw(nullptr, 0); // flush
        return result;
    }

private:
    std::streambuf* m_primary = nullptr;
};

std::string PathToUtf8(const std::filesystem::path& path)
{
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}


bool FileExists(const std::filesystem::path& path)
{
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

#ifdef _WIN32
std::string WideToUtf8(const wchar_t* text)
{
    if (!text || !*text) {
        return {};
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(bytes - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), bytes, nullptr, nullptr);
    return out;
}
#endif

} // namespace

namespace {

bool g_Initialized = false;
bool g_ShuttingDown = false;
std::ofstream g_File;
std::filesystem::path g_LogPath;
std::mutex g_Mutex;
std::string g_ApplicationName = "Hephaestus";
constexpr std::size_t kLogEntryCapacity = 2048;
std::deque<EngineLogEntry> g_LogEntries;
std::unordered_map<EngineLog::SubscriptionId, EngineLog::SubscriptionCallback> g_LogSubscribers;
std::uint64_t g_NextLogCursor = 1;
EngineLog::SubscriptionId g_NextSubscriptionId = 1;

std::streambuf* g_OldCout = nullptr;
std::streambuf* g_OldCerr = nullptr;
std::unique_ptr<TeeStreambuf> g_CoutTee;
std::unique_ptr<TeeStreambuf> g_CerrTee;

std::terminate_handler g_PreviousTerminate = nullptr;

#ifdef _WIN32
LPTOP_LEVEL_EXCEPTION_FILTER g_PreviousExceptionFilter = nullptr;
#endif

void FlushFileLocked()
{
    if (g_File.is_open()) {
        g_File.flush();
    }
}

void WriteToOriginalConsole(const std::string& line)
{
    std::streambuf* buf = g_OldCout ? g_OldCout : std::cout.rdbuf();
    if (!buf) {
        return;
    }
    buf->sputn(line.data(), static_cast<std::streamsize>(line.size()));
    buf->sputc('\n');
    buf->pubsync();
}

EngineLogEntry RecordEntryLocked(EngineLogLevel level, std::string_view message,
                                 std::string_view category, std::string timestamp)
{
    EngineLogEntry entry;
    entry.cursor = g_NextLogCursor++;
    entry.timestamp = std::move(timestamp);
    entry.level = level;
    entry.category.assign(category);
    entry.message.assign(message);
    g_LogEntries.push_back(entry);
    while (g_LogEntries.size() > kLogEntryCapacity) {
        g_LogEntries.pop_front();
    }
    return entry;
}

void NotifySubscribers(const EngineLogEntry& entry,
                       const std::vector<EngineLog::SubscriptionCallback>& callbacks)
{
    for (const auto& callback : callbacks) {
        try {
            callback(entry);
        } catch (...) {
            // Logging must remain safe when an observer fails.
        }
    }
}

#ifdef _WIN32
LONG WINAPI UnhandledExceptionFilter(EXCEPTION_POINTERS* info)
{
    DWORD code = info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0;
    void* address = info && info->ExceptionRecord
        ? info->ExceptionRecord->ExceptionAddress
        : nullptr;

    std::ostringstream oss;
    oss << "Unhandled SEH exception 0x" << std::hex << code
        << " at 0x" << reinterpret_cast<uintptr_t>(address);
    // The module and offset, so a crash can be found in that build's .pdb whatever the load address was.
    HMODULE module = nullptr;
    char moduleName[MAX_PATH] = {};
    if (address &&
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(address), &module) &&
        GetModuleFileNameA(module, moduleName, MAX_PATH)) {
        oss << " (" << std::filesystem::path(moduleName).filename().string() << "+0x"
            << (reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module)) << ")";
    }
#if defined(_M_X64)
    // The calls that led there, each as module+offset (look them up in that build's .pdb).
    if (info && info->ContextRecord) {
        CONTEXT context = *info->ContextRecord;
        for (int frame = 0; frame < 32 && context.Rip; ++frame) {
            HMODULE frameModule = nullptr;
            char frameName[MAX_PATH] = {};
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(context.Rip), &frameModule) &&
                GetModuleFileNameA(frameModule, frameName, MAX_PATH)) {
                oss << "\n    at " << std::filesystem::path(frameName).filename().string() << "+0x"
                    << (context.Rip - reinterpret_cast<DWORD64>(frameModule));
            } else {
                oss << "\n    at 0x" << context.Rip;
            }
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
            if (!function) { // a leaf function: its return address is on top of the stack
                context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);
                context.Rsp += 8;
                continue;
            }
            void* handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context, &handlerData, &establisher, nullptr);
        }
    }
#endif
    EngineLog::Fatal(oss.str());
    EngineLog::Shutdown();

    if (g_PreviousExceptionFilter) {
        return g_PreviousExceptionFilter(info);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

void TerminateHandler()
{
    EngineLog::Fatal("std::terminate() called (uncaught exception or abort during startup)");
    try {
        if (auto ex = std::current_exception()) {
            std::rethrow_exception(ex);
        }
    } catch (const std::exception& e) {
        EngineLog::Fatal(std::string("Uncaught std::exception: ") + e.what());
    } catch (...) {
        EngineLog::Fatal("Uncaught exception of unknown type");
    }
    EngineLog::Shutdown();
    if (g_PreviousTerminate) {
        g_PreviousTerminate();
    }
    std::_Exit(1);
}

} // namespace

bool EngineLog::Initialize(const char* applicationName, int argc, char** argv)
{
    std::string banner;
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_Initialized) {
            return true;
        }

        if (applicationName && *applicationName) {
            g_ApplicationName = applicationName;
        }

        std::filesystem::path exeDir = ExecutableDirectory();
        if (exeDir.empty()) {
            std::error_code ec;
            exeDir = std::filesystem::current_path(ec);
        }

        const ApplicationIdentity& identity = CurrentApplicationIdentity();
        const std::filesystem::path logRoot =
            identity.logDirectory.empty() ? LogRootFor(exeDir) : identity.logDirectory;
        std::error_code logDirError;
        std::filesystem::create_directories(logRoot, logDirError);
        g_LogPath = logRoot / identity.logFileName;
        g_File.open(g_LogPath, std::ios::out | std::ios::trunc);
        if (!g_File.is_open()) {
            std::cerr << "[EngineLog] Failed to open " << PathToUtf8(g_LogPath) << std::endl;
            return false;
        }

        g_OldCout = std::cout.rdbuf();
        g_OldCerr = std::cerr.rdbuf();
        g_CoutTee = std::make_unique<TeeStreambuf>(g_OldCout);
        g_CerrTee = std::make_unique<TeeStreambuf>(g_OldCerr);
        std::cout.rdbuf(g_CoutTee.get());
        std::cerr.rdbuf(g_CerrTee.get());
        std::cout << std::unitbuf;
        std::cerr << std::unitbuf;

        g_Initialized = true;
        g_ShuttingDown = false;

        banner =
            "========================================\n"
            "  " + g_ApplicationName + "\n"
            "  Log file: " + PathToUtf8(g_LogPath) + "\n"
            "========================================";
        g_File << banner << std::endl;
        FlushFileLocked();
        WriteToOriginalConsole(std::string("[EngineLog] Writing ") + PathToUtf8(g_LogPath));
    }

    InstallCrashHandlers();
    Write(EngineLogLevel::Info, "EngineLog initialized");
    LogEnvironment(argc, argv);
    return true;
}

void EngineLog::Shutdown()
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    if (!g_Initialized || g_ShuttingDown) {
        return;
    }
    g_ShuttingDown = true;

    if (g_File.is_open()) {
        g_File << "[" << Timestamp() << "] [INFO] EngineLog shutdown" << std::endl;
        g_File.flush();
        g_File.close();
    }

    if (g_OldCout) {
        std::cout.rdbuf(g_OldCout);
        g_OldCout = nullptr;
    }
    if (g_OldCerr) {
        std::cerr.rdbuf(g_OldCerr);
        g_OldCerr = nullptr;
    }

    g_CoutTee.reset();
    g_CerrTee.reset();

#ifdef _WIN32
    if (g_PreviousExceptionFilter) {
        SetUnhandledExceptionFilter(g_PreviousExceptionFilter);
        g_PreviousExceptionFilter = nullptr;
    }
#endif

    if (g_PreviousTerminate) {
        std::set_terminate(g_PreviousTerminate);
        g_PreviousTerminate = nullptr;
    }

    g_Initialized = false;
}

bool EngineLog::IsInitialized()
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    return g_Initialized;
}

std::string EngineLog::LogFilePath()
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    return PathToUtf8(g_LogPath);
}

void EngineLog::AppendRaw(const char* data, std::size_t size)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    if (!g_File.is_open() || g_ShuttingDown) {
        return;
    }
    if (data && size > 0) {
        g_File.write(data, static_cast<std::streamsize>(size));
    }
    g_File.flush();
}

void EngineLog::Write(EngineLogLevel level, std::string_view message,
                      std::string_view category)
{
    const std::string timestamp = Timestamp();
    std::ostringstream oss;
    oss << "[" << timestamp << "] [" << LevelToString(level) << "] ";
    if (!category.empty()) {
        oss << "[" << category << "] ";
    }
    oss << message;
    const std::string line = oss.str();
    EngineLogEntry entry;
    std::vector<SubscriptionCallback> callbacks;

    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        entry = RecordEntryLocked(level, message, category, timestamp);
        callbacks.reserve(g_LogSubscribers.size());
        for (const auto& [id, callback] : g_LogSubscribers) {
            (void)id;
            callbacks.push_back(callback);
        }
        if (g_File.is_open()) {
            g_File << line << std::endl;
            g_File.flush();
        }
    }

    WriteToOriginalConsole(line);
    NotifySubscribers(entry, callbacks);
}

void EngineLog::RecordOnly(EngineLogLevel level, std::string_view message,
                           std::string_view category)
{
    EngineLogEntry entry;
    std::vector<SubscriptionCallback> callbacks;
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        entry = RecordEntryLocked(level, message, category, Timestamp());
        callbacks.reserve(g_LogSubscribers.size());
        for (const auto& [id, callback] : g_LogSubscribers) {
            (void)id;
            callbacks.push_back(callback);
        }
    }
    NotifySubscribers(entry, callbacks);
}

EngineLogSnapshot EngineLog::Snapshot(std::uint64_t afterCursor, std::size_t limit)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    EngineLogSnapshot snapshot;
    snapshot.nextCursor = g_NextLogCursor - 1;
    if (limit == 0) return snapshot;
    snapshot.entries.reserve(std::min(limit, g_LogEntries.size()));
    for (const auto& entry : g_LogEntries) {
        if (entry.cursor <= afterCursor) continue;
        snapshot.entries.push_back(entry);
        if (snapshot.entries.size() == limit) break;
    }
    // Page from the last returned cursor so a limit does not skip the rest of the ring.
    if (!snapshot.entries.empty()) {
        snapshot.nextCursor = snapshot.entries.back().cursor;
    }
    return snapshot;
}

EngineLog::SubscriptionId EngineLog::Subscribe(SubscriptionCallback callback)
{
    if (!callback) return 0;
    std::lock_guard<std::mutex> lock(g_Mutex);
    const SubscriptionId id = g_NextSubscriptionId++;
    g_LogSubscribers.emplace(id, std::move(callback));
    return id;
}

void EngineLog::Unsubscribe(SubscriptionId id)
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    g_LogSubscribers.erase(id);
}

void EngineLog::Debug(std::string_view message) { Write(EngineLogLevel::Debug, message); }
void EngineLog::Info(std::string_view message) { Write(EngineLogLevel::Info, message); }
void EngineLog::Warn(std::string_view message) { Write(EngineLogLevel::Warning, message); }
void EngineLog::Error(std::string_view message) { Write(EngineLogLevel::Error, message); }
void EngineLog::Fatal(std::string_view message) { Write(EngineLogLevel::Fatal, message); }

void EngineLog::InstallCrashHandlers()
{
    g_PreviousTerminate = std::set_terminate(TerminateHandler);

#ifdef _WIN32
    g_PreviousExceptionFilter = SetUnhandledExceptionFilter(UnhandledExceptionFilter);
#endif
}

void EngineLog::LogEnvironment(int argc, char** argv)
{
    Info("---- Startup diagnostics ----");

    const ApplicationIdentity& identity = CurrentApplicationIdentity();
    Info("Version: " + identity.version);
    Info("App: " + identity.name);

#ifdef _WIN32
    Info(std::string("PID: ") + std::to_string(GetCurrentProcessId()));
#else
    Info(std::string("PID: ") + std::to_string(::getpid()));
#endif

    Info(std::string("Hardware threads: ") + std::to_string(std::max(1u, std::thread::hardware_concurrency())));

    const std::filesystem::path exeDir = ExecutableDirectory();
    Info(std::string("Executable directory: ") + PathToUtf8(exeDir));

    std::error_code cwdEc;
    const auto cwd = std::filesystem::current_path(cwdEc);
    if (!cwdEc) {
        Info(std::string("Working directory: ") + PathToUtf8(cwd));
    } else {
        Warn(std::string("Could not read working directory: ") + cwdEc.message());
    }

    std::ostringstream cmd;
    for (int i = 0; i < argc; ++i) {
        if (i > 0) {
            cmd << ' ';
        }
        cmd << (argv && argv[i] ? argv[i] : "(null)");
    }
    Info(std::string("Command line: ") + cmd.str());

#ifdef _WIN32
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
        auto rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(
            GetProcAddress(ntdll, "RtlGetVersion"));
        if (rtlGetVersion) {
            RTL_OSVERSIONINFOW vi{};
            vi.dwOSVersionInfoSize = sizeof(vi);
            if (rtlGetVersion(&vi) == 0) {
                std::ostringstream os;
                os << "Windows " << vi.dwMajorVersion << "." << vi.dwMinorVersion
                   << " build " << vi.dwBuildNumber;
                Info(os.str());
            }
        }
    }

    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem)) {
        std::ostringstream os;
        os << "Physical RAM: " << (mem.ullTotalPhys / (1024ull * 1024ull)) << " MiB ("
           << mem.dwMemoryLoad << "% in use)";
        Info(os.str());
    }

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                             sizeof(pmc))) {
        std::ostringstream os;
        os << "Process working set: " << (pmc.WorkingSetSize / (1024ull * 1024ull)) << " MiB";
        Info(os.str());
    }

    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (dd.StateFlags & DISPLAY_DEVICE_ACTIVE) {
            std::ostringstream os;
            os << "Display[" << i << "]: " << WideToUtf8(dd.DeviceString);
            if (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) {
                os << " (primary)";
            }
            Info(os.str());
        }
        dd.cb = sizeof(dd);
    }

    const char* qtEnvKeys[] = {
        "QT_PLUGIN_PATH",
        "QT_QPA_PLATFORM_PLUGIN_PATH",
        "QT_QPA_PLATFORM",
        "QT_DEBUG_PLUGINS",
        "QT_OPENGL",
        "QSG_RHI_BACKEND",
        "VK_ICD_FILENAMES",
        "VK_LAYER_PATH",
        "DISABLE_LAYER_AMD_SWITCHABLE_GRAPHICS_1",
        "DISABLE_LAYER_NV_OPTIMUS_1"
    };
    for (const char* key : qtEnvKeys) {
        if (const char* value = std::getenv(key)) {
            Info(std::string(key) + "=" + value);
        }
    }

    const auto modulePath = [](HMODULE module) {
        wchar_t buffer[MAX_PATH * 4] = {};
        const DWORD length = GetModuleFileNameW(module, buffer, static_cast<DWORD>(std::size(buffer)));
        return std::filesystem::path(std::wstring(buffer, length));
    };
    bool qtGuiDebug = false;
    bool qtGuiLoaded = false;
    const wchar_t* qtModules[] = {L"Qt6Core.dll", L"Qt6Cored.dll", L"Qt6Gui.dll", L"Qt6Guid.dll",
                                  L"Qt6Widgets.dll", L"Qt6Widgetsd.dll", L"Qt6Svg.dll", L"Qt6Svgd.dll"};
    for (const wchar_t* name : qtModules) {
        if (HMODULE module = GetModuleHandleW(name)) {
            Info("Loaded: " + PathToUtf8(modulePath(module)));
            if (std::wstring_view(name).starts_with(L"Qt6Gui")) {
                qtGuiLoaded = true;
                qtGuiDebug = std::wstring_view(name) == L"Qt6Guid.dll";
            }
        }
    }
    if (qtGuiLoaded) {
        const std::filesystem::path platform = exeDir / "platforms" / (qtGuiDebug ? "qwindowsd.dll" : "qwindows.dll");
        Info(std::string(FileExists(platform) ? "Found: " : "Missing: ") + PathToUtf8(platform));
    }

    if (HMODULE vulkan = GetModuleHandleW(L"vulkan-1.dll")) {
        Info("Loaded: " + PathToUtf8(modulePath(vulkan)));
    } else if (HMODULE loaded = LoadLibraryW(L"vulkan-1.dll")) {
        Info("vulkan-1.dll available: " + PathToUtf8(modulePath(loaded)));
        FreeLibrary(loaded);
    } else {
        Warn(std::string("LoadLibrary(vulkan-1.dll) failed, GetLastError=") +
             std::to_string(GetLastError()));
    }
#endif

    Info("---- End diagnostics ----");
    Info("If " + identity.name + " stops before its window appears, the last line above is where it stopped.");
}

std::string EngineLog::LevelToString(EngineLogLevel level)
{
    switch (level) {
        case EngineLogLevel::Debug: return "DEBUG";
        case EngineLogLevel::Info: return "INFO";
        case EngineLogLevel::Warning: return "WARN";
        case EngineLogLevel::Error: return "ERROR";
        case EngineLogLevel::Fatal: return "FATAL";
        default: return "???";
    }
}

std::string EngineLog::Timestamp()
{
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()) % 1000;

    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &time);
#else
    localtime_r(&time, &tm);
#endif

    std::ostringstream oss;
    oss << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") << '.'
        << std::setfill('0') << std::setw(3) << ms.count();
    return oss.str();
}

} // namespace Hephaestus

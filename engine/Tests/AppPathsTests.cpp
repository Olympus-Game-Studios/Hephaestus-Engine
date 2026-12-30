#include "AppConfig.h"
#include "Core/AppPaths.h"
#include "Core/ApplicationIdentity.h"

#include <cstdlib>
#include <fstream>
#include <iostream>

namespace {
void SetRoot(const std::string& value)
{
#ifdef _WIN32
    _putenv_s("HEPHAESTUS_USER_DATA_ROOT", value.c_str());
#else
    setenv("HEPHAESTUS_USER_DATA_ROOT", value.c_str(), 1);
#endif
}

bool Expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
    }
    return condition;
}
} // namespace

int main()
{
    using namespace Hephaestus;
    // A test run that cannot be moved away from the user's own settings must be refused, never run without isolation. This
    // comes first: Windows keeps the folders it has already looked up, and a late call is refused for that reason too.
    const std::filesystem::path scratch = std::filesystem::temp_directory_path() / "hephaestus_app_paths_test";
    std::filesystem::create_directories(scratch);
    std::ofstream(scratch / "file") << "not a folder";
    std::string error;
    SetRoot("");
    bool ok = Hephaestus::IsolateUserData(error); // not a test run: nothing to move
    SetRoot((scratch / "file").string());
    ok &= !Hephaestus::IsolateUserData(error) && !error.empty();
#ifndef __APPLE__
    SetRoot((scratch / "root").string());
    ok &= Hephaestus::IsolateUserData(error);
    ok &= std::filesystem::weakly_canonical(Hephaestus::LocalAppDataFor("Game")) ==
          std::filesystem::weakly_canonical(scratch / "root" / "AppData" / "Local" / "Game");
#endif
    std::filesystem::remove_all(scratch);
    if (!ok) {
        std::cerr << "[FAIL] isolating the user's data did not fail closed or did not apply: " << error << "\n";
        return 1;
    }
    const std::filesystem::path root = std::filesystem::path("test-root") / "user-data";
    SetUserDataRootOverride(root);
    ok = UserDataFor("Game") == root / "Game";
    ok &= LocalAppDataFor("Game") == root / "Game";
    SetUserDataRootOverride({});
    ok &= UserDataFor("Game") != root / "Game";
    if (!Expect(ok, "the user data root override is not applied or not cleared")) {
        return 1;
    }

    const ApplicationIdentity engine = DefaultApplicationIdentity();
    ok &= Expect(engine.name == HEPHAESTUS_APP_NAME, "the default identity is not the engine's name");
    ok &= Expect(engine.version == HEPHAESTUS_VERSION_STRING, "the default identity is not the engine's version");
    ok &= Expect(engine.logFileName == "hephaestus.log", "the engine log file name changed");
#ifdef _WIN32
    ok &= Expect(engine.dataDirectory == LocalAppDataFor(HEPHAESTUS_ORGANIZATION),
                 "the engine data folder is not %LOCALAPPDATA%/<organization>");
#else
    ok &= Expect(engine.dataDirectory == UserDataFor(HEPHAESTUS_ORGANIZATION) / HEPHAESTUS_APP_NAME,
                 "the engine data folder is not <user data>/<organization>/<name>");
#endif
    if (!engine.dataDirectory.empty()) {
        ok &= Expect(engine.logDirectory == engine.dataDirectory / "Logs", "the engine log folder changed");
    } else {
        ok &= Expect(engine.logDirectory == LogRootFor(ExecutableDirectory()),
                     "without a per-user folder the engine does not log beside its resources");
    }
    ok &= Expect(CurrentApplicationIdentity().logDirectory == engine.logDirectory,
                 "the current identity is not the engine default before an application sets one");

    SetUserDataRootOverride(root);
    ApplicationIdentity tool;
    tool.name = "Tool";
    tool.version = "1.2.3";
    tool.organization = "Studio";
    const ApplicationIdentity resolved = ResolveApplicationIdentity(tool);
    const std::filesystem::path toolData = root / "Studio" / "Tool";
    ok &= Expect(resolved.dataDirectory == toolData, "an application's data folder is not <organization>/<name>");
    ok &= Expect(resolved.logDirectory == toolData / "Logs", "an application's log folder is not under its data");
    ok &= Expect(resolved.logFileName == "Tool.log", "an application's log file is not named after it");
    ok &= Expect(resolved.settingsDirectory == toolData / "Settings", "settings folder");
    ok &= Expect(resolved.cacheDirectory == toolData / "Cache", "cache folder");
    ok &= Expect(resolved.crashDirectory == toolData / "Crashes", "crash folder");
    ok &= Expect(resolved.tempDirectory.filename() == "Tool" && resolved.tempDirectory.parent_path().filename() == "Studio",
                 "temporary folder");
    ok &= Expect(resolved.logDirectory != engine.logDirectory, "an application shares the engine's log folder");

    tool.logDirectory = root / "custom-logs";
    tool.logFileName = "custom.log";
    tool.cacheDirectory = root / "custom-cache";
    SetApplicationIdentity(tool);
    const ApplicationIdentity& current = CurrentApplicationIdentity();
    ok &= Expect(current.logDirectory == root / "custom-logs" && current.logFileName == "custom.log" &&
                     current.cacheDirectory == root / "custom-cache",
                 "explicit folders are not kept");
    ok &= Expect(current.version == "1.2.3" && current.settingsDirectory == toolData / "Settings",
                 "SetApplicationIdentity does not resolve the remaining fields");
    SetUserDataRootOverride({});

    if (!ok) {
        return 1;
    }
    std::cout << "AppPathsTests passed\n";
    return 0;
}

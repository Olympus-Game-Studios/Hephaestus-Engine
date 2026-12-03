#include "AppConfig.h"
#include "Core/AppPaths.h"
#include "Core/ApplicationIdentity.h"

#include <iostream>

namespace {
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
    const std::filesystem::path root = std::filesystem::path("test-root") / "user-data";
    SetUserDataRootOverride(root);
    bool ok = UserDataFor("Game") == root / "Game";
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
    ok &= Expect(engine.dataDirectory == LocalAppDataFor(HEPHAESTUS_ORGANIZATION),
                 "the engine data folder is not %LOCALAPPDATA%/<organization>");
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

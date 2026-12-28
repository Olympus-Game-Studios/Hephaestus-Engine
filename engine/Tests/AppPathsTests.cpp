#include "Core/AppPaths.h"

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
} // namespace

int main()
{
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
    Hephaestus::SetUserDataRootOverride(root);
    ok = Hephaestus::UserDataFor("Game") == root / "Game";
    ok &= Hephaestus::LocalAppDataFor("Game") == root / "Game";
    Hephaestus::SetUserDataRootOverride({});
    ok &= Hephaestus::UserDataFor("Game") != root / "Game";
    if (!ok) {
        std::cerr << "[FAIL] the user data root override is not applied or not cleared\n";
        return 1;
    }
    std::cout << "AppPathsTests passed\n";
    return 0;
}

// Linked into the tests that use the engine: started by hand, without CTest's environment, they keep caches, settings and
// logs out of the developer's own folders as well.
#include "Core/AppPaths.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace {

void SetDefault(const char* name, const std::string& value)
{
    if (const char* given = std::getenv(name); given && *given) return;
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

const bool g_isolated = [] {
    // Before the root moves the temporary folder's own variables.
    SetDefault("HEPHAESTUS_USER_DATA_ROOT", (std::filesystem::temp_directory_path() / "hephaestus-test-user-data").string());
    SetDefault("HEPHAESTUS_PIPELINE_CACHE", "0");
#ifdef __APPLE__
    Hephaestus::SetUserDataRootOverride(std::getenv("HEPHAESTUS_USER_DATA_ROOT")); // preferences cannot be moved there
#else
    if (std::string error; !Hephaestus::IsolateUserData(error)) {
        std::cerr << "Not run, it could reach your own settings: " << error << '\n';
        std::_Exit(77);
    }
#endif
    return true;
}();

} // namespace

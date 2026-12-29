#pragma once

#include <filesystem>
#include <string>

namespace Hephaestus {

struct ApplicationIdentity {
    std::string name;
    std::string version;
    std::string organization;
    std::filesystem::path dataDirectory;
    std::filesystem::path logDirectory;
    std::string logFileName;
    std::filesystem::path settingsDirectory;
    std::filesystem::path cacheDirectory;
    std::filesystem::path tempDirectory;
    std::filesystem::path crashDirectory;
};

ApplicationIdentity DefaultApplicationIdentity();
ApplicationIdentity ResolveApplicationIdentity(ApplicationIdentity identity);
void SetApplicationIdentity(const ApplicationIdentity& identity);
const ApplicationIdentity& CurrentApplicationIdentity();

} // namespace Hephaestus

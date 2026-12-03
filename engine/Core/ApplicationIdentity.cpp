#include "ApplicationIdentity.h"

#include "AppConfig.h"
#include "AppPaths.h"

#include <optional>
#include <system_error>

namespace Hephaestus {

namespace {
std::optional<ApplicationIdentity>& StoredIdentity()
{
    static std::optional<ApplicationIdentity> identity;
    return identity;
}
} // namespace

ApplicationIdentity DefaultApplicationIdentity()
{
    ApplicationIdentity identity;
    identity.name = HEPHAESTUS_APP_NAME;
    identity.version = HEPHAESTUS_VERSION_STRING;
    identity.organization = HEPHAESTUS_ORGANIZATION;
    identity.dataDirectory = LocalAppDataFor(identity.organization);
    identity.logFileName = "hephaestus.log";
    return ResolveApplicationIdentity(std::move(identity));
}

ApplicationIdentity ResolveApplicationIdentity(ApplicationIdentity identity)
{
    if (identity.name.empty()) {
        identity.name = HEPHAESTUS_APP_NAME;
    }
    if (identity.version.empty()) {
        identity.version = HEPHAESTUS_VERSION_STRING;
    }
    if (identity.organization.empty()) {
        identity.organization = HEPHAESTUS_ORGANIZATION;
    }
    if (identity.dataDirectory.empty()) {
        const std::filesystem::path organizationData = UserDataFor(identity.organization);
        if (!organizationData.empty()) {
            identity.dataDirectory = organizationData / identity.name;
        }
    }
    if (identity.logFileName.empty()) {
        identity.logFileName = identity.name + ".log";
    }
    const std::filesystem::path& data = identity.dataDirectory;
    if (identity.logDirectory.empty()) {
        identity.logDirectory = data.empty() ? LogRootFor(ExecutableDirectory()) : data / "Logs";
    }
    if (identity.settingsDirectory.empty() && !data.empty()) {
        identity.settingsDirectory = data / "Settings";
    }
    if (identity.cacheDirectory.empty() && !data.empty()) {
        identity.cacheDirectory = data / "Cache";
    }
    if (identity.crashDirectory.empty() && !data.empty()) {
        identity.crashDirectory = data / "Crashes";
    }
    if (identity.tempDirectory.empty()) {
        std::error_code ec;
        const std::filesystem::path systemTemp = std::filesystem::temp_directory_path(ec);
        if (!ec) {
            identity.tempDirectory = systemTemp / identity.organization / identity.name;
        }
    }
    return identity;
}

void SetApplicationIdentity(const ApplicationIdentity& identity)
{
    StoredIdentity() = ResolveApplicationIdentity(identity);
}

const ApplicationIdentity& CurrentApplicationIdentity()
{
    auto& identity = StoredIdentity();
    if (!identity) {
        identity = DefaultApplicationIdentity();
    }
    return *identity;
}

} // namespace Hephaestus

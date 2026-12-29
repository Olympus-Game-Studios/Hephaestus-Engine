#pragma once

/**
 * @file ProjectUpgrade.h
 * @brief The one-time upgrade of an older project: files renamed in place to canonical native extensions (".hpscene"
 *        to ".hescene" and so on), model and image sources under assets/ imported as native .hemesh/.hetexture assets
 *        (their .hpmesh/.hptex settings moved into them), and the paths that name renamed files or imported sources
 *        rewritten (asset documents; legacy names also in project files and Lua). Nothing else in those files changes. Runs as one transaction with a backup under .hephaestus/transactions/;
 *        any failure puts every file back. A project is marked upgraded (nativeFormatVersion) only when every legacy
 *        file was renamed; conflicts leave it unmarked, so the upgrade is offered again.
 */

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Hephaestus {

inline constexpr int kNativeFormatVersion = 2; ///< 1: canonical extensions; 2: native mesh and texture assets

struct ProjectUpgradeRename {
    std::string from, to; ///< project-relative, '/' separated
};

/// A legacy name left in a file the upgrade does not rewrite (C++, Python, ...) or could not tie to a renamed file.
struct ProjectUpgradeNote {
    std::string file; ///< project-relative
    int line = 0;
    std::string text;
};

struct ProjectUpgradePlan {
    std::vector<ProjectUpgradeRename> renames;
    std::vector<std::string> conflicts;          ///< legacy files whose canonical name is already taken
    std::vector<std::string> unreadable;         ///< folders that could not be listed: the project is not marked upgraded
    std::vector<std::string> documentsToRewrite; ///< files whose paths name a renamed file
    std::vector<ProjectUpgradeNote> notes;
    std::vector<ProjectUpgradeRename> imports;   ///< model and image sources to import: source -> new native asset
    std::vector<ProjectUpgradeRename> natives;   ///< every source with a native asset (imported now or before) -> asset
    std::vector<std::string> retiredSidecars;    ///< .hpmesh/.hptex files whose settings the native asset now holds
    std::vector<std::string> notImported;        ///< sources that failed to import (filled by UpgradeProject; not retried)
    bool Needed() const
    {
        return !renames.empty() || !conflicts.empty() || !unreadable.empty() || !imports.empty() || !documentsToRewrite.empty() ||
               !retiredSidecars.empty();
    }
};

struct ProjectUpgradeResult {
    bool success = false;  ///< everything planned was done (false: every file is as it was before)
    bool complete = false; ///< and nothing is left to upgrade: the project is marked upgraded
    std::string opId;      ///< its backup: .hephaestus/transactions/<opId>/
    std::string error;
    ProjectUpgradePlan plan;
};

/// The project's native format: kNativeFormatVersion once upgraded (or created upgraded), else 0.
int ProjectNativeFormatVersion(const std::filesystem::path& projectRoot);

/// What an upgrade would do. Puts back an upgrade that was interrupted first.
ProjectUpgradePlan PlanProjectUpgrade(const std::filesystem::path& projectRoot);

/// Runs the upgrade. `failAfter` is for tests: called before each step with its name; returning true fails there.
/// `progress(done, total)` is called before each import.
ProjectUpgradeResult UpgradeProject(const std::filesystem::path& projectRoot,
                                    const std::function<bool(const std::string& step)>& failAfter = {},
                                    const std::function<void(size_t, size_t)>& progress = {});

/// Puts back the files of an upgrade that stopped part way (a crash). True when there was nothing to put back or it
/// was put back.
bool RecoverInterruptedProjectUpgrade(const std::filesystem::path& projectRoot, std::string& error);

} // namespace Hephaestus

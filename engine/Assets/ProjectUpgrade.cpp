#include "ProjectUpgrade.h"

#include "AssetTypes.h"
#include "ModelImporter.h"
#include "NativeAssets.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>

namespace Hephaestus {
namespace {

namespace fs = std::filesystem;

// Folders that hold no assets (build output, editor state, engine copies, version control).
bool SkippedFolder(const std::string& name)
{
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower == ".git" || lower == ".hephaestus" || lower == ".engine" || lower == "builds" || lower == "saved" ||
           lower == "build" || lower == "node_modules" || lower.rfind("build-", 0) == 0;
}

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string Relative(const fs::path& root, const fs::path& file)
{
    return file.lexically_relative(root).generic_string();
}

// Files whose quoted paths the upgrade rewrites: native JSON documents, project and settings files, UI layouts, Lua.
bool Rewritable(const fs::path& file)
{
    const std::string ext = CanonicalNativeExtension(file);
    return ext == ".hescene" || ext == ".heprefab" || ext == ".hematerial" || ext == ".hecharacter" || ext == ".hekit" ||
           ext == ".heinput" || ext == ".heplugin" || ext == ".heanim" || ext == ".hesequence" || ext == ".heproject" ||
           ext == ".hui" || ext == ".json" || ext == ".hpmesh" || ext == ".lua";
}

// Engine asset documents whose model and image paths now name native assets. Not Lua, UI layouts or other JSON (they
// may read the image files themselves), and not characters (their skinned models keep their own import).
bool TakesNativeReferences(const fs::path& file)
{
    const std::string ext = CanonicalNativeExtension(file);
    return ext == ".hescene" || ext == ".heprefab" || ext == ".hematerial" || ext == ".hekit" || ext == ".hesequence" ||
           ext == ".heanim" || ext == ".hpmesh" || ext == ".hemesh";
}

// Model and image sources under assets/ that become native assets. A character's own sources (its .source folder)
// stay with the character.
bool Importable(const fs::path& root, const fs::path& file)
{
    const std::string relative = Relative(root, file);
    if (relative.rfind("assets/", 0) != 0 || relative.find("/.source/") != std::string::npos) return false;
    const AssetType type = AssetTypeFromExtension(file.extension().string());
    if (HasNativeExtension(file, NativeAssets::kMeshExtension) || HasNativeExtension(file, NativeAssets::kTextureExtension)) {
        return false;
    }
    return (type == AssetType::StaticMesh && ModelImporter::IsSupportedExtension(file)) ||
           (type == AssetType::Texture && LowerExtension(file) != ".dds");
}

bool Json(const fs::path& file)
{
    return LowerExtension(file) != ".lua";
}

// Code the upgrade does not rewrite; legacy names in it are listed for the author to update.
bool NoteOnly(const fs::path& file)
{
    const std::string ext = LowerExtension(file);
    return ext == ".cpp" || ext == ".h" || ext == ".hpp" || ext == ".c" || ext == ".cs" || ext == ".py" || ext == ".js" ||
           ext == ".ts" || ext == ".txt" || ext == ".ini" || ext == ".cfg";
}

bool ReadText(const fs::path& file, std::string& out)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), {});
    return static_cast<bool>(in) || in.eof();
}

bool WriteText(const fs::path& file, const std::string& text)
{
    const fs::path temp = file.string() + ".upgrade-tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out) return false;
    }
    std::error_code ec;
    fs::rename(temp, file, ec);
    if (ec) fs::remove(temp, ec);
    return !ec;
}

// Lowercase project-relative file -> its new project-relative path.
using PathMap = std::map<std::string, std::string>;

// The project-relative file a quoted path names, if it is in `map` (absolute, project-relative or under assets/).
std::string RenamedTarget(const fs::path& root, const std::string& value, const PathMap& map)
{
    std::string path = value;
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path.empty() || path.rfind("plugin://", 0) == 0 || path.rfind("builtin://", 0) == 0 || path.find("://") != std::string::npos) {
        return {};
    }
    const fs::path p(path);
    std::vector<fs::path> candidates;
    if (p.is_absolute()) {
        candidates.push_back(p.lexically_normal().lexically_relative(root.lexically_normal()));
    } else {
        candidates.push_back(p.lexically_normal());
        candidates.push_back((fs::path("assets") / p).lexically_normal());
    }
    for (const fs::path& candidate : candidates) {
        const std::string key = Lower(candidate.generic_string());
        if (map.count(key)) return key;
    }
    return {};
}

// `text` with every quoted path naming a renamed file given its new name (legacy extensions, and in asset documents
// sources that now have a native asset); counts what it changed and notes legacy names it could not tie to a file.
std::string RewriteQuotedPaths(const fs::path& root, const fs::path& file, const std::string& text, const PathMap& renamed,
                               const PathMap& natives, int& changes, std::vector<ProjectUpgradeNote>* notes)
{
    const bool assetDocument = TakesNativeReferences(file);
    const bool lua = !Json(file);
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    int line = 1;
    while (i < text.size()) {
        const char c = text[i];
        if (c == '\n') ++line;
        if (c == '-' && lua && i + 1 < text.size() && text[i + 1] == '-') { // Lua comment: copied as it is
            const size_t end = text.find('\n', i);
            const size_t stop = end == std::string::npos ? text.size() : end;
            out.append(text, i, stop - i);
            i = stop;
            continue;
        }
        if (c != '"' && !(lua && c == '\'')) {
            out += c;
            ++i;
            continue;
        }
        // A quoted string: find its end (escapes skipped), decode the common escapes.
        size_t j = i + 1;
        std::string value;
        while (j < text.size() && text[j] != c && text[j] != '\n') {
            if (text[j] == '\\' && j + 1 < text.size()) {
                const char e = text[j + 1];
                value += (e == '\\' || e == '/' || e == '"' || e == '\'') ? e : '\\';
                if (!(e == '\\' || e == '/' || e == '"' || e == '\'')) value += e;
                j += 2;
                continue;
            }
            value += text[j++];
        }
        if (j >= text.size() || text[j] != c) { // not a closed string on this line
            out += c;
            ++i;
            continue;
        }
        std::string raw = text.substr(i, j - i + 1);
        // One path, or a list of them ("a.hpprefab;b.hpprefab"): each part that names a renamed file is rewritten.
        size_t partStart = 0;
        size_t rawSearch = 0;
        while (partStart <= value.size()) {
            const size_t partEnd = value.find_first_of(";,", partStart);
            const std::string part = value.substr(partStart, partEnd == std::string::npos ? std::string::npos : partEnd - partStart);
            std::string target = RenamedTarget(root, part, renamed);
            const PathMap* map = &renamed;
            if (target.empty() && assetDocument) {
                target = RenamedTarget(root, part, natives);
                map = &natives;
            }
            const std::string oldName = part.substr(part.find_last_of("/\\") + 1); // a Windows path on any system
            if (!target.empty() && !oldName.empty()) {
                const std::string newName = fs::path(map->at(target)).filename().string();
                const size_t at = Lower(raw).find(Lower(oldName), rawSearch);
                if (at != std::string::npos) {
                    raw.replace(at, oldName.size(), newName);
                    rawSearch = at + newName.size();
                    ++changes;
                }
            } else if (IsLegacyNativeExtension(fs::path(part)) && notes) {
                notes->push_back({Relative(root, file), line, part + " (no renamed file with this name)"});
            }
            if (partEnd == std::string::npos) break;
            partStart = partEnd + 1;
        }
        out += raw;
        i = j + 1;
    }
    return out;
}

std::string Fingerprint(const fs::path& file)
{
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    const auto time = fs::last_write_time(file, ec);
    return std::to_string(size) + ":" + std::to_string(time.time_since_epoch().count());
}

std::string NowStamp()
{
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char text[32];
    std::strftime(text, sizeof text, "%Y%m%dT%H%M%SZ", &utc);
    return text;
}

fs::path TransactionsRoot(const fs::path& root) { return root / ".hephaestus" / "transactions"; }

// Every file under the project the upgrade looks at, with the editor's own top-level settings files.
std::vector<fs::path> ProjectFiles(const fs::path& root, std::vector<std::string>& unreadable)
{
    std::vector<fs::path> files;
    std::error_code ec;
    // Folder by folder, so one that cannot be listed (too long a path, no permission) is reported, not silently the end.
    std::vector<fs::path> folders{root};
    while (!folders.empty()) {
        const fs::path folder = folders.back();
        folders.pop_back();
        fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec);
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::error_code typeError;
            if (it->is_directory(typeError)) {
                if (!SkippedFolder(it->path().filename().string())) folders.push_back(it->path());
            } else if (it->is_regular_file(typeError)) {
                files.push_back(it->path());
            }
        }
        if (ec) {
            unreadable.push_back(Relative(root, folder) + " (" + ec.message() + ")");
            ec.clear();
        }
    }
    for (auto it = fs::directory_iterator(root / ".hephaestus", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string ext = LowerExtension(it->path());
        if (it->is_regular_file(ec) && (ext == ".json" || ext == ".heproject") && it->path().filename() != "upgrade.json") {
            files.push_back(it->path());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

bool CopyInto(const fs::path& root, const fs::path& file, const fs::path& backup)
{
    std::error_code ec;
    const fs::path to = backup / "files" / file.lexically_relative(root);
    fs::create_directories(to.parent_path(), ec);
    fs::copy_file(file, to, fs::copy_options::overwrite_existing, ec);
    return !ec;
}

// The transaction record: what was renamed and created, so a rollback (or recovery after a crash) can undo it.
bool WriteManifest(const fs::path& backup, const std::string& state, const ProjectUpgradePlan& plan,
                   const std::vector<std::string>& created, const std::vector<std::string>& rewritten)
{
    nlohmann::json manifest;
    manifest["kind"] = "nativeExtensionUpgrade";
    manifest["state"] = state;
    manifest["renames"] = nlohmann::json::array();
    for (const auto& r : plan.renames) manifest["renames"].push_back({{"from", r.from}, {"to", r.to}});
    manifest["created"] = created;
    manifest["rewritten"] = rewritten;
    return WriteText(backup / "manifest.json", manifest.dump(2));
}

// Puts every file the manifest names back as the backup has it: renamed and created files removed, backed-up files
// (rewritten documents, renamed files, retired sidecars, project files) restored.
bool Restore(const fs::path& root, const fs::path& backup, std::string& error)
{
    std::string text;
    if (!ReadText(backup / "manifest.json", text)) {
        error = "missing upgrade manifest in " + backup.string();
        return false;
    }
    const nlohmann::json manifest = nlohmann::json::parse(text, nullptr, false);
    if (manifest.is_discarded()) {
        error = "unreadable upgrade manifest in " + backup.string();
        return false;
    }
    std::error_code ec;
    bool ok = true;
    for (const auto& r : manifest.value("renames", nlohmann::json::array())) {
        const fs::path to = root / r.value("to", std::string());
        if (fs::exists(backup / "files" / r.value("from", std::string()), ec)) fs::remove(to, ec); // the backup has it
    }
    for (const auto& created : manifest.value("created", nlohmann::json::array())) {
        if (created.is_string()) fs::remove(root / created.get<std::string>(), ec);
    }
    for (auto it = fs::recursive_directory_iterator(backup / "files", ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const fs::path to = root / it->path().lexically_relative(backup / "files");
        fs::create_directories(to.parent_path(), ec);
        fs::copy_file(it->path(), to, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            error = "could not restore " + to.string() + ": " + ec.message();
            ok = false;
            ec.clear();
        }
    }
    nlohmann::json updated = manifest;
    updated["state"] = ok ? "rolled-back" : "rollback-failed";
    WriteText(backup / "manifest.json", updated.dump(2));
    return ok;
}

// Legacy renames and sources-with-native-assets as lookup maps.
void Maps(const ProjectUpgradePlan& plan, PathMap& renamed, PathMap& natives)
{
    for (const auto& r : plan.renames) renamed[Lower(r.from)] = r.to;
    for (const auto& n : plan.natives) natives[Lower(n.from)] = n.to;
}

bool SetNativeFormatVersion(const fs::path& file)
{
    std::string text;
    if (!ReadText(file, text)) return true; // no secondary copy
    nlohmann::ordered_json project = nlohmann::ordered_json::parse(text, nullptr, false);
    if (project.is_discarded() || !project.is_object()) return false;
    project["nativeFormatVersion"] = kNativeFormatVersion;
    return WriteText(file, project.dump(4) + "\n");
}

} // namespace

int ProjectNativeFormatVersion(const fs::path& projectRoot)
{
    std::string text;
    if (!ReadText(projectRoot / "project.heproject", text)) return 0;
    const nlohmann::json project = nlohmann::json::parse(text, nullptr, false);
    return project.is_object() ? project.value("nativeFormatVersion", 0) : 0;
}

bool RecoverInterruptedProjectUpgrade(const fs::path& projectRoot, std::string& error)
{
    std::error_code ec;
    bool ok = true;
    for (auto it = fs::directory_iterator(TransactionsRoot(projectRoot), ec); !ec && it != fs::directory_iterator();
         it.increment(ec)) {
        std::string text;
        if (!ReadText(it->path() / "manifest.json", text)) continue;
        const nlohmann::json manifest = nlohmann::json::parse(text, nullptr, false);
        if (manifest.is_discarded() || manifest.value("kind", "") != "nativeExtensionUpgrade" ||
            manifest.value("state", "") != "started") {
            continue;
        }
        ok &= Restore(projectRoot, it->path(), error);
    }
    return ok;
}

ProjectUpgradePlan PlanProjectUpgrade(const fs::path& projectRoot)
{
    ProjectUpgradePlan plan;
    std::string recoverError;
    RecoverInterruptedProjectUpgrade(projectRoot, recoverError);
    const std::vector<fs::path> files = ProjectFiles(projectRoot, plan.unreadable);
    std::set<std::string> taken;
    for (const fs::path& file : files) taken.insert(Lower(Relative(projectRoot, file)));
    for (const fs::path& file : files) {
        if (!IsLegacyNativeExtension(file)) continue;
        const std::string from = Relative(projectRoot, file);
        const std::string to = Relative(projectRoot, CanonicalNativePath(file));
        if (taken.count(Lower(to))) {
            plan.conflicts.push_back(from);
            continue;
        }
        taken.insert(Lower(to));
        plan.renames.push_back({from, to});
    }
    // Model and image sources: those with a native asset already, and those to import. Their legacy settings
    // sidecars are retired once the asset holds the settings. A source that could not be imported last time is not
    // tried again until it changes.
    std::set<std::string> failedBefore;
    {
        std::string text;
        ReadText(projectRoot / ".hephaestus" / "upgrade.json", text);
        const nlohmann::json record = nlohmann::json::parse(text, nullptr, false);
        if (record.is_object()) {
            for (const auto& f : record.value("notImported", nlohmann::json::array())) {
                if (f.is_object()) failedBefore.insert(f.value("source", std::string()) + "|" + f.value("fingerprint", std::string()));
            }
        }
    }
    for (const fs::path& file : files) {
        if (!Importable(projectRoot, file) || failedBefore.count(Relative(projectRoot, file) + "|" + Fingerprint(file))) continue;
        const fs::path existing = NativeAssets::FindNativeAssetForSource(file);
        const fs::path asset = existing.empty() ? NativeAssets::NativePathForSource(file) : existing;
        const std::string to = Relative(projectRoot, asset);
        if (existing.empty()) {
            if (taken.count(Lower(to))) continue; // the name belongs to a file that is not this source's asset
            taken.insert(Lower(to));
            plan.imports.push_back({Relative(projectRoot, file), to});
        }
        plan.natives.push_back({Relative(projectRoot, file), to});
        for (const char* sidecar : {".hpmesh", ".hptex"}) {
            const fs::path legacy = file.string() + sidecar;
            std::error_code ec;
            if (fs::exists(legacy, ec)) plan.retiredSidecars.push_back(Relative(projectRoot, legacy));
        }
    }
    PathMap renamed, natives;
    Maps(plan, renamed, natives);
    for (const fs::path& file : files) {
        std::string text;
        if (Rewritable(file) && ReadText(file, text)) {
            int changes = 0;
            RewriteQuotedPaths(projectRoot, file, text, renamed, natives, changes, &plan.notes);
            if (changes > 0) plan.documentsToRewrite.push_back(Relative(projectRoot, file));
        } else if (NoteOnly(file) && ReadText(file, text)) {
            std::istringstream lines(text);
            std::string line;
            for (int n = 1; std::getline(lines, line); ++n) {
                for (const auto& alias : kNativeExtensionAliases) {
                    if (Lower(line).find(alias.legacy) != std::string::npos) {
                        plan.notes.push_back({Relative(projectRoot, file), n, line.substr(0, 200)});
                        break;
                    }
                }
            }
        }
    }
    return plan;
}

ProjectUpgradeResult UpgradeProject(const fs::path& projectRoot, const std::function<bool(const std::string&)>& failAfter,
                                    const std::function<void(size_t, size_t)>& progress)
{
    ProjectUpgradeResult result;
    result.plan = PlanProjectUpgrade(projectRoot);
    ProjectUpgradePlan& plan = result.plan;
    auto fails = [&](const std::string& step) { return failAfter && failAfter(step); };
    if (!plan.Needed()) {
        result.success = true;
        result.complete = SetNativeFormatVersion(projectRoot / "project.heproject") &&
                          SetNativeFormatVersion(projectRoot / ".hephaestus" / "project.heproject");
        return result;
    }

    result.opId = "upgrade-" + NowStamp();
    const fs::path backup = TransactionsRoot(projectRoot) / result.opId;
    std::error_code ec;
    fs::create_directories(backup, ec);
    std::vector<std::string> created, rewritten;
    // 1. Back up what will be renamed or retired and the project files, then mark the transaction started.
    for (const auto& r : plan.renames) {
        if (!CopyInto(projectRoot, projectRoot / r.from, backup)) result.error = "could not back up " + r.from;
    }
    for (const auto& sidecar : plan.retiredSidecars) {
        if (!CopyInto(projectRoot, projectRoot / sidecar, backup)) result.error = "could not back up " + sidecar;
    }
    for (const char* project : {"project.heproject", ".hephaestus/project.heproject"}) {
        if (fs::exists(projectRoot / project, ec)) CopyInto(projectRoot, projectRoot / project, backup);
    }
    if (!result.error.empty() || !WriteManifest(backup, "started", plan, created, rewritten)) {
        if (result.error.empty()) result.error = "could not write the upgrade manifest";
        fs::remove_all(backup, ec);
        return result;
    }
    auto rollBack = [&](const std::string& why) {
        result.success = false;
        result.complete = false;
        result.error = why;
        WriteManifest(backup, "started", plan, created, rewritten);
        std::string restoreError;
        if (!Restore(projectRoot, backup, restoreError)) result.error += "; restoring failed: " + restoreError;
        return result;
    };
    // 2. Import model and image sources into native assets (new files only). A source that cannot be imported keeps
    //    its references as they are and is noted.
    for (size_t n = 0; n < plan.imports.size(); ++n) {
        const auto& import = plan.imports[n];
        if (progress) progress(n, plan.imports.size());
        if (fails("import " + import.from)) return rollBack("stopped before importing " + import.from);
        const fs::path source = projectRoot / import.from, asset = projectRoot / import.to;
        created.push_back(import.to);
        created.push_back(Relative(projectRoot, NativeAssets::PayloadPath(asset)));
        if (n % 32 == 0) WriteManifest(backup, "started", plan, created, rewritten); // recoverable after a crash
        std::string error;
        const bool mesh = AssetTypeFromExtension(source.extension().string()) == AssetType::StaticMesh;
        if (!(mesh ? NativeAssets::ImportMesh(source, asset, error) : NativeAssets::ImportTexture(source, asset, error))) {
            fs::remove(asset, ec);
            fs::remove(NativeAssets::PayloadPath(asset), ec);
            plan.notes.push_back({import.from, 0, "not imported: " + error});
            plan.notImported.push_back(import.from);
            plan.natives.erase(std::remove_if(plan.natives.begin(), plan.natives.end(),
                                              [&](const ProjectUpgradeRename& r) { return r.from == import.from; }),
                               plan.natives.end());
            plan.retiredSidecars.erase(std::remove_if(plan.retiredSidecars.begin(), plan.retiredSidecars.end(),
                                                      [&](const std::string& f) { return f.rfind(import.from + ".", 0) == 0; }),
                                       plan.retiredSidecars.end());
        }
    }
    if (!WriteManifest(backup, "started", plan, created, rewritten)) return rollBack("could not write the upgrade manifest");
    // 3. Rewrite the paths in place (each file's other bytes unchanged): documents, and new mesh assets that took a
    //    legacy sidecar's settings.
    PathMap renamed, natives;
    Maps(plan, renamed, natives);
    std::vector<std::string> documents = plan.documentsToRewrite;
    for (const auto& import : plan.imports) {
        if (HasNativeExtension(import.to, NativeAssets::kMeshExtension) && fs::exists(projectRoot / import.to, ec)) {
            documents.push_back(import.to);
        }
    }
    for (const auto& file : documents) {
        if (fails("rewrite " + file)) return rollBack("stopped before rewriting " + file);
        std::string text;
        int changes = 0;
        if (!ReadText(projectRoot / file, text)) return rollBack("could not read " + file);
        const std::string updated = RewriteQuotedPaths(projectRoot, projectRoot / file, text, renamed, natives, changes, nullptr);
        if (changes == 0) continue;
        const bool isNew = std::find(created.begin(), created.end(), file) != created.end();
        if (!isNew && !CopyInto(projectRoot, projectRoot / file, backup)) return rollBack("could not back up " + file);
        rewritten.push_back(file);
        WriteManifest(backup, "started", plan, created, rewritten);
        if (!WriteText(projectRoot / file, updated)) return rollBack("could not rewrite " + file);
    }
    // 4. Rename.
    for (const auto& r : plan.renames) {
        if (fails("rename " + r.from)) return rollBack("stopped before renaming " + r.from);
        fs::rename(projectRoot / r.from, projectRoot / r.to, ec);
        if (ec) return rollBack("could not rename " + r.from + ": " + ec.message());
    }
    // 5. Retire legacy sidecars whose settings the native assets now hold (backed up in step 1).
    for (const auto& sidecar : plan.retiredSidecars) {
        if (fails("retire " + sidecar)) return rollBack("stopped before retiring " + sidecar);
        fs::remove(projectRoot / sidecar, ec);
    }
    // 6. Check: every rewritten, renamed or created document parses (if it did before), and nothing names a renamed
    //    file or an imported source any more.
    if (fails("validate")) return rollBack("stopped before validating");
    std::vector<std::string> check = rewritten;
    for (const auto& r : plan.renames) check.push_back(r.to);
    for (std::string file : check) {
        for (const auto& r : plan.renames) {
            if (Lower(file) == Lower(r.from)) file = r.to; // a renamed document that was also rewritten
        }
        std::string text;
        if (!ReadText(projectRoot / file, text)) return rollBack("could not read " + file + " back");
        if (Json(projectRoot / file) && nlohmann::json::parse(text, nullptr, false).is_discarded()) {
            // A document that did not parse before is left as it was, not counted against the upgrade.
            bool wasBroken = false;
            for (const std::string& original : {file, [&] {
                                                     for (const auto& r : plan.renames) {
                                                         if (r.to == file) return r.from;
                                                     }
                                                     return file;
                                                 }()}) {
                std::string before;
                wasBroken |= ReadText(backup / "files" / original, before) && nlohmann::json::parse(before, nullptr, false).is_discarded();
            }
            if (!wasBroken) return rollBack(file + " no longer parses");
        }
        int left = 0;
        RewriteQuotedPaths(projectRoot, projectRoot / file, text, renamed, natives, left, nullptr);
        if (left > 0) return rollBack(file + " still names a renamed file");
    }
    // 7. Mark the project upgraded only when nothing was left, and record what happened.
    result.success = true;
    result.complete = plan.conflicts.empty() && plan.unreadable.empty();
    if (result.complete) {
        if (fails("mark") || !SetNativeFormatVersion(projectRoot / "project.heproject") ||
            !SetNativeFormatVersion(projectRoot / ".hephaestus" / "project.heproject")) {
            return rollBack("could not mark the project upgraded");
        }
    }
    plan.documentsToRewrite = rewritten;
    nlohmann::json record;
    record["nativeFormatVersion"] = result.complete ? kNativeFormatVersion : 0;
    record["state"] = result.complete ? "complete" : "partial";
    record["opId"] = result.opId;
    record["renamed"] = plan.renames.size();
    record["imported"] = plan.imports.size();
    record["rewritten"] = rewritten;
    record["retired"] = plan.retiredSidecars;
    record["notImported"] = nlohmann::json::array();
    for (const auto& f : plan.notImported) {
        record["notImported"].push_back({{"source", f}, {"fingerprint", Fingerprint(projectRoot / f)}});
    }
    record["conflicts"] = plan.conflicts;
    record["unreadable"] = plan.unreadable;
    record["notes"] = nlohmann::json::array();
    for (const auto& note : plan.notes) record["notes"].push_back({{"file", note.file}, {"line", note.line}, {"text", note.text}});
    WriteText(projectRoot / ".hephaestus" / "upgrade.json", record.dump(2));
    WriteManifest(backup, "done", plan, created, rewritten);
    return result;
}

} // namespace Hephaestus

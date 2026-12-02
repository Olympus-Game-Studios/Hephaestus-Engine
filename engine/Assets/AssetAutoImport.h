#pragma once

/**
 * @file AssetAutoImport.h
 * @brief Automatic import of model and image files placed anywhere under a project's assets/ folder, when the project
 *        opens and while the editor runs: each becomes a native asset (.hemesh with its materials, .hetexture), and a
 *        changed source is imported again into the same asset (same ID, settings kept). A file is imported only once it
 *        has stopped changing (a copy still in progress is left until it settles); a failure is recorded and not tried
 *        again until the file changes; files the pipeline writes itself are never sources. A legacy settings sidecar
 *        written beside an imported source (a game module's generated models) is folded into its asset.
 *        Imports run on a worker; Poll() is called from the editor's thread. Qt-free.
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace Hephaestus {

struct AutoImportEvent {
    std::filesystem::path source; ///< absolute
    std::filesystem::path asset;  ///< the native asset written (empty on failure)
    bool success = false;
    bool reimport = false;        ///< an existing asset updated from its changed source
    std::string message;
};

class AssetAutoImport {
public:
    /// Another importer (a plugin's) for some source extensions: imports `source` into `folder` on the editor's thread.
    struct ExtraImporter {
        std::string id;
        std::set<std::string> extensions; ///< lowercase, with the dot
        std::function<bool(const std::filesystem::path& source, const std::filesystem::path& folder)> import;
    };

    explicit AssetAutoImport(std::filesystem::path projectRoot);
    ~AssetAutoImport();
    AssetAutoImport(const AssetAutoImport&) = delete;
    AssetAutoImport& operator=(const AssetAutoImport&) = delete;

    void SetExtraImporters(std::vector<ExtraImporter> importers);
    /// How long a file's size and time must hold still before it is imported (default 1 s).
    void SetStabilityWait(std::chrono::milliseconds wait) { m_stability = wait; }

    /// Looks over assets/ (call about once a second): queues what is new or changed and has settled, runs plugin
    /// importers, and returns what finished since the last call.
    std::vector<AutoImportEvent> Poll();
    /// Imports or reimports now, without waiting for the file to settle (the editor's Reimport command).
    void Request(const std::filesystem::path& source);
    /// Whether imports are queued or running.
    bool Busy() const;

    /// The project's failure record (.hephaestus/import_failures.json): source -> fingerprint that failed.
    static std::filesystem::path FailuresPath(const std::filesystem::path& projectRoot);

private:
    struct Seen {
        std::string fingerprint;
        std::chrono::steady_clock::time_point since;
    };
    struct Job {
        std::filesystem::path source;
        bool reimport = false;
    };

    void Worker();
    AutoImportEvent Run(const Job& job);
    void LoadFailures();
    void SaveFailures();

    std::filesystem::path m_root;
    std::chrono::milliseconds m_stability{1000};
    std::vector<ExtraImporter> m_extra;
    std::map<std::string, Seen> m_seen;           // source (generic) -> last fingerprint and since when
    std::map<std::string, std::string> m_failed;  // source (portable) -> fingerprint that failed
    std::map<std::string, std::string> m_handled; // plugin-imported source -> fingerprint (this session)

    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<Job> m_queue;
    std::set<std::string> m_pending; // queued or running
    std::vector<AutoImportEvent> m_done;
    std::atomic<bool> m_running{true};
    std::thread m_thread;
};

/// The materials of a model's source (glTF, FBX) written as .hematerial assets beside it (in a Materials folder), with
/// their textures as native assets, and set as the mesh asset's default material per slot. Used on a model's first
/// import; a reimport keeps the materials the artist may have changed.
bool WriteModelMaterials(const std::filesystem::path& projectRoot, const std::filesystem::path& model,
                         const std::filesystem::path& asset, std::string& error);

} // namespace Hephaestus

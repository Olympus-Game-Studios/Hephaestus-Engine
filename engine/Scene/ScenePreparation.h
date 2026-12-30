#pragma once

/**
 * @file ScenePreparation.h
 * @brief Scenes read ahead of time, so becoming active does not read them again: a cinematic's next scene, a level
 *        the player is about to enter, or (later) streamed world cells.
 */

#include "../Core/BackgroundJobs.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

class Scene;

namespace Hephaestus {

class ScenePreparation {
public:
    enum class State { None, Reading, Ready, Failed };
    /// Work for a scene once read: `onWorker` runs on the reading thread (file lookups and the like) and returns what
    /// to do on the main thread when the scene is handed over by Poll (requesting its resources), or nothing.
    using OnRead = std::function<std::function<void(Scene&)>(Scene&)>;

    ScenePreparation() : m_jobs(1) {}
    /// Cancels reads in progress and waits for the one running.
    ~ScenePreparation() = default;

    /// Starts reading `file` in the background. Asking again for a scene already asked for does nothing (one read).
    void Prepare(const std::filesystem::path& file, OnRead onRead = {});
    /// Applies finished reads (their main-thread work runs here). Call once a frame on the main thread.
    void Poll() { m_jobs.Poll(); }
    State GetState(const std::filesystem::path& file) const;
    /// The prepared scene, ready to activate (Scene::TakeContents), or null when it is not read yet or failed; it is
    /// no longer held here afterwards.
    std::shared_ptr<Scene> Take(const std::filesystem::path& file);
    /// The prepared scene while it stays here (to prepare its resources), or null.
    std::shared_ptr<Scene> Peek(const std::filesystem::path& file) const;
    /// The read error of a scene that failed.
    std::string Error(const std::filesystem::path& file) const;
    /// Drops a scene: a read in progress is discarded, a prepared one released.
    void Cancel(const std::filesystem::path& file);
    void CancelAll();
    size_t Count() const { return m_scenes.size(); }

private:
    struct Entry {
        State state = State::Reading;
        std::shared_ptr<Scene> scene;
        std::string error;
        BackgroundJobs::Token token;
    };
    static std::string Key(const std::filesystem::path& file);
    std::unordered_map<std::string, Entry> m_scenes; // main thread only
    BackgroundJobs m_jobs;                           // last: destroyed first, so no read outlives the map
};

} // namespace Hephaestus

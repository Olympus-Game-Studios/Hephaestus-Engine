#include "ScenePreparation.h"

#include "Scene.h"
#include "SceneSerializer.h"

namespace Hephaestus {

std::string ScenePreparation::Key(const std::filesystem::path& file)
{
    return file.lexically_normal().generic_string();
}

void ScenePreparation::Prepare(const std::filesystem::path& file, OnRead onRead)
{
    const std::string key = Key(file);
    if (key.empty() || m_scenes.count(key)) return; // asked for already
    struct Result {
        std::shared_ptr<Scene> scene = std::make_shared<Scene>();
        bool ok = false;
        std::string error;
        std::function<void(Scene&)> then;
    };
    auto result = std::make_shared<Result>();
    Entry& entry = m_scenes[key];
    entry.scene = result->scene;
    entry.token = m_jobs.Submit(
        0,
        [result, file, onRead](const std::atomic<bool>& cancelled) {
            result->ok = SceneSerializer::Deserialize(*result->scene, file, result->error);
            if (result->ok && onRead && !cancelled) result->then = onRead(*result->scene);
        },
        [this, result, key] {
            const auto it = m_scenes.find(key);
            if (it == m_scenes.end() || it->second.scene != result->scene) return; // cancelled, maybe asked again
            it->second.state = result->ok ? State::Ready : State::Failed;
            it->second.error = result->error;
            it->second.token.reset();
            if (result->ok && result->then) result->then(*result->scene);
        });
}

ScenePreparation::State ScenePreparation::GetState(const std::filesystem::path& file) const
{
    const auto it = m_scenes.find(Key(file));
    return it == m_scenes.end() ? State::None : it->second.state;
}

std::shared_ptr<Scene> ScenePreparation::Take(const std::filesystem::path& file)
{
    const auto it = m_scenes.find(Key(file));
    if (it == m_scenes.end() || it->second.state != State::Ready) return nullptr;
    std::shared_ptr<Scene> scene = std::move(it->second.scene);
    m_scenes.erase(it);
    return scene;
}

std::shared_ptr<Scene> ScenePreparation::Peek(const std::filesystem::path& file) const
{
    const auto it = m_scenes.find(Key(file));
    return it == m_scenes.end() || it->second.state != State::Ready ? nullptr : it->second.scene;
}

std::string ScenePreparation::Error(const std::filesystem::path& file) const
{
    const auto it = m_scenes.find(Key(file));
    return it == m_scenes.end() ? std::string() : it->second.error;
}

void ScenePreparation::Cancel(const std::filesystem::path& file)
{
    const auto it = m_scenes.find(Key(file));
    if (it == m_scenes.end()) return;
    if (it->second.token) it->second.token->store(true);
    m_scenes.erase(it);
}

void ScenePreparation::CancelAll()
{
    for (auto& [key, entry] : m_scenes) {
        if (entry.token) entry.token->store(true);
    }
    m_scenes.clear();
}

} // namespace Hephaestus

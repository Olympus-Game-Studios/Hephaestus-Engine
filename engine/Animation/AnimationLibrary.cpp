#include "AnimationLibrary.h"

#include "../Assets/AssetPathPolicy.h"

#include <iostream>
#include <mutex>
#include <unordered_map>

namespace Hephaestus::AnimationLibrary {
namespace {

struct Entry {
    std::shared_ptr<const AnimationAsset> asset;
    std::filesystem::file_time_type written{};
};

struct State {
    std::mutex mutex;
    std::filesystem::path root;
    std::unordered_map<std::string, Entry> cache; // by absolute generic path
};

State& Instance()
{
    static State state;
    return state;
}

} // namespace

void SetProjectRoot(const std::filesystem::path& projectRoot)
{
    State& s = Instance();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.root = projectRoot;
    s.cache.clear();
}

const std::filesystem::path& ProjectRoot()
{
    return Instance().root;
}

std::filesystem::path Resolve(const std::string& path)
{
    if (path.empty()) return {};
    const std::filesystem::path given(path);
    if (given.is_absolute()) return given.lexically_normal();
    return AssetPathPolicy::ResolvePortableKey(Instance().root, path).lexically_normal();
}

std::shared_ptr<const AnimationAsset> Load(const std::string& path, std::string* error)
{
    const std::filesystem::path file = Resolve(path);
    std::error_code ec;
    const auto written = std::filesystem::last_write_time(file, ec);
    if (file.empty() || ec) {
        if (error) *error = "cannot find animation '" + path + "'";
        return nullptr;
    }
    State& s = Instance();
    const std::string key = file.generic_string();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.cache.find(key);
        if (it != s.cache.end() && it->second.written == written) return it->second.asset;
    }
    auto asset = std::make_shared<AnimationAsset>();
    std::string message;
    if (!LoadAnimationAsset(file, *asset, message)) {
        if (error) *error = path + ": " + message;
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(s.mutex);
    s.cache[key] = {asset, written};
    return asset;
}

bool Save(const std::string& path, const AnimationAsset& asset, std::string& error)
{
    const std::filesystem::path file = Resolve(path);
    if (file.empty()) {
        error = "no file for '" + path + "'";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    if (!SaveAnimationAsset(file, asset, error)) return false;
    State& s = Instance();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.cache[file.generic_string()] = {std::make_shared<AnimationAsset>(asset), std::filesystem::last_write_time(file, ec)};
    return true;
}

void Clear()
{
    State& s = Instance();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.cache.clear();
}

void AppendAsset(AnimationAsset& into, const AnimationAsset& from, const std::vector<BindingSlot>* overrides)
{
    const uint32_t base = static_cast<uint32_t>(into.bindings.size());
    if (from.kind == AnimationAssetKind::Clip) {
        BindingSlot self;
        self.name = "Self";
        self.self = true;
        into.bindings.push_back(self);
    } else {
        for (BindingSlot slot : from.bindings) {
            if (overrides) {
                for (const BindingSlot& o : *overrides) {
                    if (o.name == slot.name) slot = o;
                }
            }
            into.bindings.push_back(std::move(slot));
        }
    }
    for (AnimationTrack track : from.tracks) {
        track.slot += base;
        for (CameraCutKey& cut : track.cuts) cut.camera += base;
        if (track.kind == AnimationTrackKind::Motion) track.motion.target += base;
        into.tracks.push_back(std::move(track));
    }
    if (from.letterbox > 0.0f) into.letterbox = from.letterbox;
    if (!from.nextScene.empty()) into.nextScene = from.nextScene;
    if (!from.skipScene.empty()) into.skipScene = from.skipScene;
    into.markers.insert(into.markers.end(), from.markers.begin(), from.markers.end());
    for (AnimationLayer layer : from.layers) {
        layer.slot += base;
        if (!layer.clip && !layer.clipPath.empty()) {
            std::string error;
            layer.clip = Load(layer.clipPath, &error);
            if (!layer.clip) std::cerr << "[Animation] Layer '" << layer.name << "' has no clip: " << error << '\n';
        }
        into.layers.push_back(std::move(layer));
    }
}

} // namespace Hephaestus::AnimationLibrary

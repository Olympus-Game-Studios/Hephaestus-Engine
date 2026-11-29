#include "Animation/Timeline.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/PrefabComponentIO.h"
#include "Scene/Scene.h"
#include "Scene/SceneSerializer.h"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace Hephaestus;

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << '\n';
    }
    return condition;
}

bool Near(float a, float b) { return std::abs(a - b) < 1e-3f; }

TimelineKey TransformKey(float time, float x, TimelineEase ease = TimelineEase::Linear) {
    TimelineKey key;
    key.time = time;
    key.position = Vec3(x, 0.0f, 0.0f);
    key.ease = ease;
    return key;
}

TimelineKey TextKey(float time, const std::string& text) {
    TimelineKey key;
    key.time = time;
    key.text = text;
    return key;
}

} // namespace

int main() {
    bool pass = true;
    Scene scene("Timeline");
    Entity director = scene.CreateEntity("Director");
    Entity door = scene.CreateEntity("Door");
    Entity sparks = scene.CreateEntity("Sparks");
    sparks.AddComponent<ParticleEmitterComponent>().playOnStart = false;

    auto& timeline = director.AddComponent<TimelineComponent>();
    timeline.duration = 2.0f;
    timeline.playOnStart = true;
    TimelineTrack move;
    move.target = "Door";
    move.keys = { TransformKey(0.0f, 0.0f), TransformKey(1.0f, 10.0f, TimelineEase::Step), TransformKey(2.0f, 20.0f) };
    TimelineTrack events;
    events.type = TimelineTrackType::Event;
    events.keys = { TextKey(0.0f, "Begin"), TextKey(1.5f, "Open") };
    TimelineTrack effect;
    effect.type = TimelineTrackType::Effect;
    effect.target = "Sparks";
    TimelineKey burst;
    burst.time = 0.5f;
    burst.action = TimelineEffectAction::Burst;
    burst.value = 7.0f;
    effect.keys = { burst };
    timeline.tracks = { move, events, effect };

    Vec3 p, r, s;
    pass &= Check(Timeline::SampleTransform(move, 0.5f, p, r, s) && Near(p.x, 5.0f), "linear key halfway");
    pass &= Check(Timeline::SampleTransform(move, 1.5f, p, r, s) && Near(p.x, 10.0f), "step key holds");
    pass &= Check(Timeline::SampleTransform(move, 9.0f, p, r, s) && Near(p.x, 20.0f), "last key holds after the end");

    std::vector<std::string> fired;
    auto onEvent = [&](Entity target, const std::string& function) {
        pass &= Check(target == director, "an empty target is the timeline's own entity");
        fired.push_back(function);
    };
    Timeline::Tick(scene, 0.25f, onEvent);
    pass &= Check(fired.size() == 1 && fired[0] == "Begin", "playOnStart fires the key at 0 on the first frame");
    pass &= Check(Near(door.GetComponent<TransformComponent>().position.x, 2.5f), "transform applied while playing");
    Timeline::Tick(scene, 0.5f, onEvent);
    pass &= Check(sparks.GetComponent<ParticleEmitterComponent>().particles.size() == 7, "effect key bursts 7");
    Timeline::Tick(scene, 0.0f, onEvent);
    pass &= Check(fired.size() == 1, "a zero step fires nothing again");
    Timeline::Tick(scene, 5.0f, onEvent);
    pass &= Check(fired.size() == 2 && fired[1] == "Open", "later event fires once");
    pass &= Check(!timeline.playing && Near(timeline.time, 2.0f), "stops at the end without loop");

    timeline.loop = true;
    Timeline::Play(timeline, 1.0f);
    fired.clear();
    Timeline::Tick(scene, 1.0f, onEvent); // 1.0 -> 2.0, wraps to 0.0: fires Open, then Begin
    pass &= Check(fired.size() == 2 && fired[0] == "Open" && fired[1] == "Begin", "loop fires both sides of the wrap");
    pass &= Check(timeline.playing, "a looping timeline keeps playing");

    Timeline::Evaluate(scene, director, timeline, 1.9f);
    pass &= Check(Near(door.GetComponent<TransformComponent>().position.x, 10.0f), "evaluate poses without firing");

    const std::string saved = SceneSerializer(scene).SerializeToString();
    Scene loaded("Loaded");
    pass &= Check(SceneSerializer::DeserializeFromString(loaded, saved), "a scene with a timeline loads");
    Entity copy = loaded.FindEntityByName("Director");
    pass &= Check(copy && copy.HasComponent<TimelineComponent>(), "timeline survives saving");
    if (copy && copy.HasComponent<TimelineComponent>()) {
        const auto& t = copy.GetComponent<TimelineComponent>();
        pass &= Check(t.tracks.size() == 3 && t.loop && t.playOnStart && Near(t.duration, 2.0f), "timeline settings");
        pass &= Check(t.tracks[0].target == "Door" && t.tracks[0].keys.size() == 3 &&
                      t.tracks[0].keys[1].ease == TimelineEase::Step && Near(t.tracks[0].keys[2].position.x, 20.0f),
                      "transform keys survive");
        pass &= Check(t.tracks[1].type == TimelineTrackType::Event && t.tracks[1].keys[1].text == "Open", "event keys");
        pass &= Check(t.tracks[2].keys[0].action == TimelineEffectAction::Burst && Near(t.tracks[2].keys[0].value, 7.0f),
                      "effect keys");
    }

    PrefabComponentEntry entry;
    pass &= Check(PrefabComponentIO::CaptureComponent(director, "Timeline", entry), "prefab capture");
    Entity other = scene.CreateEntity("Other");
    pass &= Check(PrefabComponentIO::ApplyEntry(other, entry) && other.GetComponent<TimelineComponent>().tracks.size() == 3,
                  "prefab apply");

    if (!pass) {
        std::cerr << "TimelineTests failed.\n";
        return 1;
    }
    std::cout << "TimelineTests passed.\n";
    return 0;
}

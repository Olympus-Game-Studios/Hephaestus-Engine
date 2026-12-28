// Cinematics: camera cuts and blends, shots, titles and subtitles, the overlay, audio tracks, and the runtime
// player (input ownership, pause, seek, skip ending as watching does, next and skip scenes, trigger starts).

#include "Animation/AnimationEditing.h"
#include "Animation/AnimationLibrary.h"
#include "Animation/SequencePlayer.h"
#include "Animation/Timeline.h"
#include "Audio/AudioEngine.h"
#include "Input/InputSystem.h"
#include "Scene/ActiveCameraSync.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/PrefabComponentIO.h"
#include "Scene/PrefabOverrideSystem.h"
#include "Scene/SceneSerializer.h"
#include "Scene/Scene.h"
#include "UI/HephaestusUI/CinematicOverlay.h"
#include "UI/HephaestusUI/UIRenderer.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <thread>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace Hephaestus;
namespace fs = std::filesystem;

namespace {

bool Check(bool condition, const std::string& message)
{
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

bool Near(double a, double b, double eps = 1e-4) { return std::fabs(a - b) <= eps; }

void WriteU32(std::ofstream& out, uint32_t value) { out.write(reinterpret_cast<const char*>(&value), 4); }
void WriteU16(std::ofstream& out, uint16_t value) { out.write(reinterpret_cast<const char*>(&value), 2); }

// A 16-bit mono 22.05 kHz tone: silent for the first half, loud for the second, so its waveform is known.
void WriteTone(const fs::path& path, float seconds)
{
    const uint32_t rate = 22050;
    const uint32_t frames = static_cast<uint32_t>(seconds * rate);
    std::ofstream out(path, std::ios::binary);
    out.write("RIFF", 4);
    WriteU32(out, 36 + frames * 2);
    out.write("WAVEfmt ", 8);
    WriteU32(out, 16);
    WriteU16(out, 1);
    WriteU16(out, 1);
    WriteU32(out, rate);
    WriteU32(out, rate * 2);
    WriteU16(out, 2);
    WriteU16(out, 16);
    out.write("data", 4);
    WriteU32(out, frames * 2);
    for (uint32_t i = 0; i < frames; ++i) {
        const double amplitude = i < frames / 2 ? 0.0 : 16000.0;
        WriteU16(out, static_cast<uint16_t>(static_cast<int16_t>(amplitude * std::sin(2.0 * 3.14159265 * 440.0 * i / rate))));
    }
}

Entity Camera(Scene& scene, const char* name, Vec3 position, float yawDegrees, float fov)
{
    Entity e = scene.CreateEntity(name);
    auto& camera = e.AddComponent<CameraComponent>();
    camera.fov = fov;
    auto& t = e.GetComponent<TransformComponent>();
    t.position = position;
    t.rotation = Vec3(0.0f, yawDegrees * 3.14159265f / 180.0f, 0.0f);
    return e;
}

BindingSlot Slot(const char* name)
{
    BindingSlot s;
    s.name = name;
    return s;
}

// Two cameras, a cut to the first at 0, a 1 s blend to the second at 2.
AnimationAsset CutSequence()
{
    AnimationAsset seq{AnimationAssetKind::Sequence};
    seq.duration = 6.0;
    seq.bindings = {Slot("CamA"), Slot("CamB")};
    AnimationTrack cuts;
    cuts.kind = AnimationTrackKind::CameraCut;
    cuts.cuts = {{1.0, 0, 0.0}, {2.0, 1, 1.0}};
    seq.tracks.push_back(cuts);
    return seq;
}

bool TestSerialization()
{
    bool ok = true;
    AnimationAsset seq = CutSequence();
    seq.letterbox = 2.39f;
    seq.nextScene = "assets/scenes/Gameplay.hescene";
    seq.skipScene = "assets/scenes/Gameplay.hescene";
    AnimationTrack audio;
    audio.kind = AnimationTrackKind::Audio;
    AudioSection s;
    s.time = 0.5;
    s.length = 3.0;
    s.sound = "assets/audio/theme.wav";
    s.trimIn = 1.25;
    s.volume = 0.8f;
    s.fadeIn = 0.5;
    s.fadeOut = 1.0;
    s.master = true;
    s.subtitle = "Captain's log";
    s.speaker = "Janeway";
    audio.audio.push_back(s);
    audio.curves[0].SetKey(0.0, 1.0f);
    audio.curves[0].SetKey(4.0, 0.25f);
    seq.tracks.push_back(audio);
    AnimationTrack titles;
    titles.kind = AnimationTrackKind::Title;
    TitleSection t;
    t.time = 1.0;
    t.text = "STAR TREK\nVOYAGER";
    t.style = TitleStyle::Credits;
    t.colour = 0xFFCC00FFu;
    t.size = 60.0f;
    titles.titles.push_back(t);
    seq.tracks.push_back(titles);
    AnimationTrack shots;
    shots.kind = AnimationTrackKind::Shots;
    AnimationSection shot;
    shot.time = 0.0;
    shot.length = 2.0;
    shot.clipPath = "assets/cine/ShotA.hesequence";
    shot.takes = {"assets/cine/ShotA.hesequence", "assets/cine/ShotA_take2.hesequence"};
    shots.sections.push_back(shot);
    seq.tracks.push_back(shots);
    AnimationTrack events;
    events.kind = AnimationTrackKind::Event;
    events.events.push_back({3.0, "OpenDoors", false, true});
    seq.tracks.push_back(events);

    AnimationAsset back;
    std::string error;
    ok &= Check(ReadAnimationAsset(WriteAnimationAsset(seq), back, error), "cinematic sequence reads back: " + error);
    ok &= Check(back.tracks.size() == seq.tracks.size(), "every cinematic track is kept");
    ok &= Check(Near(back.letterbox, 2.39f, 1e-6) && back.nextScene == seq.nextScene && back.skipScene == seq.skipScene,
                "letterbox and scene chain are kept");
    if (back.tracks.size() == 5) {
        ok &= Check(back.tracks[0].cuts.size() == 2 && back.tracks[0].cuts[1].camera == 1 && Near(back.tracks[0].cuts[1].blend, 1.0),
                    "cuts and blends are kept");
        const AudioSection& a = back.tracks[1].audio.at(0);
        ok &= Check(a.sound == s.sound && Near(a.trimIn, 1.25) && Near(a.volume, 0.8) && a.master && a.subtitle == s.subtitle &&
                        a.speaker == s.speaker && Near(a.fadeOut, 1.0),
                    "sound sections are kept");
        ok &= Check(back.tracks[1].curves[0].keys.size() == 2, "volume automation is kept");
        const TitleSection& b = back.tracks[2].titles.at(0);
        ok &= Check(b.text == t.text && b.style == TitleStyle::Credits && b.colour == t.colour && Near(b.size, 60.0), "titles are kept");
        ok &= Check(back.tracks[3].sections.at(0).takes.size() == 2, "shot takes are kept");
        ok &= Check(back.tracks[4].events.at(0).essential, "essential events are kept");
    }
    // A cut to a slot that does not exist is refused.
    AnimationAsset bad = CutSequence();
    bad.tracks[0].cuts.push_back({3.0, 7, 0.0});
    ok &= Check(!ReadAnimationAsset(WriteAnimationAsset(bad), back, error), "a cut to a missing slot is refused");

    // The Timeline's cinematic settings survive the scene/prefab component round trip.
    Scene scene;
    Entity director = scene.CreateEntity("Director");
    auto& timeline = director.AddComponent<TimelineComponent>();
    timeline.blockInput = true;
    timeline.skippable = true;
    timeline.startTrigger = "BridgeDoor";
    timeline.sequence.letterbox = 1.85f;
    PrefabComponentEntry entry;
    ok &= Check(PrefabComponentIO::CaptureComponent(director, "Timeline", entry), "timeline captured");
    Scene other;
    Entity copy = other.CreateEntity("Copy");
    PrefabComponentIO::ApplyComponentJson(copy, "Timeline", entry.data, true);
    const auto* read = copy.HasComponent<TimelineComponent>() ? &copy.GetComponent<TimelineComponent>() : nullptr;
    ok &= Check(read && read->blockInput && read->skippable && read->startTrigger == "BridgeDoor" && Near(read->sequence.letterbox, 1.85f, 1e-6),
                "timeline cinematic settings round trip");
    return ok;
}

bool TestCameraCuts()
{
    bool ok = true;
    Scene scene;
    Entity director = scene.CreateEntity("Director");
    Entity gameplay = Camera(scene, "Player", Vec3(0, 0, 0), 0.0f, 90.0f);
    gameplay.GetComponent<CameraComponent>().isActive = true;
    Entity a = Camera(scene, "CamA", Vec3(10, 0, 0), 0.0f, 40.0f);
    Entity b = Camera(scene, "CamB", Vec3(20, 0, 0), 90.0f, 60.0f);
    const AnimationAsset seq = CutSequence();
    std::vector<SequenceRestValue> rest;

    SequencePlayer::Apply(scene, director, seq, 0.5, rest, false);
    ok &= Check(!GetCinematicCamera(scene), "before the first cut the game's camera keeps the view");
    ok &= Check(TryReadActiveCameraView(scene)->entity == static_cast<entt::entity>(gameplay), "the gameplay camera is seen");

    SequencePlayer::Apply(scene, director, seq, 1.5, rest, false);
    auto view = TryReadActiveCameraView(scene);
    ok &= Check(view && view->entity == static_cast<entt::entity>(a) && Near(view->position.x, 10.0) && Near(view->fovDegrees, 40.0),
                "a cut gives the view to its camera");
    ok &= Check(gameplay.GetComponent<CameraComponent>().isActive, "gameplay cameras are not changed by a cut");

    SequencePlayer::Apply(scene, director, seq, 2.5, rest, false);
    view = TryReadActiveCameraView(scene);
    // Half way through a smoothstep blend is half way.
    ok &= Check(view && Near(view->position.x, 15.0, 1e-3) && Near(view->fovDegrees, 50.0, 1e-3), "a blend moves between the views");
    SequencePlayer::Apply(scene, director, seq, 3.5, rest, false);
    view = TryReadActiveCameraView(scene);
    ok &= Check(view && view->entity == static_cast<entt::entity>(b) && Near(view->position.x, 20.0), "after the blend the view is the new camera's");

    // Scrubbing back before the first cut gives the view back.
    SequencePlayer::Apply(scene, director, seq, 0.2, rest, false);
    ok &= Check(!GetCinematicCamera(scene), "scrubbing before the first cut releases the view");

    // The editor preview releases it too.
    AnimationPreview preview;
    preview.Apply(scene, director, seq, 1.5);
    ok &= Check(GetCinematicCamera(scene) != nullptr, "the preview shows the cut camera");
    preview.Restore(scene);
    ok &= Check(!GetCinematicCamera(scene), "ending the preview gives the view back");
    return ok;
}

bool TestShots()
{
    bool ok = true;
    const fs::path dir = fs::temp_directory_path() / "HephaestusCinematicTests";
    fs::create_directories(dir / "assets");
    AnimationLibrary::SetProjectRoot(dir);
    // A shot that dims the lamp and cuts to its own camera.
    AnimationAsset shot{AnimationAssetKind::Sequence};
    shot.duration = 2.0;
    shot.bindings = {Slot("Lamp"), Slot("CamB")};
    AnimationTrack dim;
    dim.kind = AnimationTrackKind::Property;
    dim.property = "Light.intensity";
    dim.curves[0].SetKey(0.0, 0.0f, CurveInterpolation::Linear);
    dim.curves[0].SetKey(2.0, 2.0f, CurveInterpolation::Linear);
    shot.tracks.push_back(dim);
    AnimationTrack cut;
    cut.kind = AnimationTrackKind::CameraCut;
    cut.cuts = {{0.0, 1, 0.0}};
    shot.tracks.push_back(cut);
    AnimationTrack shotTitle;
    shotTitle.kind = AnimationTrackKind::Title;
    TitleSection t;
    t.time = 0.0;
    t.length = 2.0;
    t.text = "Inside the shot";
    t.fadeIn = t.fadeOut = 0.0;
    shotTitle.titles.push_back(t);
    shot.tracks.push_back(shotTitle);
    std::string error;
    ok &= Check(AnimationLibrary::Save("assets/ShotA.hesequence", shot, error), "shot saved: " + error);

    Scene scene;
    Entity director = scene.CreateEntity("Director");
    Entity lamp = scene.CreateEntity("Lamp");
    lamp.AddComponent<LightComponent>().intensity = 5.0f;
    Camera(scene, "CamA", Vec3(10, 0, 0), 0.0f, 40.0f);
    Entity camB = Camera(scene, "CamB", Vec3(20, 0, 0), 0.0f, 60.0f);

    AnimationAsset master{AnimationAssetKind::Sequence};
    master.duration = 6.0;
    master.bindings = {Slot("CamA")};
    AnimationTrack cuts;
    cuts.kind = AnimationTrackKind::CameraCut;
    cuts.cuts = {{0.0, 0, 0.0}};
    master.tracks.push_back(cuts);
    AnimationTrack shots;
    shots.kind = AnimationTrackKind::Shots;
    AnimationSection s;
    s.time = 2.0;
    s.length = 2.0;
    s.clipPath = "assets/ShotA.hesequence";
    shots.sections.push_back(s);
    master.tracks.push_back(shots);

    std::vector<SequenceRestValue> rest;
    auto intensity = [&]() { return lamp.GetComponent<LightComponent>().intensity; };
    SequencePlayer::Apply(scene, director, master, 1.0, rest, false);
    ok &= Check(Near(intensity(), 5.0f), "before the shot its values are the scene's");
    SequencePlayer::Apply(scene, director, master, 3.0, rest, false);
    ok &= Check(Near(intensity(), 1.0f), "the shot's keys play in its own time (1 s in)");
    ok &= Check(GetCinematicCamera(scene) && GetCinematicCamera(scene)->camera == static_cast<entt::entity>(camB),
                "the shot's own cut replaces the sequence's");
    std::vector<ActiveTitle> titles;
    SequencePlayer::CollectTitles(master, 3.0, titles);
    ok &= Check(titles.size() == 1 && titles[0].text == "Inside the shot", "the shot's titles show");
    SequencePlayer::Apply(scene, director, master, 5.0, rest, false);
    ok &= Check(Near(intensity(), 5.0f), "after the shot its changes are undone");
    ok &= Check(GetCinematicCamera(scene) && GetCinematicCamera(scene)->camera != static_cast<entt::entity>(camB),
                "after the shot the sequence's camera is back");

    // Alternate take: switching the shot's file switches what plays.
    AnimationAsset take2 = shot;
    take2.tracks[0].curves[0] = AnimationCurve{};
    take2.tracks[0].curves[0].SetKey(0.0, 9.0f);
    ok &= Check(AnimationLibrary::Save("assets/ShotA_take2.hesequence", take2, error), "take saved");
    master.tracks[1].sections[0].takes = {"assets/ShotA.hesequence", "assets/ShotA_take2.hesequence"};
    master.tracks[1].sections[0].clipPath = "assets/ShotA_take2.hesequence";
    SequencePlayer::Apply(scene, director, master, 3.0, rest, false);
    ok &= Check(Near(intensity(), 9.0f), "the chosen take plays");

    // A shot's events fire in its own time.
    AnimationAsset withEvent = shot;
    AnimationTrack ev;
    ev.kind = AnimationTrackKind::Event;
    ev.events.push_back({0.5, "ShotEvent", false, false});
    withEvent.tracks.push_back(ev);
    ok &= Check(AnimationLibrary::Save("assets/ShotA.hesequence", withEvent, error), "shot with event saved");
    master.tracks[1].sections[0].clipPath = "assets/ShotA.hesequence";
    std::vector<std::string> fired;
    SequencePlayer::FireRange(scene, director, master, 2.0, 2.6, [&](Entity, const std::string& f) { fired.push_back(f); });
    ok &= Check(fired.size() == 1 && fired[0] == "ShotEvent", "a shot's events fire at the sequence time they fall on");
    AnimationLibrary::Clear();
    std::error_code ec;
    fs::remove_all(dir, ec);
    return ok;
}

bool TestTitles()
{
    bool ok = true;
    AnimationAsset seq{AnimationAssetKind::Sequence};
    AnimationTrack titles;
    titles.kind = AnimationTrackKind::Title;
    TitleSection t;
    t.time = 1.0;
    t.length = 4.0;
    t.text = "Stardate 48315.6";
    t.style = TitleStyle::LowerThird;
    t.fadeIn = 1.0;
    t.fadeOut = 1.0;
    titles.titles.push_back(t);
    seq.tracks.push_back(titles);
    AnimationTrack audio;
    audio.kind = AnimationTrackKind::Audio;
    AudioSection line;
    line.time = 2.0;
    line.length = 1.0;
    line.subtitle = "Engage.";
    line.speaker = "Janeway";
    audio.audio.push_back(line);
    seq.tracks.push_back(audio);

    std::vector<ActiveTitle> out;
    SequencePlayer::CollectTitles(seq, 0.5, out);
    ok &= Check(out.empty(), "nothing on screen before a title");
    SequencePlayer::CollectTitles(seq, 1.5, out);
    ok &= Check(out.size() == 1 && Near(out[0].opacity, 0.5) && Near(out[0].x, SequencePlayer::TitleTemplate(TitleStyle::LowerThird).x),
                "a title fades in with its style's layout");
    out.clear();
    SequencePlayer::CollectTitles(seq, 2.5, out);
    ok &= Check(out.size() == 2 && out[1].speaker == "Janeway" && out[1].style == TitleStyle::Subtitle, "dialogue shows its subtitle");
    out.clear();
    SequencePlayer::CollectTitles(seq, 4.5, out);
    ok &= Check(out.size() == 1 && Near(out[0].opacity, 0.5), "a title fades out");
    out.clear();
    SequencePlayer::CollectUpcomingTitles(seq, 0.5, 8.0, out);
    ok &= Check(out.size() == 1 && Near(out[0].opacity, 0.0) && out[0].style == TitleStyle::LowerThird,
                "a title about to show is warmed invisibly");
    out.clear();
    SequencePlayer::CollectUpcomingTitles(seq, 1.5, 8.0, out);
    ok &= Check(out.empty(), "a title already showing is not warmed again");

    // The overlay draws bars for the letterbox and the text, over the game's UI.
    CinematicState state;
    state.letterbox = 2.39f;
    state.titles = {SequencePlayer::TitleTemplate(TitleStyle::Title)};
    state.titles[0].text = "VOYAGER";
    HephaestusUI::UIRenderer renderer;
    HephaestusUI::DrawCinematicOverlay(state, renderer, {1920.0f, 1080.0f});
    int rects = 0, texts = 0;
    float barHeight = 0.0f;
    for (const auto& command : renderer.GetDrawCommands()) {
        if (const auto* r = std::get_if<HephaestusUI::UIDrawRectCommand>(&command)) {
            ++rects;
            barHeight = r->rect.height;
        }
        if (std::get_if<HephaestusUI::UIDrawTextCommand>(&command)) ++texts;
    }
    ok &= Check(rects == 2 && texts == 1, "letterbox bars and the title are drawn");
    ok &= Check(Near(barHeight, (1080.0f - 1920.0f / 2.39f) * 0.5f, 0.01), "bars give the letterbox's picture shape");
    return ok;
}

// A director with a camera cut, a moving prop, essential and ordinary events, titles and a sound.
struct Stage {
    Scene scene;
    Entity director;
    Entity prop;
    std::vector<std::string> fired;
    TimelineEventHandler handler;

    explicit Stage(const std::string& sound = {})
    {
        director = scene.CreateEntity("Director");
        prop = scene.CreateEntity("Door");
        Camera(scene, "CamA", Vec3(10, 0, 0), 0.0f, 40.0f);
        Entity player = Camera(scene, "Player", Vec3(0, 0, 0), 0.0f, 90.0f);
        player.GetComponent<CameraComponent>().isActive = true;
        auto& timeline = director.AddComponent<TimelineComponent>();
        timeline.duration = 4.0f;
        timeline.blockInput = true;
        timeline.skippable = true;
        AnimationAsset& seq = timeline.sequence;
        seq.duration = 4.0;
        seq.letterbox = 2.39f;
        seq.nextScene = "assets/scenes/Bridge.hescene";
        seq.skipScene = "assets/scenes/Gameplay.hescene";
        seq.bindings = {Slot("CamA"), Slot("Door")};
        AnimationTrack cuts;
        cuts.kind = AnimationTrackKind::CameraCut;
        cuts.cuts = {{0.0, 0, 0.0}};
        seq.tracks.push_back(cuts);
        AnimationTrack move;
        move.kind = AnimationTrackKind::Property;
        move.slot = 1;
        move.property = "Transform.position";
        move.curves[0].SetKey(0.0, 0.0f, CurveInterpolation::Linear);
        move.curves[0].SetKey(4.0, 8.0f, CurveInterpolation::Linear);
        seq.tracks.push_back(move);
        AnimationTrack events;
        events.kind = AnimationTrackKind::Event;
        events.slot = 1;
        events.events = {{1.0, "PlayCreak", false, false}, {3.0, "UnlockDoor", false, true}};
        seq.tracks.push_back(events);
        AnimationTrack titles;
        titles.kind = AnimationTrackKind::Title;
        TitleSection t;
        t.time = 0.0;
        t.length = 4.0;
        t.text = "Deck 5";
        t.fadeIn = t.fadeOut = 0.0;
        titles.titles.push_back(t);
        seq.tracks.push_back(titles);
        if (!sound.empty()) {
            AnimationTrack audio;
            audio.kind = AnimationTrackKind::Audio;
            AudioSection s;
            s.time = 0.0;
            s.length = 3.0;
            s.sound = sound;
            s.fadeIn = 1.0;
            audio.audio.push_back(s);
            seq.tracks.push_back(audio);
        }
        handler = [this](Entity, const std::string& f) { fired.push_back(f); };
    }
    TimelineComponent& Timeline() { return director.GetComponent<TimelineComponent>(); }
    float DoorX() { return prop.GetComponent<TransformComponent>().position.x; }
};

bool TestPlayer()
{
    bool ok = true;
    // Watched to the end.
    Stage watched;
    Timeline::Play(watched.Timeline());
    for (int i = 0; i < 10; ++i) Timeline::Tick(watched.scene, 0.5f, watched.handler);
    // Skipped part way.
    Stage skipped;
    Timeline::Play(skipped.Timeline());
    Timeline::Tick(skipped.scene, 0.5f, skipped.handler);
    const CinematicState* state = GetCinematicState(skipped.scene);
    ok &= Check(state && state->blockInput && state->skippable && Near(state->letterbox, 2.39f, 1e-6) && state->titles.size() == 1,
                "a playing cinematic describes itself to the host");
    ok &= Check(GetCinematicCamera(skipped.scene) != nullptr, "a playing cinematic holds the view");
    Timeline::Skip(skipped.Timeline());
    Timeline::Tick(skipped.scene, 0.016f, skipped.handler);

    ok &= Check(Near(watched.DoorX(), 8.0f) && Near(skipped.DoorX(), 8.0f), "skipping ends in the same pose as watching");
    const bool watchedUnlocked = std::find(watched.fired.begin(), watched.fired.end(), "UnlockDoor") != watched.fired.end();
    const bool skippedUnlocked = std::find(skipped.fired.begin(), skipped.fired.end(), "UnlockDoor") != skipped.fired.end();
    ok &= Check(watchedUnlocked && skippedUnlocked, "essential events fire watched or skipped");
    ok &= Check(std::count(skipped.fired.begin(), skipped.fired.end(), "PlayCreak") == 0, "ordinary events are not fired by a skip");
    ok &= Check(!GetCinematicCamera(watched.scene) && !GetCinematicCamera(skipped.scene), "the view is given back either way");
    const CinematicState* afterWatch = GetCinematicState(watched.scene);
    const CinematicState* afterSkip = GetCinematicState(skipped.scene);
    ok &= Check(afterWatch && afterWatch->requestScene == "assets/scenes/Bridge.hescene" && afterWatch->titles.empty() && !afterWatch->blockInput,
                "watching to the end asks for the next scene and releases input and the screen");
    ok &= Check(afterSkip && afterSkip->requestScene == "assets/scenes/Gameplay.hescene", "skipping asks for the skip scene");

    // Pause holds time; resume carries on; seek moves without firing what it passes.
    Stage paused;
    Timeline::Play(paused.Timeline());
    Timeline::Tick(paused.scene, 0.5f, paused.handler);
    Timeline::Pause(paused.Timeline());
    Timeline::Tick(paused.scene, 2.0f, paused.handler);
    ok &= Check(Near(paused.Timeline().time, 0.5f) && GetCinematicState(paused.scene) && GetCinematicCamera(paused.scene),
                "a paused cinematic keeps its time, its view and its screen");
    Timeline::Resume(paused.Timeline());
    Timeline::Tick(paused.scene, 0.25f, paused.handler);
    ok &= Check(Near(paused.Timeline().time, 0.75f), "resume carries on from where it paused");
    Timeline::Seek(paused.Timeline(), 3.5f);
    Timeline::Tick(paused.scene, 0.1f, paused.handler);
    ok &= Check(Near(paused.Timeline().time, 3.6f, 1e-4) && std::count(paused.fired.begin(), paused.fired.end(), "UnlockDoor") == 0,
                "seek jumps without firing the keys it passes");
    Timeline::Stop(paused.Timeline());
    Timeline::Tick(paused.scene, 0.1f, paused.handler);
    ok &= Check(!GetCinematicCamera(paused.scene) && !GetCinematicState(paused.scene), "stopping releases the view and the screen");

    // Starting from a trigger, once.
    Stage triggered;
    triggered.Timeline().startTrigger = "BridgeDoor";
    Entity trigger = triggered.scene.CreateEntity("BridgeDoor");
    Timeline::Tick(triggered.scene, 0.1f, triggered.handler);
    ok &= Check(!triggered.Timeline().playing, "a trigger timeline waits");
    Timeline::NotifyTriggerEntered(triggered.scene, trigger);
    ok &= Check(triggered.Timeline().playing, "entering its trigger starts it");

    // Input: held while it plays, except the skip action; given back after.
    InputSystem input;
    input.SetKeyState(65, true);
    input.SetGameplaySuppressed(true);
    ok &= Check(!input.IsKeyDown(65) && input.IsKeyDownRaw(65) && input.GetAxis("MoveX") == 0.0f, "suppressed input reads nothing");
    input.SetGameplaySuppressed(false);
    ok &= Check(input.IsKeyDown(65), "input comes back");
    return ok;
}

bool TestAudio()
{
    bool ok = true;
    const fs::path dir = fs::temp_directory_path() / "HephaestusCinematicAudio";
    fs::create_directories(dir);
    const fs::path tone = dir / "tone.wav";
    WriteTone(tone, 2.0f);
    std::vector<float> peaks;
    double length = 0.0;
    ok &= Check(AudioEngine::ReadWaveform(tone, 0.1, peaks, length) && Near(length, 2.0, 1e-3) && peaks.size() == 20,
                "the waveform has a peak per window and the sound's length");
    if (peaks.size() == 20) ok &= Check(peaks[2] < 0.01f && peaks[15] > 0.4f, "the waveform follows the sound");

    AudioEngine audio;
    AudioEngine::Options options;
    options.nullDevice = true;
    if (!audio.Initialize(options)) {
        std::cout << "[SKIP] audio engine unavailable\n";
        return ok;
    }
    {
        // The cursor runs at the sound's own rate (a 22.05 kHz file on a 48 kHz mixer), so a master sound is a true clock.
        const auto handle = audio.Play(tone.generic_string(), false, 1.0f);
        const auto begin = std::chrono::steady_clock::now();
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        const float cursor = audio.GetCursorSeconds(handle);
        ok &= Check(std::fabs(cursor - wall) < 0.15, "the sound's cursor keeps real time (" + std::to_string(cursor) + " s after " + std::to_string(wall) + " s)");
        audio.Stop(handle);
    }
    Stage stage(tone.generic_string());
    Timeline::Play(stage.Timeline());
    Timeline::Tick(stage.scene, 0.5f, stage.handler, &audio);
    ok &= Check(stage.Timeline().voices.size() == 1 && audio.IsPlaying(stage.Timeline().voices[0].handle), "a sound plays with the sequence");
    Timeline::Pause(stage.Timeline());
    Timeline::Tick(stage.scene, 0.1f, stage.handler, &audio);
    ok &= Check(stage.Timeline().voices.size() == 1 && stage.Timeline().voices[0].paused, "pausing pauses its sounds");
    Timeline::Resume(stage.Timeline());
    Timeline::Seek(stage.Timeline(), 1.5f);
    Timeline::Tick(stage.scene, 0.05f, stage.handler, &audio);
    ok &= Check(stage.Timeline().voices.size() == 1 && !stage.Timeline().voices[0].paused, "seeking restarts the sound where the picture is");
    if (!stage.Timeline().voices.empty()) {
        const float cursor = audio.GetCursorSeconds(stage.Timeline().voices[0].handle);
        ok &= Check(cursor >= 1.5f && cursor < 1.8f, "the sound follows a seek (" + std::to_string(cursor) + ")");
    }
    Timeline::Seek(stage.Timeline(), 3.2f);
    Timeline::Tick(stage.scene, 0.05f, stage.handler, &audio);
    ok &= Check(stage.Timeline().voices.empty(), "a sound stops when its section ends");
    Timeline::Seek(stage.Timeline(), 0.5f);
    Timeline::Tick(stage.scene, 0.05f, stage.handler, &audio);
    Timeline::Skip(stage.Timeline());
    Timeline::Tick(stage.scene, 0.05f, stage.handler, &audio);
    ok &= Check(stage.Timeline().voices.empty(), "skipping stops its sounds");
    audio.Shutdown();
    std::error_code ec;
    fs::remove_all(dir, ec);
    return ok;
}

bool TestEditing()
{
    bool ok = true;
    // Moving, copying and deleting cuts, sounds and titles go through the shared key edits.
    AnimationAsset seq = CutSequence();
    AnimationTrack audio;
    audio.kind = AnimationTrackKind::Audio;
    audio.audio.push_back({1.0, 2.0, "a.wav"});
    seq.tracks.push_back(audio);
    const auto lanes = AnimationEdit::Lanes(seq.tracks[0]);
    ok &= Check(lanes.size() == 1 && AnimationEdit::LaneTimes(seq.tracks[0], lanes[0]).size() == 2, "cuts are keys");
    AnimationEdit::MoveKeys(seq, {{0, lanes[0], 1}}, 0.5, 0.0f);
    ok &= Check(Near(seq.tracks[0].cuts[1].time, 2.5), "cuts move like keys");
    AnimationEdit::InsertTime(seq, 0.5, 1.0);
    ok &= Check(Near(seq.tracks[1].audio[0].time, 2.0) && Near(seq.tracks[0].cuts[1].time, 3.5), "inserting time moves sounds and cuts");
    AnimationAsset before = seq;
    seq.tracks[1].audio[0].volume = 0.5f;
    ok &= Check(!AnimationEdit::SameTrack(before.tracks[1], seq.tracks[1]), "a changed sound is a changed track (undo sees it)");
    return ok;
}

// A project's cinematic scenes, watched and skipped: what they show and that both end the same way.
bool CheckProjectScenes(const fs::path& project, int count, char** scenes)
{
    bool pass = true;
    AnimationLibrary::SetProjectRoot(project);
    PrefabOverrideSystem::SetProjectRoot(project);
    for (int i = 0; i < count; ++i) {
        const fs::path file = project / scenes[i];
        struct Run {
            Scene scene{"Project"};
            std::vector<std::string> cuts, titles, events;
            std::string requested;
            double seconds = 0.0;
        };
        auto run = [&](Run& r, double skipAt) {
            std::string error;
            if (!SceneSerializer::Deserialize(r.scene, file, error)) return Check(false, "loads " + file.string() + " " + error);
            auto handler = [&](Entity, const std::string& f) { r.events.push_back(f); };
            const double dt = 1.0 / 30.0;
            for (int frame = 0; frame < 30 * 120; ++frame) {
                r.seconds = frame * dt;
                if (skipAt >= 0.0 && std::fabs(r.seconds - skipAt) < dt * 0.5) {
                    for (auto h : r.scene.GetEntitiesWith<TimelineComponent>()) Timeline::Skip(r.scene.GetRegistry().get<TimelineComponent>(h));
                }
                Timeline::Tick(r.scene, static_cast<float>(dt), handler);
                if (std::getenv("CINEMATIC_VERBOSE") && skipAt < 0.0 && frame % 60 == 0) {
                    if (const auto view = TryReadActiveCameraView(r.scene)) {
                        std::cout << "  t=" << r.seconds << " view at (" << view->position.x << ", " << view->position.y << ", " << view->position.z
                                  << ") yaw " << view->yawRadians << " pitch " << view->pitchRadians << " fov " << view->fovDegrees;
                        for (const char* name : {"voyager", "deltaflyer"}) {
                            if (Entity e = r.scene.FindEntityByName(name)) {
                                const Mat4 w = r.scene.GetWorldTransform(e);
                                std::cout << "; " << name << " at (" << w.m[12] << ", " << w.m[13] << ", " << w.m[14] << ")";
                            }
                        }
                        std::cout << '\n';
                    }
                }
                if (const auto* camera = GetCinematicCamera(r.scene)) {
                    const auto* tag = r.scene.GetRegistry().try_get<TagComponent>(camera->camera);
                    const std::string name = tag ? tag->tag : "?";
                    if (r.cuts.empty() || r.cuts.back() != name) r.cuts.push_back(name);
                }
                if (const auto* state = GetCinematicState(r.scene)) {
                    for (const ActiveTitle& t : state->titles) {
                        if (std::find(r.titles.begin(), r.titles.end(), t.text) == r.titles.end()) r.titles.push_back(t.text);
                    }
                    if (!state->requestScene.empty()) {
                        r.requested = state->requestScene;
                        break;
                    }
                }
            }
            return true;
        };
        Run watched, skipped;
        if (!run(watched, -1.0) || !run(skipped, 1.0)) {
            pass = false;
            continue;
        }
        std::cout << scenes[i] << ": " << watched.seconds << " s; cameras";
        for (const auto& c : watched.cuts) std::cout << " > " << c;
        std::cout << "; " << watched.titles.size() << " titles/subtitles; then " << watched.requested << "; skipped at 1 s: then "
                  << skipped.requested << '\n';
        pass &= Check(!watched.cuts.empty(), std::string(scenes[i]) + ": cuts to its cameras");
        pass &= Check(!watched.requested.empty() && !skipped.requested.empty(), std::string(scenes[i]) + ": hands over to a scene");
        // Every bound object ends where watching leaves it.
        for (auto h : watched.scene.GetEntitiesWith<TagComponent, TransformComponent>()) {
            const std::string name = watched.scene.GetRegistry().get<TagComponent>(h).tag;
            Entity other = skipped.scene.FindEntityByName(name);
            if (!other) continue;
            const Vec3 a = watched.scene.GetRegistry().get<TransformComponent>(h).position;
            const Vec3 b = other.GetComponent<TransformComponent>().position;
            pass &= Check(Near(a.x, b.x, 1e-3) && Near(a.y, b.y, 1e-3) && Near(a.z, b.z, 1e-3),
                          std::string(scenes[i]) + ": '" + name + "' ends in the same place watched or skipped");
        }
        bool essentialSame = true;
        for (const std::string& e : skipped.events) essentialSame &= std::find(watched.events.begin(), watched.events.end(), e) != watched.events.end();
        pass &= Check(essentialSame, std::string(scenes[i]) + ": a skip fires only events watching fires");
    }
    return pass;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc > 2) {
        const bool ok = CheckProjectScenes(argv[1], argc - 2, argv + 2);
        std::cout << (ok ? "Project cinematics passed\n" : "Project cinematics FAILED\n");
        return ok ? 0 : 1;
    }
    bool pass = true;
    pass &= TestSerialization();
    pass &= TestCameraCuts();
    pass &= TestShots();
    pass &= TestTitles();
    pass &= TestPlayer();
    pass &= TestAudio();
    pass &= TestEditing();
    std::cout << (pass ? "Cinematic tests passed\n" : "Cinematic tests FAILED\n");
    return pass ? 0 : 1;
}

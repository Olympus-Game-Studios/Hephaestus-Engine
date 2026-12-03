// Motion: curve modifiers (noise, oscillate, drift, stepped, spring) and baking them; paths and Follow Path with
// banking and look-ahead, Look At and Orbit, baking motion; recorded takes turned into keys.

#include "Animation/AnimationEditing.h"
#include "Animation/AnimationEvaluator.h"
#include "Animation/MotionPaths.h"
#include "Animation/SequencePlayer.h"
#include "Scene/ActiveCameraSync.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Scene.h"
#include "Scene/SceneSerializer.h"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

using namespace Hephaestus;

namespace {

bool Check(bool condition, const std::string& message)
{
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

bool Near(double a, double b, double eps = 1e-4) { return std::fabs(a - b) <= eps; }
constexpr double kPi = 3.14159265358979323846;

AnimationCurve Line(double t0, float v0, double t1, float v1)
{
    AnimationCurve c;
    c.SetKey(t0, v0, CurveInterpolation::Linear);
    c.SetKey(t1, v1, CurveInterpolation::Linear);
    return c;
}

// Where an object's +X and +Y point for Euler degrees, through the engine's own transform matrix.
Vec3 Axis(const EulerDegrees& e, Vec3 local)
{
    TransformComponent t;
    t.rotation = Vec3(static_cast<float>(e[0] * kPi / 180.0), static_cast<float>(e[1] * kPi / 180.0), static_cast<float>(e[2] * kPi / 180.0));
    const Vec4 v = Mat4::TransformVec4(t.GetLocalMatrix(), Vec4(local.x, local.y, local.z, 0.0f));
    return Vec3(v.x, v.y, v.z);
}

bool TestModifiers()
{
    bool ok = true;
    AnimationCurve base = Line(0.0, 0.0f, 10.0, 0.0f);

    AnimationCurve osc = base;
    osc.modifiers.push_back({CurveModifierType::Oscillate, 2.0f, 0.5f, 0.0f, 0.5f});
    ok &= Check(Near(osc.Evaluate(0.5), 2.0 * std::sin(kPi * 0.5)) && Near(osc.Evaluate(1.0), 0.0, 1e-5), "oscillate adds a sine");
    ok &= Check(Near(osc.EvaluateKeys(0.5), 0.0), "modifiers leave the keys as keyed");

    AnimationCurve drift = base;
    drift.modifiers.push_back({CurveModifierType::Drift, 0.5f, 1.0f, 0.0f, 0.5f});
    ok &= Check(Near(drift.Evaluate(4.0), 2.0), "drift adds its rate times the time since the first key");

    AnimationCurve noise = base;
    noise.modifiers.push_back({CurveModifierType::Noise, 1.0f, 3.0f, 7.0f, 0.5f});
    float maxStep = 0.0f, maxAbs = 0.0f, a = noise.Evaluate(0.0);
    bool varies = false;
    for (double t = 0.01; t < 5.0; t += 0.01) {
        const float b = noise.Evaluate(t);
        maxStep = std::max(maxStep, std::fabs(b - a));
        maxAbs = std::max(maxAbs, std::fabs(b));
        varies |= std::fabs(b - noise.Evaluate(0.0)) > 0.1f;
        a = b;
    }
    ok &= Check(varies && maxAbs <= 1.0f && maxStep < 0.2f, "noise wanders within its amount, smoothly");
    ok &= Check(Near(noise.Evaluate(2.37), noise.Evaluate(2.37)), "noise is the same every time it is asked");
    AnimationCurve noise2 = base;
    noise2.modifiers.push_back({CurveModifierType::Noise, 1.0f, 3.0f, 8.0f, 0.5f});
    ok &= Check(!Near(noise.Evaluate(1.3), noise2.Evaluate(1.3), 1e-3), "a different phase is a different pattern");

    AnimationCurve stepped = Line(0.0, 0.0f, 1.0, 10.0f);
    stepped.modifiers.push_back({CurveModifierType::Stepped, 0.0f, 4.0f, 0.0f, 0.5f});
    ok &= Check(Near(stepped.Evaluate(0.3), 2.5) && Near(stepped.Evaluate(0.49), 2.5) && Near(stepped.Evaluate(0.5), 5.0),
                "stepped holds the value for each step");

    // A step from 0 to 1 at t=1: an underdamped spring overshoots and settles; a critically damped one does not.
    AnimationCurve step;
    step.SetKey(0.0, 0.0f, CurveInterpolation::Constant);
    step.SetKey(1.0, 1.0f, CurveInterpolation::Constant);
    AnimationCurve wobbly = step, firm = step;
    wobbly.modifiers.push_back({CurveModifierType::Spring, 0.0f, 2.0f, 0.0f, 0.2f});
    firm.modifiers.push_back({CurveModifierType::Spring, 0.0f, 2.0f, 0.0f, 1.0f});
    float peakWobbly = 0.0f, peakFirm = 0.0f;
    for (double t = 1.0; t < 4.0; t += 0.01) {
        peakWobbly = std::max(peakWobbly, wobbly.Evaluate(t));
        peakFirm = std::max(peakFirm, firm.Evaluate(t));
    }
    ok &= Check(peakWobbly > 1.2f && peakFirm <= 1.001f, "a soft spring overshoots, a firm one does not");
    ok &= Check(Near(wobbly.Evaluate(8.0), 1.0, 0.02) && Near(firm.Evaluate(8.0), 1.0, 0.01), "springs settle on the keyed value");
    ok &= Check(Near(wobbly.Evaluate(0.5), 0.0, 1e-4), "a spring at rest stays at rest");

    // Saved and loaded with the asset.
    AnimationAsset asset;
    AnimationTrack track;
    track.property = "Transform.position";
    track.curves[0] = wobbly;
    track.curves[1] = noise;
    asset.tracks.push_back(track);
    AnimationAsset back;
    std::string error;
    ok &= Check(ReadAnimationAsset(WriteAnimationAsset(asset), back, error), "modifiers read back: " + error);
    if (!back.tracks.empty()) {
        ok &= Check(Near(back.tracks[0].curves[0].Evaluate(1.7), wobbly.Evaluate(1.7)) && Near(back.tracks[0].curves[1].Evaluate(1.7), noise.Evaluate(1.7)),
                    "loaded modifiers evaluate the same");
    }
    return ok;
}

bool TestBaking()
{
    bool ok = true;
    AnimationAsset asset;
    asset.duration = 4.0;
    asset.frameRate = 30.0;
    AnimationTrack track;
    track.property = "Transform.position";
    track.curves[0] = Line(0.0, 0.0f, 4.0, 2.0f);
    track.curves[0].modifiers.push_back({CurveModifierType::Noise, 0.3f, 1.5f, 3.0f, 0.5f});
    track.curves[1] = Line(0.0, 1.0f, 4.0, 1.0f);
    track.curves[1].modifiers.push_back({CurveModifierType::Oscillate, 0.5f, 0.75f, 0.0f, 0.5f});
    asset.tracks.push_back(track);
    const AnimationTrack live = asset.tracks[0];
    ok &= Check(AnimationEdit::BakeModifiers(asset, 0, 30.0) == 2, "both modified curves are baked");
    const AnimationTrack& baked = asset.tracks[0];
    ok &= Check(baked.curves[0].modifiers.empty() && baked.curves[0].keys.size() == 121, "a key per frame, no modifiers left");
    double worstOnFrames = 0.0, worstBetween = 0.0;
    for (int f = 0; f <= 120; ++f) {
        const double t = f / 30.0;
        for (int c = 0; c < 2; ++c) {
            worstOnFrames = std::max<double>(worstOnFrames, std::fabs(baked.curves[c].Evaluate(t) - live.curves[c].Evaluate(t)));
            if (f < 120) {
                const double mid = t + 1.0 / 60.0;
                worstBetween = std::max<double>(worstBetween, std::fabs(baked.curves[c].Evaluate(mid) - live.curves[c].Evaluate(mid)));
            }
        }
    }
    ok &= Check(worstOnFrames < 1e-5, "baked keys match the live modifiers on every frame");
    ok &= Check(worstBetween < 5e-3, "and within 5 mm between frames (" + std::to_string(worstBetween) + ")");
    return ok;
}

bool TestRotationModifiers()
{
    bool ok = true;
    AnimationTrack track;
    track.kind = AnimationTrackKind::Rotation;
    track.property = "Transform.rotation";
    for (int c = 0; c < 3; ++c) {
        track.curves[c].SetKey(0.0, 0.0f);
        track.curves[c].SetKey(2.0, c == 1 ? 90.0f : 0.0f);
    }
    const EulerDegrees plain = SampleRotation(track, 1.0);
    track.curves[2].modifiers.push_back({CurveModifierType::Oscillate, 5.0f, 0.25f, 0.0f, 0.5f});
    const EulerDegrees shaken = SampleRotation(track, 1.0);
    ok &= Check(Near(shaken[0], plain[0], 1e-3) && Near(shaken[1], plain[1], 1e-3) && Near(shaken[2], plain[2] + 5.0, 1e-3),
                "a smooth turn keeps its path; the modifier adds on top");
    return ok;
}

bool TestEulerFromAxes()
{
    bool ok = true;
    const Vec3 directions[] = {Vec3(1, 0, 0), Vec3(0, 0, 1), Vec3(-1, 0, 0), Vec3(0.6f, 0.6f, -0.52915f), Vec3(0, -1, 0.001f)};
    for (const Vec3& d : directions) {
        const Vec3 f = vnorm(d);
        const float fa[3] = {f.x, f.y, f.z}, ua[3] = {0.0f, 1.0f, 0.0f};
        const EulerDegrees e = EulerFromAxes(fa, ua, {0, 0, 0});
        const Vec3 x = Axis(e, Vec3(1, 0, 0)), y = Axis(e, Vec3(0, 1, 0));
        ok &= Check(vlen(vsub(x, f)) < 1e-3f, "+X turns to the forward direction");
        if (std::fabs(f.y) < 0.9f) ok &= Check(y.y > 0.0f, "+Y stays up");
    }
    return ok;
}

// A path entity with points as children.
Entity MakePath(Scene& scene, const std::vector<Vec3>& points, bool closed = false)
{
    Entity path = scene.CreateEntity("Path");
    path.AddComponent<PathComponent>().closed = closed;
    int i = 0;
    for (const Vec3& p : points) {
        Entity point = scene.CreateEntity("P" + std::to_string(i++));
        scene.SetParent(point, path, false);
        point.GetComponent<TransformComponent>().position = p;
    }
    return path;
}

bool TestPaths()
{
    bool ok = true;
    Scene scene;
    Entity path = MakePath(scene, {Vec3(0, 0, 0), Vec3(10, 0, 0), Vec3(20, 0, 10), Vec3(20, 0, 30)});
    SplinePath spline;
    ok &= Check(BuildPathFromEntity(scene, path, spline), "a path is built from its children");
    ok &= Check(vlen(vsub(spline.PositionAt(0.0f), Vec3(0, 0, 0))) < 1e-4f && vlen(vsub(spline.PositionAt(1.0f), Vec3(20, 0, 30))) < 1e-3f,
                "it starts and ends at its first and last points");
    float minStep = 1e9f, maxStep = 0.0f;
    for (int i = 0; i < 100; ++i) {
        const float d = vlen(vsub(spline.PositionAt((i + 1) / 100.0f), spline.PositionAt(i / 100.0f)));
        minStep = std::min(minStep, d);
        maxStep = std::max(maxStep, d);
    }
    ok &= Check(maxStep / minStep < 1.05f, "equal steps of progress are equal distances (constant speed)");
    ok &= Check(spline.Length() > 40.0f && spline.Length() < 50.0f, "its length is measured along the curve");
    // Through every point.
    bool through = true;
    for (const Vec3& p : spline.Points()) {
        float best = 1e9f;
        for (int i = 0; i <= 1000; ++i) best = std::min(best, vlen(vsub(spline.PositionAt(i / 1000.0f), p)));
        through &= best < 0.05f;
    }
    ok &= Check(through, "the curve passes through every point");
    Entity loop = MakePath(scene, {Vec3(0, 0, 0), Vec3(10, 0, 0), Vec3(10, 0, 10), Vec3(0, 0, 10)}, true);
    SplinePath closed;
    BuildPathFromEntity(scene, loop, closed);
    ok &= Check(vlen(vsub(closed.PositionAt(1.0f), closed.PositionAt(0.0f))) < 1e-3f, "a closed path ends where it starts");

    // Saved with the scene.
    const std::string text = SceneSerializer(scene).SerializeToString();
    Scene loaded;
    ok &= Check(SceneSerializer::DeserializeFromString(loaded, text), "scene with paths loads");
    int closedPaths = 0, paths = 0;
    for (auto h : loaded.GetEntitiesWith<PathComponent>()) {
        ++paths;
        closedPaths += loaded.GetRegistry().get<PathComponent>(h).closed ? 1 : 0;
    }
    ok &= Check(paths == 2 && closedPaths == 1, "paths and their closed setting are saved");
    return ok;
}

BindingSlot Slot(const char* name)
{
    BindingSlot s;
    s.name = name;
    return s;
}

bool TestFollowPath()
{
    bool ok = true;
    Scene scene;
    Entity director = scene.CreateEntity("Director");
    Entity ship = scene.CreateEntity("Ship");
    // A long left turn: along +X, then curving towards -Z.
    MakePath(scene, {Vec3(0, 0, 0), Vec3(50, 0, 0), Vec3(80, 0, -20), Vec3(90, 0, -60)});
    AnimationAsset seq{AnimationAssetKind::Sequence};
    seq.duration = 10.0;
    seq.bindings = {Slot("Ship"), Slot("Path")};
    AnimationTrack motion;
    motion.kind = AnimationTrackKind::Motion;
    motion.slot = 0;
    motion.motion.kind = MotionKind::FollowPath;
    motion.motion.target = 1;
    motion.curves[0] = Line(0.0, 0.0f, 10.0, 1.0f);
    seq.tracks.push_back(motion);
    std::vector<SequenceRestValue> rest;
    auto& t = ship.GetComponent<TransformComponent>();
    auto euler = [&]() { return EulerDegrees{static_cast<float>(t.rotation.x * 180.0 / kPi), static_cast<float>(t.rotation.y * 180.0 / kPi),
                                             static_cast<float>(t.rotation.z * 180.0 / kPi)}; };
    SequencePlayer::Apply(scene, director, seq, 0.0, rest, false);
    ok &= Check(vlen(t.position) < 1e-3f, "at the start it is on the first point");
    SequencePlayer::Apply(scene, director, seq, 10.0, rest, false);
    ok &= Check(vlen(vsub(t.position, Vec3(90, 0, -60))) < 1e-2f, "at the end it is on the last point");
    SequencePlayer::Apply(scene, director, seq, 2.0, rest, false);
    SplinePath spline;
    BuildPathFromEntity(scene, scene.FindEntityByName("Path"), spline);
    ok &= Check(vlen(vsub(Axis(euler(), Vec3(1, 0, 0)), spline.TangentAt(0.2f))) < 0.02f, "it faces the way it travels");
    const float flatRoll = Axis(euler(), Vec3(0, 1, 0)).y;

    // Banking: in the turn it leans; a left turn (towards -Z from +X is a right turn here) leans into it.
    seq.tracks[0].motion.bank = 1.0f;
    SequencePlayer::Apply(scene, director, seq, 6.5, rest, false);
    const Vec3 up = Axis(euler(), Vec3(0, 1, 0));
    const Vec3 forward = Axis(euler(), Vec3(1, 0, 0));
    const Vec3 inward = vnorm(vsub(spline.TangentAt(0.7f), spline.TangentAt(0.6f)));
    ok &= Check(flatRoll > 0.99f && up.y < 0.995f, "it leans in the turn");
    ok &= Check(vdot(up, inward) > 0.0f, "towards the inside of the turn");
    ok &= Check(vlen(vsub(forward, spline.TangentAt(0.65f))) < 0.05f, "while still facing the way it goes");

    // Look-ahead faces a point further along; offset moves it off the path.
    seq.tracks[0].motion.bank = 0.0f;
    seq.tracks[0].motion.lookAhead = 0.2f;
    SequencePlayer::Apply(scene, director, seq, 5.0, rest, false);
    const Vec3 toAhead = vnorm(vsub(spline.PositionAt(0.7f), spline.PositionAt(0.5f)));
    ok &= Check(vlen(vsub(Axis(euler(), Vec3(1, 0, 0)), toAhead)) < 0.02f, "with look-ahead it faces further along the path");
    seq.tracks[0].motion.lookAhead = 0.0f;
    seq.tracks[0].motion.offset = {0.0f, 3.0f, 0.0f};
    SequencePlayer::Apply(scene, director, seq, 0.0, rest, false);
    ok &= Check(Near(t.position.y, 3.0, 1e-3), "an offset lifts it off the path");
    seq.tracks[0].motion.offset = {0.0f, 0.0f, 0.0f};

    // Looping: progress past the end starts the path again.
    seq.tracks[0].curves[0] = Line(0.0, 0.0f, 10.0, 2.0f);
    seq.tracks[0].motion.loop = true;
    SequencePlayer::Apply(scene, director, seq, 7.5, rest, false);
    ok &= Check(vlen(vsub(t.position, spline.PositionAt(0.5f))) < 1e-2f, "a looping path starts again");

    // Baked motion matches the live motion on every frame.
    seq.tracks[0].curves[0] = Line(0.0, 0.0f, 10.0, 1.0f);
    seq.tracks[0].motion.loop = false;
    seq.tracks[0].motion.bank = 0.6f;
    AnimationAsset baked = seq;
    std::string error;
    ok &= Check(AnimationEdit::BakeMotion(baked, scene, director, 0, 30.0, 0.0, 10.0, error), "motion bakes: " + error);
    double worst = 0.0;
    for (int f = 0; f <= 300; f += 7) {
        const double time = f / 30.0;
        SequencePlayer::Apply(scene, director, seq, time, rest, false);
        const Vec3 livePos = t.position;
        const Vec3 liveX = Axis(euler(), Vec3(1, 0, 0)), liveY = Axis(euler(), Vec3(0, 1, 0));
        SequencePlayer::Apply(scene, director, baked, time, rest, false);
        worst = std::max<double>(worst, vlen(vsub(livePos, t.position)));
        worst = std::max<double>(worst, vlen(vsub(liveX, Axis(euler(), Vec3(1, 0, 0)))));
        worst = std::max<double>(worst, vlen(vsub(liveY, Axis(euler(), Vec3(0, 1, 0)))));
    }
    ok &= Check(worst < 1e-3, "baked position and facing match the live motion (" + std::to_string(worst) + ")");
    bool hasMotion = false;
    for (const AnimationTrack& track : baked.tracks) hasMotion |= track.kind == AnimationTrackKind::Motion;
    ok &= Check(!hasMotion, "baking replaces the motion track with keys");
    return ok;
}

bool TestLookAtAndOrbit()
{
    bool ok = true;
    Scene scene;
    Entity director = scene.CreateEntity("Director");
    Entity camera = scene.CreateEntity("Cam");
    camera.AddComponent<CameraComponent>();
    camera.GetComponent<TransformComponent>().position = Vec3(0, 5, 0);
    Entity target = scene.CreateEntity("Target");
    target.GetComponent<TransformComponent>().position = Vec3(10, 0, 10);
    AnimationAsset seq{AnimationAssetKind::Sequence};
    seq.bindings = {Slot("Cam"), Slot("Target")};
    AnimationTrack look;
    look.kind = AnimationTrackKind::Motion;
    look.motion.kind = MotionKind::LookAt;
    look.motion.target = 1;
    seq.tracks.push_back(look);
    std::vector<SequenceRestValue> rest;
    SequencePlayer::Apply(scene, director, seq, 0.0, rest, false);
    ActiveCameraView view;
    TryMakeCameraView(scene, camera, view);
    const Vec3 forward(std::cos(view.yawRadians) * std::cos(view.pitchRadians), std::sin(view.pitchRadians),
                       std::sin(view.yawRadians) * std::cos(view.pitchRadians));
    ok &= Check(vlen(vsub(forward, vnorm(Vec3(10, -5, 10)))) < 1e-3f, "a camera looking at an object sees it in the middle");

    AnimationTrack orbit;
    orbit.kind = AnimationTrackKind::Motion;
    orbit.motion.kind = MotionKind::Orbit;
    orbit.motion.target = 1;
    orbit.motion.radius = 8.0f;
    orbit.motion.height = 2.0f;
    orbit.curves[0] = Line(0.0, 0.0f, 4.0, 360.0f);
    seq.tracks = {orbit};
    for (double t : {0.0, 1.0, 2.5}) {
        SequencePlayer::Apply(scene, director, seq, t, rest, false);
        const Vec3 p = camera.GetComponent<TransformComponent>().position;
        const Vec3 d = vsub(p, Vec3(10, 0, 10));
        ok &= Check(Near(std::sqrt(d.x * d.x + d.z * d.z), 8.0, 1e-3) && Near(d.y, 2.0, 1e-3), "an orbit keeps its radius and height");
        TryMakeCameraView(scene, camera, view);
        const Vec3 f(std::cos(view.yawRadians) * std::cos(view.pitchRadians), std::sin(view.pitchRadians),
                     std::sin(view.yawRadians) * std::cos(view.pitchRadians));
        ok &= Check(vdot(f, vnorm(vscale(d, -1.0f))) > 0.999f, "and faces the centre");
    }
    SequencePlayer::Apply(scene, director, seq, 1.0, rest, false);
    const Vec3 quarter = vsub(camera.GetComponent<TransformComponent>().position, Vec3(10, 0, 10));
    ok &= Check(Near(quarter.x, 0.0, 1e-3) && Near(quarter.z, 8.0, 1e-3), "a quarter of the way round at a quarter of the time");

    // Chase rig: rides behind and above the target in its own frame, so it follows the target's turns.
    AnimationTrack chase;
    chase.kind = AnimationTrackKind::Motion;
    chase.motion.kind = MotionKind::Chase;
    chase.motion.target = 1;
    chase.motion.offset = {-10.0f, 3.0f, 0.0f};
    seq.tracks = {chase};
    target.GetComponent<TransformComponent>().rotation = Vec3(0.0f, 0.0f, 0.0f);
    SequencePlayer::Apply(scene, director, seq, 0.0, rest, false);
    Vec3 behind = vsub(camera.GetComponent<TransformComponent>().position, Vec3(10, 0, 10));
    ok &= Check(Near(behind.x, -10.0, 1e-3) && Near(behind.y, 3.0, 1e-3) && Near(behind.z, 0.0, 1e-3),
                "a chase camera sits at its offset in the target's frame");
    target.GetComponent<TransformComponent>().rotation = Vec3(0.0f, 1.5707963f, 0.0f); // the target turns 90 degrees
    SequencePlayer::Apply(scene, director, seq, 0.0, rest, false);
    behind = vsub(camera.GetComponent<TransformComponent>().position, Vec3(10, 0, 10));
    ok &= Check(Near(vlen(Vec3(behind.x, 0.0f, behind.z)), 10.0, 1e-3) && Near(behind.y, 3.0, 1e-3) && std::fabs(behind.x) < 1e-3f,
                "and swings round with the target's turn");
    TryMakeCameraView(scene, camera, view);
    const Vec3 aim(std::cos(view.yawRadians) * std::cos(view.pitchRadians), std::sin(view.pitchRadians),
                   std::sin(view.yawRadians) * std::cos(view.pitchRadians));
    ok &= Check(vdot(aim, vnorm(vscale(behind, -1.0f))) > 0.999f, "while looking at it");
    return ok;
}

// Motion reads where things are in the frame it is evaluated: a path inside a set that this frame scales up from 0
// (shown from this shot on), and a camera looking at the ship that a path moves in the same frame.
bool TestMotionSeesThisFrame()
{
    bool ok = true;
    Scene scene;
    Entity director = scene.CreateEntity("Director");
    Entity set = scene.CreateEntity("Set");
    set.GetComponent<TransformComponent>().position = Vec3(1000, 0, 0);
    set.GetComponent<TransformComponent>().scale = Vec3(0, 0, 0); // hidden until the sequence shows it
    Entity path = MakePath(scene, {Vec3(0, 0, 0), Vec3(100, 0, 0)});
    scene.SetParent(path, set, false);
    Entity ship = scene.CreateEntity("Ship");
    Entity camera = scene.CreateEntity("Cam");
    camera.GetComponent<TransformComponent>().position = Vec3(1050, 0, 50);
    AnimationAsset seq{AnimationAssetKind::Sequence};
    seq.duration = 10.0;
    seq.bindings = {Slot("Ship"), Slot("Path"), Slot("Set"), Slot("Cam")};
    AnimationTrack show;
    show.kind = AnimationTrackKind::Property;
    show.slot = 2;
    show.property = "Transform.scale";
    for (int i = 0; i < 3; ++i) show.curves[i].SetKey(0.0, 1.0f, CurveInterpolation::Constant);
    seq.tracks.push_back(show);
    AnimationTrack follow;
    follow.kind = AnimationTrackKind::Motion;
    follow.slot = 0;
    follow.motion.kind = MotionKind::FollowPath;
    follow.motion.target = 1;
    follow.curves[0] = Line(0.0, 0.0f, 10.0, 1.0f);
    seq.tracks.push_back(follow);
    AnimationTrack look;
    look.kind = AnimationTrackKind::Motion;
    look.slot = 3;
    look.motion.kind = MotionKind::LookAt;
    look.motion.target = 0;
    seq.tracks.push_back(look);
    std::vector<SequenceRestValue> rest;
    SequencePlayer::Apply(scene, director, seq, 5.0, rest, false);
    const Vec3 at = ship.GetComponent<TransformComponent>().position;
    ok &= Check(vlen(vsub(at, Vec3(1050, 0, 0))) < 1e-2f, "on the path the first time its set is shown (not at the set's origin)");
    const Vec3 r = camera.GetComponent<TransformComponent>().rotation;
    const float yaw = r.y * 180.0f / static_cast<float>(kPi);
    ok &= Check(std::fabs(std::fabs(yaw) - 90.0f) < 1.0f, "the camera looks at where the ship is this frame (yaw " + std::to_string(yaw) + ")");
    return ok;
}

bool TestRecording()
{
    bool ok = true;
    AnimationAsset asset{AnimationAssetKind::Sequence};
    asset.bindings = {Slot("Ship")};
    AnimationEdit::RecordedChannel moved, still;
    moved.property = "Transform.position";
    still.property = "Transform.scale";
    for (int i = 0; i <= 90; ++i) {
        const double t = 1.0 + i / 30.0;
        // A sine with a little hand shake on X; Y and Z still.
        const float shake = (i % 2 ? 0.01f : -0.01f);
        moved.samples.push_back({t, {static_cast<float>(std::sin(t * 2.0)) + shake, 1.0f, 0.0f, 0.0f}});
        still.samples.push_back({t, {1.0f, 1.0f, 1.0f, 0.0f}});
    }
    std::string error;
    ok &= Check(!AnimationEdit::ApplyRecording(asset, 0, still, 0.3f, 0.01f, error).has_value(), "an unchanged property makes no keys");
    const auto track = AnimationEdit::ApplyRecording(asset, 0, moved, 0.3f, 0.01f, error);
    ok &= Check(track.has_value(), "a take becomes a track: " + error);
    if (!track) return false;
    const AnimationCurve& x = asset.tracks[*track].curves[0];
    ok &= Check(x.keys.size() < 40 && x.keys.size() >= 4, "reduced to a handful of keys (" + std::to_string(x.keys.size()) + ")");
    double worst = 0.0;
    for (double t = 1.2; t < 3.8; t += 0.05) worst = std::max(worst, std::fabs(x.Evaluate(t) - std::sin(t * 2.0)));
    ok &= Check(worst < 0.06, "the smoothed keys follow the movement without the shake (" + std::to_string(worst) + ")");
    // A second take over part of the first replaces only that part.
    AnimationEdit::RecordedChannel retake;
    retake.property = "Transform.position";
    for (int i = 0; i <= 30; ++i) retake.samples.push_back({2.0 + i / 30.0, {5.0f, 1.0f, 0.0f, 0.0f + (i == 30 ? 0.0f : 0.0f)}});
    retake.samples.back().second[0] = 5.5f;
    AnimationEdit::ApplyRecording(asset, 0, retake, 0.0f, 0.001f, error);
    ok &= Check(Near(x.Evaluate(2.5), 5.0, 0.05) && Near(x.Evaluate(3.0), 5.5, 0.01) && Near(x.Evaluate(1.2), std::sin(2.4), 0.06), "a retake replaces only its own time");
    return ok;
}

// A position track that faces the way it moves: keyed round a circle, the object turns with it (+X along the way it
// goes, upright) instead of keeping its rotation; it holds its last heading after the last key; it saves.
bool TestFaceTravel()
{
    bool ok = true;
    Scene scene;
    Entity director = scene.CreateEntity("Director");
    Entity ship = scene.CreateEntity("Ship");
    AnimationAsset seq{AnimationAssetKind::Sequence};
    seq.bindings = {Slot("Ship")};
    AnimationTrack position;
    position.property = "Transform.position";
    for (int k = 0; k <= 8; ++k) {
        const double a = k * kPi / 4.0;
        position.curves[0].SetKey(k, static_cast<float>(10.0 * std::cos(a)));
        position.curves[1].SetKey(k, 0.0f);
        position.curves[2].SetKey(k, static_cast<float>(10.0 * std::sin(a)));
    }
    seq.tracks = {position};
    std::vector<SequenceRestValue> rest;
    auto heading = [&](double t) {
        SequencePlayer::Apply(scene, director, seq, t, rest, false);
        const Vec3 r = ship.GetComponent<TransformComponent>().rotation;
        const float k = static_cast<float>(180.0 / kPi);
        return std::pair{Axis({r.x * k, r.y * k, r.z * k}, Vec3(1, 0, 0)), Axis({r.x * k, r.y * k, r.z * k}, Vec3(0, 1, 0))};
    };
    ok &= Check(vlen(vsub(heading(3.0).first, Vec3(1, 0, 0))) < 1e-4f, "a position track keeps the object's rotation unless it faces the way it moves");

    seq.tracks[0].faceTravel = true;
    for (double t : {0.5, 1.5, 2.0, 3.25, 5.0, 6.5}) {
        const auto [forward, up] = heading(t);
        const AnimationTrack& tr = seq.tracks[0];
        auto at = [&](double s) { return Vec3(tr.curves[0].Evaluate(s), tr.curves[1].Evaluate(s), tr.curves[2].Evaluate(s)); };
        const Vec3 travel = vnorm(vsub(at(t + 1e-3), at(t - 1e-3)));
        ok &= Check(vdot(forward, travel) > 0.999f && up.y > 0.999f, "it faces the way it moves, upright, at " + std::to_string(t));
    }
    // A quarter of the way round (at +Z, going towards -X) it faces -X; halfway (at -X, going towards -Z) it faces -Z.
    ok &= Check(vdot(heading(2.0).first, Vec3(-1, 0, 0)) > 0.99f && vdot(heading(4.0).first, Vec3(0, 0, -1)) > 0.99f,
                "going round a circle turns it round with the circle");
    ok &= Check(vdot(heading(12.0).first, heading(7.999).first) > 0.999f, "after the last key it keeps its last heading");

    std::string error;
    AnimationAsset loaded;
    ok &= Check(ReadAnimationAsset(WriteAnimationAsset(seq), loaded, error) && loaded.tracks.size() == 1 && loaded.tracks[0].faceTravel,
                "facing the way it moves saves and loads");
    ok &= Check(!AnimationEdit::SameTrack(seq.tracks[0], position), "facing the way it moves is a change to the track for undo");

    // Smoothing between keys: one smoothing modifier on each keyed curve, set again in place, and removed at 0.
    ok &= Check(AnimationEdit::SetSmoothing(seq, 0, 40.0f) && Near(AnimationEdit::Smoothing(seq.tracks[0]), 40.0), "smoothing is set on a track");
    ok &= Check(AnimationEdit::SetSmoothing(seq, 0, 60.0f) && seq.tracks[0].curves[0].modifiers.size() == 1 &&
                    seq.tracks[0].curves[3].modifiers.empty() && Near(seq.tracks[0].curves[2].modifiers[0].amount, 60.0),
                "smoothing again changes it in place, only on keyed curves");
    ok &= Check(!AnimationEdit::SetSmoothing(seq, 0, 60.0f), "the same smoothing is no change");
    ok &= Check(!Near(seq.tracks[0].curves[0].Evaluate(0.5), position.curves[0].Evaluate(0.5), 1e-3), "smoothing changes the path between keys");
    ok &= Check(AnimationEdit::SetSmoothing(seq, 0, 0.0f) && seq.tracks[0].curves[0].modifiers.empty(), "smoothing 0 removes it");
    return ok;
}

} // namespace

int main()
{
    bool pass = true;
    pass &= TestModifiers();
    pass &= TestBaking();
    pass &= TestRotationModifiers();
    pass &= TestEulerFromAxes();
    pass &= TestPaths();
    pass &= TestFollowPath();
    pass &= TestLookAtAndOrbit();
    pass &= TestFaceTravel();
    pass &= TestMotionSeesThisFrame();
    pass &= TestRecording();
    std::cout << (pass ? "Motion tests passed\n" : "Motion tests FAILED\n");
    return pass ? 0 : 1;
}

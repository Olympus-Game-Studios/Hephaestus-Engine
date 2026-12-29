#include "MotionPaths.h"

#include "../Scene/Components.h"
#include "../Scene/Scene.h"

#include <algorithm>
#include <cmath>

namespace Hephaestus {
namespace {

constexpr int kSamplesPerSegment = 48;
constexpr float kRadToDeg = 57.29577951308232f;

Vec3 Lerp(const Vec3& a, const Vec3& b, float t) { return vadd(a, vscale(vsub(b, a), t)); }

} // namespace

size_t SplinePath::SegmentCount() const
{
    if (m_points.size() < 2) return 0;
    return m_closed ? m_points.size() : m_points.size() - 1;
}

// Centripetal Catmull-Rom (Barry and Goldman's pyramid), which neither overshoots nor loops at uneven spacing.
Vec3 SplinePath::SegmentPoint(size_t segment, float t) const
{
    const size_t n = m_points.size();
    auto at = [&](long i) {
        if (m_closed) return m_points[static_cast<size_t>((i % static_cast<long>(n) + static_cast<long>(n)) % static_cast<long>(n))];
        // Open ends extend the first and last segments straight on.
        if (i < 0) return vsub(vscale(m_points[0], 2.0f), m_points[1]);
        if (i >= static_cast<long>(n)) return vsub(vscale(m_points[n - 1], 2.0f), m_points[n - 2]);
        return m_points[static_cast<size_t>(i)];
    };
    const long i = static_cast<long>(segment);
    const Vec3 p0 = at(i - 1), p1 = at(i), p2 = at(i + 1), p3 = at(i + 2);
    auto knot = [](const Vec3& a, const Vec3& b) { return std::max(1e-4f, std::sqrt(vlen(vsub(b, a)))); };
    const float t0 = 0.0f, t1 = t0 + knot(p0, p1), t2 = t1 + knot(p1, p2), t3 = t2 + knot(p2, p3);
    const float u = t1 + (t2 - t1) * t;
    const Vec3 a1 = Lerp(p0, p1, (u - t0) / (t1 - t0));
    const Vec3 a2 = Lerp(p1, p2, (u - t1) / (t2 - t1));
    const Vec3 a3 = Lerp(p2, p3, (u - t2) / (t3 - t2));
    const Vec3 b1 = Lerp(a1, a2, (u - t0) / (t2 - t0));
    const Vec3 b2 = Lerp(a2, a3, (u - t1) / (t3 - t1));
    return Lerp(b1, b2, (u - t1) / (t2 - t1));
}

void SplinePath::Build(std::vector<Vec3> points, bool closed)
{
    m_points = std::move(points);
    m_closed = closed && m_points.size() >= 3;
    m_arc.clear();
    m_param.clear();
    m_length = 0.0f;
    if (!Valid()) return;
    Vec3 previous = SegmentPoint(0, 0.0f);
    m_arc.push_back(0.0f);
    m_param.push_back(0.0f);
    for (size_t s = 0; s < SegmentCount(); ++s) {
        for (int k = 1; k <= kSamplesPerSegment; ++k) {
            const float t = static_cast<float>(k) / kSamplesPerSegment;
            const Vec3 p = SegmentPoint(s, t);
            m_length += vlen(vsub(p, previous));
            previous = p;
            m_arc.push_back(m_length);
            m_param.push_back(static_cast<float>(s) + t);
        }
    }
}

Vec3 SplinePath::PositionAt(float progress) const
{
    if (!Valid()) return m_points.empty() ? Vec3() : m_points[0];
    const float distance = std::clamp(progress, 0.0f, 1.0f) * m_length;
    const auto it = std::lower_bound(m_arc.begin(), m_arc.end(), distance);
    size_t i = static_cast<size_t>(std::clamp<std::ptrdiff_t>(it - m_arc.begin(), 1, static_cast<std::ptrdiff_t>(m_arc.size()) - 1));
    const float span = m_arc[i] - m_arc[i - 1];
    const float f = span > 0.0f ? (distance - m_arc[i - 1]) / span : 0.0f;
    const float param = m_param[i - 1] + (m_param[i] - m_param[i - 1]) * f;
    const size_t segment = std::min(static_cast<size_t>(param), SegmentCount() - 1);
    return SegmentPoint(segment, param - static_cast<float>(segment));
}

Vec3 SplinePath::TangentAt(float progress) const
{
    const float step = m_length > 0.0f ? std::min(0.01f, 0.05f / m_length) : 0.01f;
    float a = progress - step, b = progress + step;
    if (!m_closed) {
        a = std::max(0.0f, a);
        b = std::min(1.0f, b);
    }
    auto wrap = [&](float p) { return m_closed ? p - std::floor(p) : p; };
    const Vec3 d = vsub(PositionAt(wrap(b)), PositionAt(wrap(a)));
    return vlen(d) > 1e-7f ? vnorm(d) : Vec3(1.0f, 0.0f, 0.0f);
}

bool BuildPathFromEntity(Scene& scene, Entity pathEntity, SplinePath& out, bool local)
{
    if (!pathEntity || !pathEntity.HasComponent<PathComponent>()) return false;
    std::vector<Vec3> points;
    for (Entity child : scene.GetChildren(pathEntity)) {
        if (local) {
            points.push_back(child.GetComponent<TransformComponent>().position);
        } else {
            const Mat4 world = scene.GetWorldTransform(child);
            points.push_back(Vec3(world.m[12], world.m[13], world.m[14]));
        }
    }
    out.Build(std::move(points), pathEntity.GetComponent<PathComponent>().closed);
    return out.Valid();
}

namespace {

// Parent-space direction of a world-space one, and parent-space position of a world-space point.
Vec3 ToParentDirection(Scene& scene, Entity object, const Vec3& world)
{
    Entity parent = scene.GetParent(object);
    if (!parent) return world;
    const Mat4 inverse = Mat4::Invert(scene.GetWorldTransform(parent));
    const Vec4 d = Mat4::TransformVec4(inverse, Vec4(world.x, world.y, world.z, 0.0f));
    return vnorm(Vec3(d.x, d.y, d.z));
}

Vec3 ToParentPoint(Scene& scene, Entity object, const Vec3& world)
{
    Entity parent = scene.GetParent(object);
    if (!parent) return world;
    return Mat4::TransformPoint(Mat4::Invert(scene.GetWorldTransform(parent)), world);
}

Vec3 WorldPosition(Scene& scene, Entity e)
{
    const Mat4 w = scene.GetWorldTransform(e);
    return Vec3(w.m[12], w.m[13], w.m[14]);
}

// Facing `forward` with `up`, leaning `rollDegrees`: as a camera's pitch, yaw and roll, or an object's +X forward.
EulerDegrees Facing(Scene& scene, Entity object, const Vec3& worldForward, const Vec3& worldUp, float rollDegrees,
                    const EulerDegrees& current)
{
    const Vec3 f = ToParentDirection(scene, object, worldForward);
    if (object.HasComponent<CameraComponent>()) {
        // Cameras: rotation.x is pitch, rotation.y yaw, as the camera reads them (ActiveCameraSync).
        const float pitch = std::asin(std::clamp(f.y, -1.0f, 1.0f)) * kRadToDeg;
        const float yaw = std::atan2(f.z, f.x) * kRadToDeg;
        EulerDegrees e{pitch, yaw, rollDegrees};
        // Unwind yaw to the current so a full turn does not spin back.
        e[1] += 360.0f * std::round((current[1] - e[1]) / 360.0f);
        return e;
    }
    // Lean: the up turned about the direction of travel.
    Vec3 up = ToParentDirection(scene, object, worldUp);
    if (rollDegrees != 0.0f) {
        const float r = rollDegrees / kRadToDeg;
        const Vec3 side = vnorm(vcross(f, up));
        up = vadd(vscale(up, std::cos(r)), vscale(side, std::sin(r)));
    }
    const float fa[3] = {f.x, f.y, f.z}, ua[3] = {up.x, up.y, up.z};
    return EulerFromAxes(fa, ua, current);
}

} // namespace

bool TravelDirection(const AnimationTrack& track, double time, Vec3& out)
{
    double first = 0.0, last = 0.0;
    if (!track.KeyRange(first, last) || last <= first) return false;
    auto at = [&](double s) { return Vec3(track.curves[0].Evaluate(s), track.curves[1].Evaluate(s), track.curves[2].Evaluate(s)); };
    const double t = std::clamp(time, first, last);
    const float scale = 1.0f + vlen(at(t));
    for (double h = 1.0 / 240.0;; h *= 4.0) {
        const double a = std::max(first, t - h), b = std::min(last, t + h);
        const Vec3 d = vsub(at(b), at(a));
        if (vlen(d) > 1e-5f * scale) {
            out = vnorm(d);
            return true;
        }
        if (a <= first && b >= last) return false;
    }
}

EulerDegrees FacingAlong(Scene& scene, Entity object, const Vec3& parentForward, const EulerDegrees& current)
{
    Vec3 world = parentForward;
    if (Entity parent = scene.GetParent(object)) {
        const Vec4 d = Mat4::TransformVec4(scene.GetWorldTransform(parent), Vec4(world.x, world.y, world.z, 0.0f));
        world = vnorm(Vec3(d.x, d.y, d.z));
    }
    return Facing(scene, object, world, Vec3(0.0f, 1.0f, 0.0f), 0.0f, current);
}

bool EvaluateMotion(Scene& scene, Entity object, Entity target, const AnimationTrack& track, double time,
                    const EulerDegrees& currentRotation, MotionResult& out)
{
    out = MotionResult{};
    if (!object || !target) return false;
    const MotionSettings& m = track.motion;
    const Vec3 worldUp(0.0f, 1.0f, 0.0f);
    const Vec3 offset(m.offset[0], m.offset[1], m.offset[2]);
    switch (m.kind) {
    case MotionKind::FollowPath: {
        SplinePath path;
        if (!BuildPathFromEntity(scene, target, path, !m.world)) return false;
        float progress = track.curves[0].Empty() ? 0.0f : track.curves[0].Evaluate(time);
        auto place = [&](float p) {
            if (m.loop || path.Closed()) p -= std::floor(p);
            return std::clamp(p, 0.0f, 1.0f);
        };
        progress = place(progress);
        const Vec3 tangent = path.TangentAt(progress);
        // The path's frame at this point: along it, up, and across it.
        const Vec3 across = vlen(vcross(tangent, worldUp)) > 1e-5f ? vnorm(vcross(tangent, worldUp)) : Vec3(0.0f, 0.0f, 1.0f);
        const Vec3 up = vnorm(vcross(across, tangent));
        Vec3 position = path.PositionAt(progress);
        position = vadd(position, vadd(vscale(tangent, offset.x), vadd(vscale(up, offset.y), vscale(across, offset.z))));
        out.setsPosition = true;
        out.position = m.world ? ToParentPoint(scene, object, position) : position;
        if (!m.orient) return true;
        Vec3 facing = tangent;
        if (m.lookAhead > 0.0f) {
            const Vec3 ahead = vsub(path.PositionAt(place(progress + m.lookAhead)), path.PositionAt(progress));
            if (vlen(ahead) > 1e-5f) facing = vnorm(ahead);
        }
        // Banking: lean into the turn as a craft would, by how hard it turns at its speed (tan lean = v^2 k / g).
        float roll = 0.0f;
        if (m.bank > 0.0f && !track.curves[0].Empty()) {
            const double dt = 1.0 / 60.0;
            const float speed = std::fabs(track.curves[0].Evaluate(time + dt) - track.curves[0].Evaluate(time - dt)) / static_cast<float>(2.0 * dt) *
                                path.Length();
            const float ds = std::min(0.02f, 1.0f / std::max(1.0f, path.Length()));
            const Vec3 t0 = path.TangentAt(place(progress - ds)), t1 = path.TangentAt(place(progress + ds));
            const float turn = vlen(vsub(t1, t0)) / std::max(1e-4f, 2.0f * ds * path.Length()); // curvature
            const float side = vcross(t0, t1).y; // positive turning left (towards +Z from +X)
            const float lean = std::atan(speed * speed * turn / 9.81f) * kRadToDeg * std::clamp(m.bank, 0.0f, 1.0f);
            roll = std::clamp(side >= 0.0f ? -lean : lean, -80.0f, 80.0f);
        }
        out.setsRotation = true;
        out.rotation = Facing(scene, object, m.world ? facing : facing, worldUp, roll, currentRotation);
        return true;
    }
    case MotionKind::LookAt: {
        const Vec3 from = WorldPosition(scene, object);
        const Vec3 to = vadd(WorldPosition(scene, target), offset);
        const Vec3 d = vsub(to, from);
        if (vlen(d) < 1e-5f) return false;
        out.setsRotation = true;
        out.rotation = Facing(scene, object, vnorm(d), worldUp, 0.0f, currentRotation);
        return true;
    }
    case MotionKind::Chase: {
        // Ride with the target: the offset is in its own frame (+X forward, Y up, Z across), so the camera stays
        // behind and above it through every turn; look at it (lookAhead metres in front of it).
        const Mat4 frame = scene.GetWorldTransform(target);
        const float* f = frame.m;
        const Vec3 forward = vnorm(Vec3(f[0], f[1], f[2]));
        const Vec3 up = vnorm(Vec3(f[4], f[5], f[6]));
        const Vec3 across = vnorm(Vec3(f[8], f[9], f[10]));
        const Vec3 centre(f[12], f[13], f[14]);
        const Vec3 position = vadd(centre, vadd(vscale(forward, offset.x), vadd(vscale(up, offset.y), vscale(across, offset.z))));
        out.setsPosition = true;
        out.position = ToParentPoint(scene, object, position);
        const Vec3 aim = vsub(vadd(centre, vscale(forward, m.lookAhead)), position);
        if (vlen(aim) > 1e-5f) {
            // bank 0 keeps the horizon level; 1 rolls with the target.
            const Vec3 lean = vnorm(vadd(vscale(worldUp, 1.0f - std::clamp(m.bank, 0.0f, 1.0f)), vscale(up, std::clamp(m.bank, 0.0f, 1.0f))));
            out.setsRotation = true;
            out.rotation = Facing(scene, object, vnorm(aim), vlen(lean) > 1e-5f ? lean : worldUp, 0.0f, currentRotation);
        }
        return true;
    }
    case MotionKind::Orbit: {
        const Vec3 centre = vadd(WorldPosition(scene, target), offset);
        const float angle = (track.curves[0].Empty() ? 0.0f : track.curves[0].Evaluate(time)) / kRadToDeg;
        const Vec3 position = vadd(centre, Vec3(std::cos(angle) * m.radius, m.height, std::sin(angle) * m.radius));
        out.setsPosition = true;
        out.position = ToParentPoint(scene, object, position);
        if (m.orient) {
            const Vec3 d = vsub(centre, position);
            if (vlen(d) > 1e-5f) {
                out.setsRotation = true;
                out.rotation = Facing(scene, object, vnorm(d), worldUp, 0.0f, currentRotation);
            }
        }
        return true;
    }
    }
    return false;
}

} // namespace Hephaestus

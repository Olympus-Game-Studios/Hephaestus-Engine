#include "AnimationEvaluator.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Hephaestus {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kKeyMerge = 5e-4; // as AnimationCurve::SetKey

struct Quat {
    double w = 1.0, x = 0.0, y = 0.0, z = 0.0;
};

Quat Mul(const Quat& a, const Quat& b)
{
    return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
Quat Conj(const Quat& q) { return {q.w, -q.x, -q.y, -q.z}; }
double Dot(const Quat& a, const Quat& b) { return a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z; }
Quat Neg(const Quat& q) { return {-q.w, -q.x, -q.y, -q.z}; }
Quat Normalized(const Quat& q)
{
    const double l = std::sqrt(Dot(q, q));
    return l > 0.0 ? Quat{q.w / l, q.x / l, q.y / l, q.z / l} : Quat{};
}

Quat AxisAngle(double ax, double ay, double az, double radians)
{
    const double s = std::sin(radians * 0.5);
    return {std::cos(radians * 0.5), ax * s, ay * s, az * s};
}

// R = Rx * Ry * Rz, as TransformComponent::GetLocalMatrix.
Quat FromEuler(const EulerDegrees& e)
{
    return Mul(Mul(AxisAngle(1, 0, 0, e[0] * kDegToRad), AxisAngle(0, 1, 0, e[1] * kDegToRad)),
               AxisAngle(0, 0, 1, e[2] * kDegToRad));
}

// Unit quaternion log/exp (vector part times angle) for squad.
Quat Log(const Quat& q)
{
    const double v = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    if (v < 1e-12) return {0, 0, 0, 0};
    const double a = std::atan2(v, q.w) / v;
    return {0, q.x * a, q.y * a, q.z * a};
}
Quat Exp(const Quat& q)
{
    const double a = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
    if (a < 1e-12) return {};
    const double s = std::sin(a) / a;
    return {std::cos(a), q.x * s, q.y * s, q.z * s};
}

Quat Slerp(const Quat& a, Quat b, double t)
{
    double d = Dot(a, b);
    if (d < 0.0) {
        b = Neg(b);
        d = -d;
    }
    if (d > 0.9995) {
        return Normalized({a.w + (b.w - a.w) * t, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t});
    }
    const double theta = std::acos(std::clamp(d, -1.0, 1.0));
    const double s = std::sin(theta);
    const double wa = std::sin((1.0 - t) * theta) / s, wb = std::sin(t * theta) / s;
    return {a.w * wa + b.w * wb, a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb};
}

// Squad's inner control point at q (neighbours already on q's hemisphere).
Quat SquadControl(const Quat& prev, const Quat& q, const Quat& next)
{
    const Quat inv = Conj(q);
    const Quat a = Log(Mul(inv, next)), b = Log(Mul(inv, prev));
    return Mul(q, Exp({0, -(a.x + b.x) * 0.25, -(a.y + b.y) * 0.25, -(a.z + b.z) * 0.25}));
}

double Unwind(double angle, double reference)
{
    return angle + 360.0 * std::round((reference - angle) / 360.0);
}

// Both Euler solutions for q, each unwound to `reference`, keeping the nearer.
EulerDegrees ToEulerNear(const Quat& q, const EulerDegrees& reference)
{
    const double w = q.w, x = q.x, y = q.y, z = q.z;
    // Row-major rotation matrix entries used by R = Rx Ry Rz: R02 = sin b, R12 = -sin a cos b, R22 = cos a cos b,
    // R01 = -cos b sin c, R00 = cos b cos c.
    const double r00 = 1 - 2 * (y * y + z * z), r01 = 2 * (x * y - w * z), r02 = 2 * (x * z + w * y);
    const double r12 = 2 * (y * z - w * x), r22 = 1 - 2 * (x * x + y * y);
    const double r10 = 2 * (x * y + w * z), r11 = 1 - 2 * (x * x + z * z);
    const double rad = 180.0 / kPi;
    const double b = std::asin(std::clamp(r02, -1.0, 1.0));
    double a, c;
    if (std::fabs(r02) > 0.999999) {
        // Gimbal lock: only a + c (or a - c) is defined; keep the reference's Z and solve X.
        c = reference[2] / rad;
        // b = +90: R10, R11 = sin, cos(a + c). b = -90: sin, cos(c - a).
        const double angle = std::atan2(r10, r11);
        a = r02 > 0 ? angle - c : c - angle;
    } else {
        a = std::atan2(-r12, r22);
        c = std::atan2(-r01, r00);
    }
    const EulerDegrees first{static_cast<float>(Unwind(a * rad, reference[0])), static_cast<float>(Unwind(b * rad, reference[1])),
                             static_cast<float>(Unwind(c * rad, reference[2]))};
    const EulerDegrees second{static_cast<float>(Unwind(a * rad + 180.0, reference[0])),
                              static_cast<float>(Unwind(180.0 - b * rad, reference[1])),
                              static_cast<float>(Unwind(c * rad + 180.0, reference[2]))};
    auto distance = [&](const EulerDegrees& e) {
        return std::fabs(e[0] - reference[0]) + std::fabs(e[1] - reference[1]) + std::fabs(e[2] - reference[2]);
    };
    return distance(second) < distance(first) ? second : first;
}

EulerDegrees SampleSpin(const AnimationTrack& track, double time)
{
    return {track.curves[0].Evaluate(time), track.curves[1].Evaluate(time), track.curves[2].Evaluate(time)};
}

EulerDegrees SampleKeyAngles(const AnimationTrack& track, double time)
{
    return {track.curves[0].EvaluateKeys(time), track.curves[1].EvaluateKeys(time), track.curves[2].EvaluateKeys(time)};
}

CurveInterpolation InterpolationAt(const AnimationTrack& track, double time)
{
    for (int axis = 0; axis < 3; ++axis) {
        for (const CurveKey& key : track.curves[axis].keys) {
            if (std::fabs(key.time - time) <= kKeyMerge) return key.interpolation;
        }
    }
    return CurveInterpolation::Cubic;
}

} // namespace

void SampleTrack(const AnimationTrack& track, double time, int channels, AnimValue& out)
{
    const int count = std::clamp(channels, 0, static_cast<int>(track.curves.size()));
    for (int i = 0; i < count; ++i) {
        if (!track.curves[i].Empty()) out[i] = track.curves[i].Evaluate(time);
    }
}

EulerDegrees SampleRotation(const AnimationTrack& track, double time)
{
    const EulerDegrees spin = SampleSpin(track, time);
    if (track.rotationMode == RotationMode::Spin) return spin;

    // Smooth: key times shared by the three curves.
    std::vector<double> times;
    for (int axis = 0; axis < 3; ++axis) {
        for (const CurveKey& key : track.curves[axis].keys) times.push_back(key.time);
    }
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end(), [](double a, double b) { return b - a <= kKeyMerge; }), times.end());
    if (times.size() < 2 || time <= times.front() || time >= times.back()) return spin;

    const size_t n = times.size();
    size_t i = 0;
    while (i + 2 < n && times[i + 1] <= time) ++i;
    const CurveInterpolation interpolation = InterpolationAt(track, times[i]);
    if (interpolation == CurveInterpolation::Constant) return SampleSpin(track, times[i]);

    // Key orientations around the segment, each on the hemisphere of the one before so turns take the short way.
    // Modifiers (noise, shake) are added after the smooth turn, so they never move the keys' orientations.
    auto keyQuat = [&](size_t k) { return FromEuler(SampleKeyAngles(track, times[k])); };
    const Quat q1 = keyQuat(i);
    Quat q2 = keyQuat(i + 1);
    if (Dot(q1, q2) < 0.0) q2 = Neg(q2);
    const double u = (time - times[i]) / (times[i + 1] - times[i]);
    Quat result;
    if (interpolation == CurveInterpolation::Linear) {
        result = Slerp(q1, q2, u);
    } else {
        Quat q0 = i > 0 ? keyQuat(i - 1) : q1;
        if (Dot(q0, q1) < 0.0) q0 = Neg(q0);
        Quat q3 = i + 2 < n ? keyQuat(i + 2) : q2;
        if (Dot(q2, q3) < 0.0) q3 = Neg(q3);
        // Cubic eases in at the first key and out at the last, and keeps moving through keys between.
        const double m0 = i == 0 ? 0.0 : 1.0, m1 = i + 2 == n ? 0.0 : 1.0;
        const double u2 = u * u, u3 = u2 * u;
        const double eased = (u3 - 2 * u2 + u) * m0 + (3 * u2 - 2 * u3) + (u3 - u2) * m1;
        // The end keys are their own control points, so a two-key turn is a plain eased slerp.
        const Quat s1 = i == 0 ? q1 : SquadControl(q0, q1, q2), s2 = i + 2 == n ? q2 : SquadControl(q1, q2, q3);
        result = Slerp(Slerp(q1, q2, eased), Slerp(s1, s2, eased), 2.0 * eased * (1.0 - eased));
    }
    EulerDegrees angles = ToEulerNear(Normalized(result), SampleKeyAngles(track, time));
    for (int axis = 0; axis < 3; ++axis) {
        if (!track.curves[axis].modifiers.empty()) angles[axis] += track.curves[axis].ModifierOffset(time);
    }
    return angles;
}

EulerDegrees BlendRotation(const EulerDegrees& from, const EulerDegrees& to, float weight)
{
    const EulerDegrees straight{from[0] + (to[0] - from[0]) * weight, from[1] + (to[1] - from[1]) * weight,
                                from[2] + (to[2] - from[2]) * weight};
    return ToEulerNear(Normalized(Slerp(FromEuler(from), FromEuler(to), weight)), straight);
}

EulerDegrees EulerFromAxes(const float forward[3], const float up[3], const EulerDegrees& reference)
{
    // Columns of R: where +X, +Y and +Z go. Z = X cross Y keeps it a rotation.
    double fx = forward[0], fy = forward[1], fz = forward[2];
    double ux = up[0], uy = up[1], uz = up[2];
    const double fl = std::sqrt(fx * fx + fy * fy + fz * fz);
    if (fl < 1e-9) return reference;
    fx /= fl, fy /= fl, fz /= fl;
    // Up made perpendicular to forward (Gram-Schmidt), with a fallback when they are parallel.
    double d = ux * fx + uy * fy + uz * fz;
    ux -= d * fx, uy -= d * fy, uz -= d * fz;
    double ul = std::sqrt(ux * ux + uy * uy + uz * uz);
    if (ul < 1e-6) {
        ux = 0, uy = 0, uz = 1;
        d = uz * fz;
        ux -= d * fx, uy -= d * fy, uz -= d * fz;
        ul = std::sqrt(ux * ux + uy * uy + uz * uz);
    }
    ux /= ul, uy /= ul, uz /= ul;
    const double zx = fy * uz - fz * uy, zy = fz * ux - fx * uz, zz = fx * uy - fy * ux;
    // R row-major: [fx ux zx; fy uy zy; fz uz zz]. Quaternion from a rotation matrix (Shepperd).
    const double m00 = fx, m01 = ux, m02 = zx, m10 = fy, m11 = uy, m12 = zy, m20 = fz, m21 = uz, m22 = zz;
    Quat q;
    const double trace = m00 + m11 + m22;
    if (trace > 0.0) {
        const double s = std::sqrt(trace + 1.0) * 2.0;
        q = {0.25 * s, (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s};
    } else if (m00 > m11 && m00 > m22) {
        const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2.0;
        q = {(m21 - m12) / s, 0.25 * s, (m01 + m10) / s, (m02 + m20) / s};
    } else if (m11 > m22) {
        const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2.0;
        q = {(m02 - m20) / s, (m01 + m10) / s, 0.25 * s, (m12 + m21) / s};
    } else {
        const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2.0;
        q = {(m10 - m01) / s, (m02 + m20) / s, (m12 + m21) / s, 0.25 * s};
    }
    return ToEulerNear(Normalized(q), reference);
}

EulerDegrees NearestEquivalentEuler(const EulerDegrees& value, const EulerDegrees& reference)
{
    return ToEulerNear(FromEuler(value), reference);
}

} // namespace Hephaestus

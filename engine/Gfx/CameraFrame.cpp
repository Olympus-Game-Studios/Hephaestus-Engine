#include "CameraFrame.h"

#include <algorithm>
#include <cmath>

namespace Hephaestus {

Vec3 CameraViewForward(float yawRadians, float pitchRadians)
{
    const float cosPitch = std::cos(pitchRadians);
    return Vec3(
        std::cos(yawRadians) * cosPitch,
        std::sin(pitchRadians),
        std::sin(yawRadians) * cosPitch);
}

Mat4 MakeCameraViewFrame(const Vec3& position, float yawRadians, float pitchRadians, float rollRadians)
{
    const Vec3 forward = CameraViewForward(yawRadians, pitchRadians);
    const Vec3 level(-std::sin(yawRadians), 0.0f, std::cos(yawRadians));
    const Vec3 levelUp = vcross(level, forward);
    const float c = std::cos(rollRadians);
    const float s = std::sin(rollRadians);
    const Vec3 up = vsub(vscale(levelUp, c), vscale(level, s));
    const Vec3 right = vadd(vscale(level, c), vscale(levelUp, s));
    Mat4 frame = Mat4::Identity();
    frame.m[0] = forward.x; frame.m[1] = forward.y; frame.m[2] = forward.z;
    frame.m[4] = up.x;      frame.m[5] = up.y;      frame.m[6] = up.z;
    frame.m[8] = right.x;   frame.m[9] = right.y;   frame.m[10] = right.z;
    frame.m[12] = position.x; frame.m[13] = position.y; frame.m[14] = position.z;
    return frame;
}

void MakeCameraViewProjection(const Vec3& position, float yawRadians, float pitchRadians, float rollRadians,
                              bool orthographic, float fovDegrees, float orthoHalfExtent, float aspect, float nearPlane,
                              float farPlane, Mat4& view, Mat4& projection)
{
    constexpr float kDegToRad = 3.1415926535f / 180.0f;
    const Vec3 forward = vnorm(CameraViewForward(yawRadians, pitchRadians));
    const Mat4 frame = MakeCameraViewFrame(position, yawRadians, pitchRadians, rollRadians);
    const Vec3 up = rollRadians == 0.0f ? Vec3(0.0f, 1.0f, 0.0f) : Vec3(frame.m[4], frame.m[5], frame.m[6]);
    view = Mat4::LookAt(position, vadd(position, forward), up);
    if (orthographic) {
        const float halfH = std::max(orthoHalfExtent, 0.01f);
        const float halfW = halfH * aspect;
        projection = Mat4::Orthographic(-halfW, halfW, -halfH, halfH, nearPlane, farPlane);
    } else {
        projection = Mat4::Perspective((fovDegrees > 0.1f ? fovDegrees : 60.0f) * kDegToRad, aspect, nearPlane, farPlane);
    }
}

Ray CameraViewRay(const Mat4& view, const Mat4& projection, float u, float v)
{
    // Clip space y grows downwards (Vulkan), as the view's v does.
    const Mat4 inverse = Mat4::Invert(Mat4::Multiply(projection, view));
    const Vec3 nearPoint = Mat4::TransformPoint(inverse, Vec3(2.0f * u - 1.0f, 2.0f * v - 1.0f, 0.0f));
    const Vec3 farPoint = Mat4::TransformPoint(inverse, Vec3(2.0f * u - 1.0f, 2.0f * v - 1.0f, 1.0f));
    return Ray(nearPoint, vsub(farPoint, nearPoint));
}

Mat4 MakeViewModelFovAdjust(const Mat4& view, float worldFovDegrees, float viewModelFovDegrees)
{
    if (viewModelFovDegrees <= 0.0f || worldFovDegrees <= 0.0f || viewModelFovDegrees == worldFovDegrees) {
        return Mat4::Identity();
    }
    // Projected x and y are the focal length times view-space x and y, so scaling them by the focal ratio
    // is the same as projecting with the view model's field of view.
    constexpr float kDegToRad = 3.1415926535f / 180.0f;
    const float k = std::tan(worldFovDegrees * 0.5f * kDegToRad) / std::tan(viewModelFovDegrees * 0.5f * kDegToRad);
    return Mat4::Multiply(Mat4::Invert(view), Mat4::Multiply(Mat4::Scale(Vec3(k, k, 1.0f)), view));
}

} // namespace Hephaestus

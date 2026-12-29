#include "Gfx/EngineFrameRenderer.h"
#include "Scene/ActiveCameraSync.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Scene.h"

#include <cmath>
#include <iostream>

namespace {

bool Check(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "[FAIL] " << message << '\n';
    }
    return condition;
}

bool Near(float a, float b)
{
    return std::abs(a - b) < 0.001f;
}

bool NearVec(const Vec3& a, const Vec3& b)
{
    return Near(a.x, b.x) && Near(a.y, b.y) && Near(a.z, b.z);
}

Vec3 RenderForward(float yawRadians, float pitchRadians)
{
    const float cosPitch = std::cos(pitchRadians);
    return Vec3(
        std::cos(yawRadians) * cosPitch,
        std::sin(pitchRadians),
        std::sin(yawRadians) * cosPitch);
}

Entity AddCamera(Scene& scene, const char* name, bool active)
{
    Entity entity = scene.CreateEntity(name);
    CameraComponent camera = CameraComponent::CreateActive(60.0f, 0.1f, 1000.0f);
    camera.isActive = active;
    entity.AddComponent<CameraComponent>(camera);
    return entity;
}

bool TestRootCamera()
{
    Scene scene;
    Entity camera = AddCamera(scene, "RootCamera", true);
    TransformComponent& transform = camera.GetComponent<TransformComponent>();
    transform.position = Vec3(1.0f, 2.0f, 4.0f);
    transform.rotation = Vec3(0.35f, -0.8f, 0.1f);
    CameraComponent& component = camera.GetComponent<CameraComponent>();
    component.fov = 90.0f;
    component.nearPlane = 0.05f;
    component.farPlane = 750.0f;

    const std::optional<Hephaestus::ActiveCameraView> view =
        Hephaestus::TryReadActiveCameraView(scene);
    bool ok = Check(view.has_value(), "root camera view");
    if (!view) {
        return false;
    }
    ok &= Check(NearVec(view->position, Vec3(1.0f, 2.0f, 4.0f)), "root camera position");
    ok &= Check(Near(view->pitchRadians, 0.35f), "root camera pitch");
    ok &= Check(Near(view->yawRadians, -0.8f), "root camera yaw");
    ok &= Check(Near(view->rollRadians, 0.1f), "root camera roll");
    ok &= Check(Near(view->fovDegrees, 90.0f), "root camera fov");
    ok &= Check(Near(view->nearPlane, 0.05f), "root camera near");
    ok &= Check(Near(view->farPlane, 750.0f), "root camera far");
    ok &= Check(NearVec(RenderForward(view->yawRadians, view->pitchRadians),
                        RenderForward(-0.8f, 0.35f)),
                "root camera forward");
    return ok;
}

bool TestFlippedEulerCamera()
{
    // A gizmo rotation can store the same orientation with pitch past 90 degrees and roll at 180.
    constexpr float kPi = 3.14159265358979f;
    Scene scene;
    Entity camera = AddCamera(scene, "FlippedCamera", true);
    camera.GetComponent<TransformComponent>().rotation = Vec3(0.35f + kPi, kPi + 0.8f, 0.1f - kPi);
    const std::optional<Hephaestus::ActiveCameraView> view = Hephaestus::TryReadActiveCameraView(scene);
    bool ok = Check(view.has_value(), "flipped camera view");
    if (!view) {
        return false;
    }
    ok &= Check(Near(view->pitchRadians, 0.35f), "flipped camera pitch is the upright one");
    ok &= Check(Near(view->yawRadians, -0.8f), "flipped camera yaw");
    ok &= Check(Near(view->rollRadians, 0.1f), "flipped camera is not upside down");
    return ok;
}

bool TestParentedCamera()
{
    Scene scene;
    Entity parent = scene.CreateEntity("Parent");
    parent.GetComponent<TransformComponent>().position = Vec3(8.0f, 1.0f, -3.0f);
    Entity camera = AddCamera(scene, "ChildCamera", true);
    camera.GetComponent<TransformComponent>().position = Vec3(0.0f, 1.62f, 0.0f);
    scene.SetParent(camera, parent);

    std::optional<Hephaestus::ActiveCameraView> view =
        Hephaestus::TryReadActiveCameraView(scene);
    bool ok = Check(view.has_value(), "parented camera view");
    if (!view) {
        return false;
    }
    ok &= Check(NearVec(view->position, Vec3(8.0f, 2.62f, -3.0f)),
                "parented camera position");
    ok &= Check(Near(view->yawRadians, 0.0f) && Near(view->pitchRadians, 0.0f),
                "parented identity orientation");

    parent.GetComponent<TransformComponent>().position = Vec3(8.0f, 4.0f, -3.0f);
    view = Hephaestus::TryReadActiveCameraView(scene);
    ok &= Check(view.has_value() && NearVec(view->position, Vec3(8.0f, 5.62f, -3.0f)),
                "parent movement");

    parent.GetComponent<TransformComponent>().position = Vec3(10.0f, 0.0f, 0.0f);
    parent.GetComponent<TransformComponent>().rotation = Vec3(0.0f, 1.5707963f, 0.0f);
    camera.GetComponent<TransformComponent>().position = Vec3(0.0f, 0.0f, 2.0f);
    view = Hephaestus::TryReadActiveCameraView(scene);
    ok &= Check(view.has_value() && NearVec(view->position, Vec3(12.0f, 0.0f, 0.0f)),
                "parent yaw moves child offset");
    return ok;
}

bool TestParentYawChildPitch()
{
    constexpr float kParentYaw = 0.5f;
    constexpr float kChildPitch = -0.25f;

    Scene scene;
    Entity parent = scene.CreateEntity("YawParent");
    parent.GetComponent<TransformComponent>().rotation = Vec3(0.0f, kParentYaw, 0.0f);
    parent.GetComponent<TransformComponent>().position = Vec3(1.0f, 0.0f, 2.0f);
    Entity camera = AddCamera(scene, "PitchChild", true);
    camera.GetComponent<TransformComponent>().rotation = Vec3(kChildPitch, 0.0f, 0.0f);
    camera.GetComponent<TransformComponent>().position = Vec3(0.0f, 1.62f, 0.0f);
    CameraComponent& component = camera.GetComponent<CameraComponent>();
    component.fov = 90.0f;
    component.nearPlane = 0.05f;
    component.farPlane = 1000.0f;
    scene.SetParent(camera, parent);

    const std::optional<Hephaestus::ActiveCameraView> view =
        Hephaestus::TryReadActiveCameraView(scene);
    bool ok = Check(view.has_value(), "yaw-pitch view");
    if (!view) {
        return false;
    }
    ok &= Check(Near(view->yawRadians, -kParentYaw), "parent yaw maps to render yaw");
    ok &= Check(Near(view->pitchRadians, kChildPitch), "child pitch maps to render pitch");
    ok &= Check(NearVec(view->position, Vec3(1.0f, 1.62f, 2.0f)), "yaw-pitch position");
    ok &= Check(Near(view->fovDegrees, 90.0f), "component fov");
    ok &= Check(Near(view->nearPlane, 0.05f), "component near");
    ok &= Check(Near(view->farPlane, 1000.0f), "component far");

    const Vec3 rendered = RenderForward(view->yawRadians, view->pitchRadians);
    const Vec3 expected = RenderForward(-kParentYaw, kChildPitch);
    ok &= Check(NearVec(rendered, expected), "rendered forward matches locked yaw/pitch");
    return ok;
}

bool TestSetRotationRoundTrip()
{
    Scene scene;
    Entity camera = AddCamera(scene, "Driven", true);
    const Vec3 written(0.2f, -1.1f, 0.05f);
    bool ok = Check(Hephaestus::WriteActiveCameraLocalRotation(scene, written),
                    "write rotation");
    ok &= Check(Hephaestus::WriteActiveCameraLocalPosition(scene, Vec3(3.0f, 4.0f, 5.0f)),
                "write position");
    const std::optional<Hephaestus::ActiveCameraView> view =
        Hephaestus::TryReadActiveCameraView(scene);
    if (!Check(view.has_value(), "driven view")) {
        return false;
    }
    ok &= Check(Near(view->pitchRadians, written.x), "setRotation pitch");
    ok &= Check(Near(view->yawRadians, written.y), "setRotation yaw");
    ok &= Check(Near(view->rollRadians, written.z), "setRotation roll");
    ok &= Check(NearVec(view->position, Vec3(3.0f, 4.0f, 5.0f)), "setPosition");

    Entity other = AddCamera(scene, "Inactive", false);
    other.GetComponent<TransformComponent>().position = Vec3(100.0f, 0.0f, 0.0f);
    const std::optional<Hephaestus::ActiveCameraView> still =
        Hephaestus::TryReadActiveCameraView(scene);
    ok &= Check(still.has_value() && still->entity == static_cast<entt::entity>(camera),
                "inactive camera is ignored");
    return ok;
}

bool TestViewFrameMatchesRenderView()
{
    bool ok = true;
    const float samples[][2] = {{0.0f, 0.0f}, {0.7f, 0.3f}, {-2.1f, -0.9f}, {3.0f, 1.2f}};
    for (const auto& sample : samples) {
        const float yaw = sample[0];
        const float pitch = sample[1];
        const Vec3 eye(1.0f, 2.0f, 3.0f);
        const Mat4 frame = Hephaestus::MakeCameraViewFrame(eye, yaw, pitch);
        const Mat4 view = Mat4::LookAt(eye, vadd(eye, RenderForward(yaw, pitch)), Vec3(0.0f, 1.0f, 0.0f));
        const Mat4 local = Mat4::Multiply(view, frame);
        ok &= Check(NearVec(Mat4::TransformPoint(local, Vec3(0.0f, 0.0f, 0.0f)), Vec3(0.0f, 0.0f, 0.0f)),
                    "view frame origin is the eye");
        ok &= Check(NearVec(Mat4::TransformDirection(local, Vec3(1.0f, 0.0f, 0.0f)), Vec3(0.0f, 0.0f, 1.0f)),
                    "view frame +X is view forward");
        ok &= Check(NearVec(Mat4::TransformDirection(local, Vec3(0.0f, 1.0f, 0.0f)), Vec3(0.0f, 1.0f, 0.0f)),
                    "view frame +Y is view up");
        ok &= Check(NearVec(Mat4::TransformDirection(local, Vec3(0.0f, 0.0f, 1.0f)), Vec3(1.0f, 0.0f, 0.0f)),
                    "view frame +Z is view right");
    }
    for (const float roll : {0.3f, -0.4f}) {
        const Vec3 eye(1.0f, 2.0f, 3.0f);
        const Mat4 frame = Hephaestus::MakeCameraViewFrame(eye, 0.7f, 0.3f, roll);
        const Vec3 up(frame.m[4], frame.m[5], frame.m[6]);
        const Mat4 view = Mat4::LookAt(eye, vadd(eye, RenderForward(0.7f, 0.3f)), up);
        const Mat4 local = Mat4::Multiply(view, frame);
        ok &= Check(NearVec(Mat4::TransformDirection(local, Vec3(1.0f, 0.0f, 0.0f)), Vec3(0.0f, 0.0f, 1.0f)) &&
                        NearVec(Mat4::TransformDirection(local, Vec3(0.0f, 1.0f, 0.0f)), Vec3(0.0f, 1.0f, 0.0f)) &&
                        NearVec(Mat4::TransformDirection(local, Vec3(0.0f, 0.0f, 1.0f)), Vec3(1.0f, 0.0f, 0.0f)),
                    "a rolled view frame stays aligned with a view built from its up");
    }
    const Mat4 rolled = Hephaestus::MakeCameraViewFrame(Vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f, -0.5f);
    ok &= Check(rolled.m[6] > 0.0f && rolled.m[5] < 1.0f,
                "negative roll tilts the view's up towards its right");
    const Mat4 identity = Hephaestus::MakeCameraViewFrame(Vec3(0.0f, 0.0f, 0.0f), 0.0f, 0.0f);
    ok &= Check(NearVec(Mat4::TransformDirection(identity, Vec3(0.3f, 0.5f, 0.7f)), Vec3(0.3f, 0.5f, 0.7f)),
                "view frame is identity at yaw 0 pitch 0");
    return ok;
}

bool TestViewModelFovAdjust()
{
    const Vec3 eye(2.0f, 1.0f, -3.0f);
    const Mat4 view = Mat4::LookAt(eye, vadd(eye, RenderForward(0.6f, -0.2f)), Vec3(0.0f, 1.0f, 0.0f));
    const float aspect = 2.4f;
    const Mat4 worldProj = Mat4::Perspective(65.0f * 3.1415926535f / 180.0f, aspect, 0.02f, 1000.0f);
    const Mat4 viewModelProj = Mat4::Perspective(55.0f * 3.1415926535f / 180.0f, aspect, 0.02f, 1000.0f);
    const Mat4 adjust = Hephaestus::MakeViewModelFovAdjust(view, 65.0f, 55.0f);
    bool ok = true;
    for (const Vec3& offset : {Vec3(0.4f, -0.2f, 0.1f), Vec3(0.3f, 0.05f, -0.15f), Vec3(1.0f, 0.3f, 0.4f)}) {
        const Vec3 p = vadd(eye, Mat4::TransformDirection(Mat4::Invert(view), offset));
        const Vec4 viaAdjust = Mat4::TransformVec4(Mat4::Multiply(worldProj, Mat4::Multiply(view, adjust)),
                                                   Vec4(p.x, p.y, p.z, 1.0f));
        const Vec4 direct = Mat4::TransformVec4(Mat4::Multiply(viewModelProj, view), Vec4(p.x, p.y, p.z, 1.0f));
        ok &= Check(Near(viaAdjust.x / viaAdjust.w, direct.x / direct.w) &&
                        Near(viaAdjust.y / viaAdjust.w, direct.y / direct.w) &&
                        Near(viaAdjust.z / viaAdjust.w, direct.z / direct.w),
                    "view model FOV adjust projects like a camera at the view model FOV");
    }
    const Mat4 none = Hephaestus::MakeViewModelFovAdjust(view, 65.0f, 0.0f);
    ok &= Check(NearVec(Mat4::TransformPoint(none, Vec3(1.0f, 2.0f, 3.0f)), Vec3(1.0f, 2.0f, 3.0f)),
                "a view model FOV of 0 leaves view models alone");
    return ok;
}

// The ray through a view point passes through every world point drawn there, the centre ray is the view forward, and
// the top-left corner looks up and to the left.
bool TestViewRay()
{
    constexpr float kDegToRad = 3.1415926535f / 180.0f;
    bool ok = true;
    for (const float roll : {0.0f, 0.4f}) {
        const Vec3 position(1.0f, 2.0f, 3.0f);
        const float yaw = 30.0f * kDegToRad, pitch = 10.0f * kDegToRad;
        Mat4 view, projection;
        Hephaestus::MakeCameraViewProjection(position, yaw, pitch, roll, false, 60.0f, 10.0f, 16.0f / 9.0f, 0.1f, 500.0f,
                                             view, projection);
        const Vec3 forward = vnorm(Hephaestus::CameraViewForward(yaw, pitch));
        const Ray centre = Hephaestus::CameraViewRay(view, projection, 0.5f, 0.5f);
        ok &= Check(NearVec(centre.direction, forward) && NearVec(centre.origin, vadd(position, vscale(forward, 0.1f))),
                    "the centre ray starts on the near plane and looks along the view forward");
        const Vec3 point = vadd(position, Vec3(6.0f, 1.5f, 2.0f));
        const Vec3 clip = Mat4::TransformPoint(Mat4::Multiply(projection, view), point);
        const Ray through = Hephaestus::CameraViewRay(view, projection, 0.5f * (clip.x + 1.0f), 0.5f * (clip.y + 1.0f));
        const Vec3 toPoint = vsub(point, through.origin);
        ok &= Check(NearVec(vscale(through.direction, vlen(toPoint)), toPoint), "the ray through a point's view position meets it");
        const Mat4 frame = Hephaestus::MakeCameraViewFrame(position, yaw, pitch, roll);
        const Vec3 up(frame.m[4], frame.m[5], frame.m[6]), right(frame.m[8], frame.m[9], frame.m[10]);
        const Ray corner = Hephaestus::CameraViewRay(view, projection, 0.0f, 0.0f);
        ok &= Check(vdot(corner.direction, up) > 0.1f && vdot(corner.direction, right) < -0.1f,
                    "the top-left corner's ray looks up and to the left");
    }
    Hephaestus::RenderCamera camera; // the renderer's camera gives the same ray
    camera.positionX = 1.0f, camera.positionY = 2.0f, camera.positionZ = 3.0f, camera.yawDeg = 30.0f, camera.pitchDeg = 10.0f;
    Mat4 view, projection;
    Hephaestus::MakeCameraViewProjection(Vec3(1.0f, 2.0f, 3.0f), 30.0f * kDegToRad, 10.0f * kDegToRad, 0.0f, false,
                                         camera.fovDeg, camera.orthoHalfExtent, 2.0f, camera.nearPlane, camera.farPlane,
                                         view, projection);
    const Ray expected = Hephaestus::CameraViewRay(view, projection, 0.25f, 0.75f);
    const Ray got = camera.ViewRay(2.0f, 0.25f, 0.75f);
    ok &= Check(NearVec(got.origin, expected.origin) && NearVec(got.direction, expected.direction),
                "RenderCamera::ViewRay uses the frame's matrices");
    return ok;
}

} // namespace

int main()
{
    if (!TestViewModelFovAdjust()) {
        return 1;
    }
    bool ok = TestRootCamera();
    ok &= TestViewFrameMatchesRenderView();
    ok &= TestFlippedEulerCamera();
    ok &= TestParentedCamera();
    ok &= TestParentYawChildPitch();
    ok &= TestSetRotationRoundTrip();
    ok &= TestViewRay();
    if (ok) {
        std::cout << "ActiveCameraSyncTests passed.\n";
    }
    return ok ? 0 : 1;
}

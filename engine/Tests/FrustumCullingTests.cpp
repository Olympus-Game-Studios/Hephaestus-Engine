#include "Core/Math.h"

#include <iostream>

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << '\n';
    }
    return condition;
}

} // namespace

int main() {
    bool pass = true;
    // Camera at the origin looking down +Z (the engine's LookAt and Vulkan perspective).
    const Mat4 view = Mat4::LookAt(Vec3(0, 0, 0), Vec3(0, 0, 1), Vec3(0, 1, 0));
    const Mat4 viewProj = Mat4::Multiply(Mat4::Perspective(1.0f, 16.0f / 9.0f, 0.1f, 100.0f), view);
    const AABB unit(Vec3(-0.5f, -0.5f, -0.5f), Vec3(0.5f, 0.5f, 0.5f));
    auto at = [&](float x, float y, float z) { return Mat4::Multiply(viewProj, Mat4::Translation(Vec3(x, y, z))); };

    pass &= Check(!AabbOutsideClip(at(0, 0, 10), unit), "a box in front of the camera is kept");
    pass &= Check(AabbOutsideClip(at(0, 0, -10), unit), "a box behind the camera is culled");
    pass &= Check(AabbOutsideClip(at(50, 0, 10), unit), "a box far to the side is culled");
    pass &= Check(AabbOutsideClip(at(0, 0, 500), unit), "a box past the far plane is culled");
    pass &= Check(!AabbOutsideClip(at(0, 0, 0), unit), "a box around the camera is kept");
    // Straddling the left edge of the view: some corners inside, so it must stay.
    pass &= Check(!AabbOutsideClip(at(-8.9f, 0, 10), AABB(Vec3(-1, -1, -1), Vec3(1, 1, 1))),
                  "a box crossing a frustum edge is kept");
    // A huge box whose corners lie outside different planes still covers the view.
    pass &= Check(!AabbOutsideClip(at(0, 0, 10), AABB(Vec3(-1000, -1000, -1), Vec3(1000, 1000, 1))),
                  "a box larger than the view is kept");

    std::cout << (pass ? "FrustumCullingTests passed\n" : "FrustumCullingTests FAILED\n");
    return pass ? 0 : 1;
}

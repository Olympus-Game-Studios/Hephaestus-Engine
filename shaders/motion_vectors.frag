#version 450
// rg = how far the surface moved on screen since last frame (uv now - uv then), b = reactive (transparent
// surfaces: the temporal resolve leans on the current frame), a = 1 where drawn. engine/Gfx/MotionVectors.cpp
layout(constant_id = 0) const float kReactive = 0.0;

layout(location = 0) in vec4 currentClip;
layout(location = 1) in vec4 previousClip;
layout(location = 0) out vec4 motion;

void main() {
    vec2 now = currentClip.xy / currentClip.w * 0.5 + 0.5;
    vec2 then = previousClip.xy / max(previousClip.w, 1e-6) * 0.5 + 0.5;
    motion = vec4(now - then, kReactive, 1.0);
}

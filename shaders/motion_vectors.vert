#version 450
// Motion vectors of a moving mesh: where each point is drawn now (jittered, to match the scene's depth), and where
// it was on screen last frame and is now without jitter. engine/Gfx/MotionVectors.cpp
layout(location = 0) in vec3 inPosition;

layout(push_constant) uniform Push {
    mat4 drawn;    // jittered view-projection * model
    mat4 current;  // view-projection * model
    mat4 previous; // last frame's view-projection * last frame's model
} pc;

layout(location = 0) out vec4 currentClip;
layout(location = 1) out vec4 previousClip;

void main() {
    vec4 p = vec4(inPosition, 1.0);
    gl_Position = pc.drawn * p;
    currentClip = pc.current * p;
    previousClip = pc.previous * p;
}

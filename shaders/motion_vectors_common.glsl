// Where the drawn meshes are and were (engine/Gfx/MotionVectors.h MotionCamera, MotionRow).
struct MotionRow {
    mat4 model;
    mat4 previousModel;
};
layout(std430, set = 0, binding = 0) readonly buffer MotionRows {
    mat4 drawn;    // jittered view-projection, to match the scene's depth
    mat4 current;  // the same without jitter
    mat4 previous; // last frame's, without jitter
    MotionRow rows[];
};

layout(location = 0) out vec4 currentClip;
layout(location = 1) out vec4 previousClip;

void writeMotion(vec4 now, vec4 then) {
    vec4 world = rows[gl_InstanceIndex].model * now;
    gl_Position = drawn * world;
    currentClip = current * world;
    previousClip = previous * (rows[gl_InstanceIndex].previousModel * then);
}

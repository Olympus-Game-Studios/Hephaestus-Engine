#version 450
layout(location = 0) in vec3 inPosition;

layout(push_constant) uniform ShadowPush {
    mat4 lightViewProj;
    mat4 model;
} pc;

// Instance batching: instances from 1 up read their model matrix here (as triangle.vert).
layout(std430, set = 0, binding = 0) readonly buffer Instances {
    mat4 models[];
} instances;

void main() {
    mat4 model = gl_InstanceIndex == 0 ? pc.model : instances.models[gl_InstanceIndex];
    gl_Position = pc.lightViewProj * model * vec4(inPosition, 1.0);
}

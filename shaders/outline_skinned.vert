#version 450

// Depth-only selection outline mask for skinned meshes (see outline.frag).
layout(location = 0) in vec3 inPosition;
layout(location = 4) in uvec4 inJoints;
layout(location = 5) in vec4 inWeights;

layout(std140, set = 0, binding = 0) uniform UBO {
    mat4 view;
    mat4 proj;
    vec3 viewPos;
    float padding1;
} ubo;

layout(push_constant) uniform PushConstants {
    mat4 model;
} pc;

layout(std140, set = 1, binding = 0) uniform BoneUBO {
    mat4 boneMats[128];
} bones;

void main() {
    mat4 skin = inWeights.x * bones.boneMats[inJoints.x] +
                inWeights.y * bones.boneMats[inJoints.y] +
                inWeights.z * bones.boneMats[inJoints.z] +
                inWeights.w * bones.boneMats[inJoints.w];
    gl_Position = ubo.proj * ubo.view * (pc.model * (skin * vec4(inPosition, 1.0)));
}

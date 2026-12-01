#version 450
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inColor;
layout(location = 3) in vec2 inTexCoord;
layout(location = 4) in vec2 inLightmapUV;

layout(std140, set = 0, binding = 0) uniform UBO {
    mat4 view;
    mat4 proj;
    vec3 viewPos;      // Camera position in world space
    float shadingMode;
    float time;        // seconds, as triangle.frag has it
} ubo;

// The material's deformVertexes wave (EngineFrameRenderer.cpp MaterialUBO, after the layers).
layout(std140, set = 0, binding = 1) uniform MaterialUBO {
    layout(offset = 864) vec4 deformWave;   // base, amplitude, phase, frequency
    layout(offset = 880) vec4 deformParams; // x function (0 none, 1 sin, 2 triangle, 3 square, 4 sawtooth, 5 inverse), y spread
} material;

float deformAt(vec3 p) {
    uint function = uint(material.deformParams.x + 0.5);
    float t = fract(material.deformWave.z + (p.x + p.y + p.z) * material.deformParams.y + material.deformWave.w * ubo.time);
    float f = t;
    if (function == 1u) f = sin(t * 6.28318530718);
    else if (function == 2u) f = 1.0 - 4.0 * abs(fract(t + 0.25) - 0.5);
    else if (function == 3u) f = t < 0.5 ? 1.0 : -1.0;
    else if (function == 5u) f = 1.0 - t;
    return material.deformWave.x + material.deformWave.y * f;
}

layout(push_constant) uniform PushConstants {
    mat4 model;
} pc;

// Instance batching (EngineFrameRenderer): a run of identical draws is one instanced draw whose instances, from 1
// up, read their model matrix here; a single draw (instance 0) keeps it in the push constant.
layout(std430, set = 0, binding = 8) readonly buffer Instances {
    mat4 models[];
} instances;

layout(std140, set = 0, binding = 2) uniform LightingUBO {
    mat4 dirLightViewProj;
    vec4 dirShadowParams;
    vec4 dirLightDirIntensity;      // xyz = direction, w = intensity
    vec4 dirLightColor;             // rgb = color, w = unused
    vec4 ambientColorIntensity;     // rgb = ambient color, w = ambient intensity
    vec4 environmentReflectionParams;
    vec4 pointLightPositions[16];
    vec4 pointLightColors[16];
    vec4 pointLightAttenuation[16];
    vec4 spotLightPositions[16];
    vec4 spotLightDirections[16];
    vec4 spotLightColors[16];
    vec4 spotLightAttenuation[16];
    int pointLightCount;
    int spotLightCount;
    int cascadeCount;
    float csmPadding1;
    mat4 cascadeViewProj[4];
    vec4 cascadeSplits;
} lighting;

layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec3 fragColor;
layout(location = 3) out vec2 fragTexCoord;
layout(location = 4) out vec4 fragLightSpacePos;
layout(location = 5) flat out vec3 fragObjectPos;
layout(location = 6) out vec2 fragLightmapUV;
layout(location = 7) flat out mat3 fragNormalMatrix; // surface detail maps hold object-space normals

void main() {
    mat4 model = gl_InstanceIndex == 0 ? pc.model : instances.models[gl_InstanceIndex];
    vec4 worldPos = model * vec4(inPosition, 1.0);
    if (material.deformParams.x > 8.5) { // RB_CalcBulgeVertexes: a sine along u
        worldPos.xyz += normalize(mat3(model) * inNormal) *
                        (sin(inTexCoord.x * material.deformWave.x + ubo.time * material.deformWave.w) * material.deformWave.y);
    } else if (material.deformParams.x > 0.5) { // RB_CalcDeformVertexes
        worldPos.xyz += normalize(mat3(model) * inNormal) * deformAt(worldPos.xyz);
    }
    gl_Position = ubo.proj * ubo.view * worldPos;
    
    fragWorldPos = worldPos.xyz;
    fragLightSpacePos = lighting.dirLightViewProj * worldPos;
    fragObjectPos = model[3].xyz;
    
    // Transform normal to world space
    mat3 normalMatrix = mat3(transpose(inverse(mat3(model))));
    fragNormal = normalize(normalMatrix * inNormal);
    fragNormalMatrix = normalMatrix;
    
    fragColor = inColor;
    fragTexCoord = inTexCoord;
    fragLightmapUV = inLightmapUV;
}

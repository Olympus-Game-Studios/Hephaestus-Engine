#version 460
// Render targets (engine/Gfx/RenderTargets.h): meshes drawn unlit into an off-screen image the UI shows, over a
// transparent background. Material decoding matches triangle.frag (its UBOs, layers and albedo texture).
#define MAX_TEXTURE_SLOTS 512 // engine/Gfx/MaterialTextureSlots.h
layout(location = 0) in vec3 fragColor;
layout(location = 1) in vec2 fragTexCoord;
layout(location = 2) in vec2 fragLightmapUV;

layout(location = 0) out vec4 outColor;

// Layout must match EngineFrameRenderer.cpp:RenderTargetPushConstants. encodeSrgb: the image is UNORM (the UI's
// images are sRGB encoded bytes then), so the colour is encoded here; an sRGB image encodes it itself.
layout(push_constant) uniform RenderTargetPush {
    mat4 modelViewProj;
    uint encodeSrgb;
} pc;

layout(std140, set = 0, binding = 0) uniform UBO {
    mat4 view;
    mat4 proj;
    vec3 viewPos;
    float shadingMode; // 0 = Lit, 1 = Unlit (Wireframe uses polygon mode)
    float time;        // seconds since the renderer started, for material graphs
} ubo;

// One texture layer of a layered material (engine/Scene/MaterialLayers.h, EngineFrameRenderer.cpp MaterialUBO::Layer).
struct MaterialLayerData {
    uvec4 config;    // x source (0 texture, 1 lightmap, 2 white) | 0x100 clamp; y src | dst << 8 | alpha test << 16 | colour << 24;
                     // z frame count; w colour wave | alpha wave << 8
    uvec4 frames[2]; // texture slots of up to 8 frames
    vec4 colorWave;  // base, amplitude, phase, frequency
    vec4 alphaWave;
    vec4 constant;   // rgb constant colour, w frames a second
    vec4 uv0;        // scale xy, scroll xy (per second)
    vec4 uv1;        // rotation (degrees a second), turbulence amplitude, frequency, phase
    vec4 stretchWave; // tcMod stretch: base, amplitude, phase, frequency (function: config.w >> 16)
    vec4 specularOrigin; // alphaGen lightingSpecular's light (xyz, world space)
};

// Material properties (set via push constants or additional descriptor sets)
layout(std140, set = 0, binding = 1) uniform MaterialUBO {
    vec3 albedo;              // offset 0, size 12 (padded to 16 in std140)
    float albedoPadding;      // offset 12, explicit padding
    float metallic;           // offset 16
    float metallicPadding0;   // offset 20
    float metallicPadding1;   // offset 24
    float metallicPadding2;   // offset 28
    vec3 emissive;            // offset 32, size 12 (padded to 16 in std140)
    float emissivePadding;    // offset 44, explicit padding
    float roughness;          // offset 48
    float ao;                 // offset 52
    float emissiveStrength;   // offset 56
    uint useAlbedoTexture;    // offset 60
    uint albedoTextureIndex;  // offset 64
    uint useNormalTexture;    // offset 68
    uint normalTextureIndex;  // offset 72
    uint useRoughnessTexture; // offset 76
    uint roughnessTextureIndex; // offset 80
    uint useMetallicTexture;  // offset 84
    uint metallicTextureIndex; // offset 88
    uint useAoTexture;        // offset 92
    uint aoTextureIndex;      // offset 96
    uint useWorldAlignedTexture; // offset 100
    float worldTextureScale;  // offset 104
    float reflectionStrength; // offset 108
    float specular;           // offset 112
    float opacity;            // offset 116
    float opacityMask;        // offset 120
    float refraction;         // offset 124 (reserved)
    uint blendMode;           // offset 128: 0 opaque, 1 alpha blend, 2 additive, 3 masked, 4 multiply, 5 multiply 2x
    uint textureChannels;     // offset 132: roughness, metallic, AO map channel, 2 bits each (0 R .. 3 A)
    uint useLightmap;         // offset 136: baked lighting from lightmapTextureIndex at the second UV set
    uint lightmapTextureIndex; // offset 140
    uvec4 graphTextureSlots[4]; // offset 144: texture slots a compiled material graph samples
    uvec4 layerInfo;            // offset 208: x layer count, y use the emissive texture, z its slot
    MaterialLayerData layers[4]; // offset 224
} material;

layout(set = 0, binding = 3) uniform sampler2D materialTextures[MAX_TEXTURE_SLOTS];

float layerWave(uint function, vec4 wave) {
    if (function == 0u) {
        return 1.0;
    }
    if (function >= 7u) { // 7 noise: smooth, 8 random: a new value each period; both -1..1 (GF_NOISE, EF's random)
        float x = wave.z + wave.w * ubo.time;
        float i = floor(x);
        float a = fract(sin(i * 12.9898 + 78.233) * 43758.5453) * 2.0 - 1.0;
        if (function == 8u) return wave.x + wave.y * (a * 0.5 + 0.5);
        float b = fract(sin((i + 1.0) * 12.9898 + 78.233) * 43758.5453) * 2.0 - 1.0;
        float u = fract(x);
        return wave.x + wave.y * mix(a, b, u * u * (3.0 - 2.0 * u));
    }
    float t = fract(wave.z + wave.w * ubo.time);
    float f = t;                                          // 4 sawtooth
    if (function == 1u) f = sin(t * 6.28318530718);       // sin
    else if (function == 2u) f = 1.0 - 4.0 * abs(fract(t + 0.25) - 0.5); // triangle: 0, 1, 0, -1
    else if (function == 3u) f = t < 0.5 ? 1.0 : -1.0;    // square
    else if (function == 5u) f = 1.0 - t;                 // inverse sawtooth
    return wave.x + wave.y * f;
}

vec4 layerBlendFactor(uint factor, vec4 src, vec4 dst) {
    if (factor == 0u) return vec4(0.0);
    if (factor == 1u) return vec4(1.0);
    if (factor == 2u) return src;
    if (factor == 3u) return 1.0 - src;
    if (factor == 4u) return vec4(src.a);
    if (factor == 5u) return vec4(1.0 - src.a);
    if (factor == 6u) return dst;
    if (factor == 7u) return 1.0 - dst;
    if (factor == 8u) return vec4(dst.a);
    return vec4(1.0 - dst.a);
}

vec4 sampleLayer(MaterialLayerData layer) {
    uint source = layer.config.x & 0xFFu;
    if (source == 2u) {
        return vec4(1.0);
    }
    if (source == 1u) {
        return texture(materialTextures[material.lightmapTextureIndex % MAX_TEXTURE_SLOTS], fragLightmapUV);
    }
    vec2 uv = fragTexCoord;
    if (layer.uv1.y != 0.0) {
        float phase = layer.uv1.w + layer.uv1.z * ubo.time;
        uv += layer.uv1.y * sin(6.28318530718 * (phase + vec2(uv.y, uv.x) * 0.125));
    }
    uv *= layer.uv0.xy;
    if (layer.uv1.x != 0.0) {
        float angle = radians(-layer.uv1.x * ubo.time);
        vec2 centred = uv - 0.5;
        uv = vec2(cos(angle) * centred.x - sin(angle) * centred.y, sin(angle) * centred.x + cos(angle) * centred.y) + 0.5;
    }
    uint stretchFunction = (layer.config.w >> 16) & 0xFFu;
    if (stretchFunction != 0u) { // RB_CalcStretchTexCoords
        float p = 1.0 / max(abs(layerWave(stretchFunction, layer.stretchWave)), 0.001);
        uv = (uv - 0.5) * p + 0.5;
    }
    uv += fract(layer.uv0.zw * ubo.time);
    if ((layer.config.x & 0x100u) != 0u) {
        uv = clamp(uv, 0.0, 1.0);
    }
    uint frameCount = max(layer.config.z, 1u);
    uint frame = layer.constant.w > 0.0 ? uint(floor(ubo.time * layer.constant.w)) % frameCount : 0u;
    uint slot = frame < 4u ? layer.frames[0][frame] : layer.frames[1][frame - 4u];
    return texture(materialTextures[slot % MAX_TEXTURE_SLOTS], uv);
}

// The layers drawn over each other in order, as multipass blending would leave them. A layer whose alpha test
// fails is skipped; on the first layer it discards the fragment.
vec4 evaluateLayers() {
    vec4 result = vec4(0.0);
    uint count = min(material.layerInfo.x, 4u);
    for (uint i = 0u; i < count; ++i) {
        MaterialLayerData layer = material.layers[i];
        vec4 src = sampleLayer(layer);
        uint colorMode = (layer.config.y >> 24) & 0xFFu;
        if (colorMode == 1u) src.rgb *= fragColor;
        else if (colorMode == 2u) src.rgb *= clamp(layerWave(layer.config.w & 0xFFu, layer.colorWave), 0.0, 1.0);
        else if (colorMode == 3u) src.rgb *= layer.constant.rgb;
        uint alphaFunction = (layer.config.w >> 8) & 0xFFu;
        if (alphaFunction != 0u) {
            src.a = clamp(layerWave(alphaFunction, layer.alphaWave), 0.0, 1.0);
        }
        uint alphaTest = (layer.config.y >> 16) & 0xFFu;
        bool fails = (alphaTest == 1u && src.a <= 0.0) || (alphaTest == 2u && src.a >= 0.5) ||
                     (alphaTest == 3u && src.a < 0.5);
        if (fails) {
            if (i == 0u) discard;
            continue;
        }
        if (i == 0u) {
            result = src;
        } else {
            result = src * layerBlendFactor(layer.config.y & 0xFFu, src, result) +
                     result * layerBlendFactor((layer.config.y >> 8) & 0xFFu, src, result);
        }
    }
    return result;
}

void main() {
    vec4 color;
    if (material.layerInfo.x > 0u) {
        color = evaluateLayers();
    } else {
        color = vec4(material.albedo, 1.0);
        if (material.useAlbedoTexture != 0u) {
            color *= texture(materialTextures[material.albedoTextureIndex % MAX_TEXTURE_SLOTS], fragTexCoord);
        }
        color.rgb *= fragColor;
    }
    float alpha = clamp(material.opacity, 0.0, 1.0);
    if (material.blendMode == 3u) {
        if (alpha * color.a < clamp(material.opacityMask, 0.0, 1.0)) discard;
        alpha = 1.0;
    } else if (material.blendMode != 0u) {
        alpha *= clamp(color.a, 0.0, 1.0);
        if (alpha <= 0.002) discard;
    }
    vec3 rgb = clamp(color.rgb, 0.0, 1.0);
    if (pc.encodeSrgb != 0u) {
        rgb = mix(rgb * 12.92, 1.055 * pow(rgb, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), rgb));
    }
    outColor = vec4(rgb, alpha);
}

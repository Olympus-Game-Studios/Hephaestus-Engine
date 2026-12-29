// Texture layers of a layered material (engine/Scene/MaterialLayers.h), shared by triangle.frag and render_target.frag.
// Needs the MaterialUBO as `material`, materialParameters, materialTextures, ubo.time, LAYER_MIP_BIAS, fragColor, fragTexCoord and
// fragLightmapUV; with LAYER_ENVIRONMENT_UVS also ubo.viewPos, fragWorldPos and fragNormal.

// Ten vec4s a layer in materialParameters, written by StandardMaterialCompiler.cpp:PackLayer. Each is read where it is
// used: a whole layer held at once is so many registers that it slows every surface, layered or not.
const uint LAYER_CONFIG = 0u;       // uint bits: x source (0 texture, 1 lightmap, 2 white) | 0x100 clamp | 0x200 environment UVs;
                                    // y src | dst << 8 | alpha test << 16 | colour << 24; z frame count;
                                    // w colour wave | alpha wave << 8 | stretch wave << 16
const uint LAYER_FRAMES = 1u;       // uint bits: texture slots of up to 8 frames, two vec4s
const uint LAYER_COLOR_WAVE = 3u;   // base, amplitude, phase, frequency
const uint LAYER_ALPHA_WAVE = 4u;
const uint LAYER_CONSTANT = 5u;     // rgb constant colour, w frames a second
const uint LAYER_UV0 = 6u;          // scale xy, scroll xy (per second)
const uint LAYER_UV1 = 7u;          // rotation (degrees a second), turbulence amplitude, frequency, phase
const uint LAYER_STRETCH_WAVE = 8u;
const uint LAYER_SPECULAR_ORIGIN = 9u; // xyz the light of a lightingSpecular alpha, world space

float layerWave(uint function, vec4 wave) {
    if (function == 0u) {
        return 1.0;
    }
    if (function >= 7u) { // 7 noise: smooth, 8 random: a new value each period (id Tech 3's noise, Elite Force's random)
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

vec4 sampleLayer(uint layer, uvec4 config) {
    uint source = config.x & 0xFFu;
    if (source == 2u) {
        return vec4(1.0);
    }
    if (source == 1u) {
        return texture(materialTextures[material.lightmapTextureIndex % MAX_TEXTURE_SLOTS], fragLightmapUV);
    }
    vec2 uv = fragTexCoord;
#ifdef LAYER_ENVIRONMENT_UVS
    if ((config.x & 0x200u) != 0u) { // environment: RB_CalcEnvironmentTexCoords, +Y up and id's left along -Z
        vec3 viewer = normalize(ubo.viewPos - fragWorldPos);
        vec3 n = normalize(fragNormal);
        vec3 r = n * 2.0 * dot(n, viewer) - viewer;
        uv = vec2(0.5 - r.z * 0.5, 0.5 - r.y * 0.5);
    }
#endif
    vec4 uv1 = materialParameters[layer + LAYER_UV1];
    if (uv1.y != 0.0) {
        float phase = uv1.w + uv1.z * ubo.time;
        uv += uv1.y * sin(6.28318530718 * (phase + vec2(uv.y, uv.x) * 0.125));
    }
    vec4 uv0 = materialParameters[layer + LAYER_UV0];
    uv *= uv0.xy;
    if (uv1.x != 0.0) {
        float angle = radians(-uv1.x * ubo.time);
        vec2 centred = uv - 0.5;
        uv = vec2(cos(angle) * centred.x - sin(angle) * centred.y, sin(angle) * centred.x + cos(angle) * centred.y) + 0.5;
    }
    uint stretchFunction = (config.w >> 16) & 0xFFu;
    if (stretchFunction != 0u) { // RB_CalcStretchTexCoords
        uv = (uv - 0.5) / max(abs(layerWave(stretchFunction, materialParameters[layer + LAYER_STRETCH_WAVE])), 0.001) + 0.5;
    }
    uv += fract(uv0.zw * ubo.time);
    if ((config.x & 0x100u) != 0u) {
        uv = clamp(uv, 0.0, 1.0);
    }
    float frameRate = materialParameters[layer + LAYER_CONSTANT].w;
    uint frame = frameRate > 0.0 ? uint(floor(ubo.time * frameRate)) % max(config.z, 1u) : 0u;
    uint slot = floatBitsToUint(materialParameters[layer + LAYER_FRAMES + frame / 4u][frame % 4u]);
    return texture(materialTextures[slot % MAX_TEXTURE_SLOTS], uv, LAYER_MIP_BIAS);
}

// The layers drawn over each other in order, as multipass blending would leave them. A layer whose alpha test
// fails is skipped; on the first layer it discards the fragment.
vec4 evaluateLayers() {
    vec4 result = vec4(0.0);
    uint count = min(material.layerCount, 4u);
    for (uint i = 0u; i < count; ++i) {
        uint layer = material.layerBase + i * 10u;
        uvec4 config = floatBitsToUint(materialParameters[layer + LAYER_CONFIG]);
        vec4 src = sampleLayer(layer, config);
        uint colorMode = (config.y >> 24) & 0xFFu;
        if (colorMode == 1u) src.rgb *= fragColor;
        else if (colorMode == 2u) src.rgb *= clamp(layerWave(config.w & 0xFFu, materialParameters[layer + LAYER_COLOR_WAVE]), 0.0, 1.0);
        else if (colorMode == 3u) src.rgb *= materialParameters[layer + LAYER_CONSTANT].rgb;
        uint alphaFunction = (config.w >> 8) & 0xFFu;
#ifdef LAYER_ENVIRONMENT_UVS
        if (alphaFunction == 10u) { // RB_CalcPortalAlpha: see-through near, solid from `base` metres away
            src.a = clamp(length(ubo.viewPos - fragWorldPos) / max(materialParameters[layer + LAYER_ALPHA_WAVE].x, 0.01), 0.0, 1.0);
        } else if (alphaFunction == 6u) { // RB_CalcSpecularAlpha: the light off the surface toward the eye, to the 4th power
            vec3 n = normalize(fragNormal);
            vec3 l = normalize(materialParameters[layer + LAYER_SPECULAR_ORIGIN].xyz - fragWorldPos);
            vec3 r = n * 2.0 * dot(n, l) - l;
            float s = max(dot(r, normalize(ubo.viewPos - fragWorldPos)), 0.0);
            src.a = s * s * s * s;
        } else
#endif
        if (alphaFunction != 0u) {
            src.a = clamp(layerWave(alphaFunction, materialParameters[layer + LAYER_ALPHA_WAVE]), 0.0, 1.0);
        }
        uint alphaTest = (config.y >> 16) & 0xFFu;
        bool fails = (alphaTest == 1u && src.a <= 0.0) || (alphaTest == 2u && src.a >= 0.5) ||
                     (alphaTest == 3u && src.a < 0.5);
        if (fails) {
            if (i == 0u) discard;
            continue;
        }
        if (i == 0u) {
            result = src;
        } else {
            result = src * layerBlendFactor(config.y & 0xFFu, src, result) +
                     result * layerBlendFactor((config.y >> 8) & 0xFFu, src, result);
        }
    }
    return result;
}

#version 450

// Selection outline edge pass: a fixed-width ring around the selected-mesh depth mask (1 = nothing selected there).
layout(set = 0, binding = 0) uniform sampler2D outlineMask;

// Layout must match EngineFrameRenderer.cpp:OutlineEdgePushConstants.
layout(push_constant) uniform OutlineEdgePush {
    vec4 color;
    vec4 depthFromView; // projection m[10], m[14], m[11], m[15]: depth = (x * z + y) / (z' * z + w)
} pc;

layout(location = 0) out vec4 outColor;

const int kRadius = 2; // pixels

void main() {
    const ivec2 pixel = ivec2(gl_FragCoord.xy);
    const ivec2 last = textureSize(outlineMask, 0) - 1;
    if (texelFetch(outlineMask, pixel, 0).r < 1.0) {
        discard; // inside the selection
    }
    float nearest = 1.0;
    for (int y = -kRadius; y <= kRadius; ++y) {
        for (int x = -kRadius; x <= kRadius; ++x) {
            if (x * x + y * y > kRadius * kRadius + kRadius) continue; // round corners
            nearest = min(nearest, texelFetch(outlineMask, clamp(pixel + ivec2(x, y), ivec2(0), last), 0).r);
        }
    }
    if (nearest >= 1.0) {
        discard;
    }
    // Pull the ring a little toward the camera so the floor an object stands on does not count as hiding it.
    const vec4 p = pc.depthFromView;
    float viewZ = (p.y - nearest * p.w) / (nearest * p.z - p.x);
    viewZ += 0.03 * abs(viewZ);
    gl_FragDepth = clamp((p.x * viewZ + p.y) / (p.z * viewZ + p.w), 0.0, 1.0);
    outColor = pc.color;
}

# Environment resources per quality tier, 2026-12-02

A scene's HDRI now becomes a visible sky, a separate reflection map with its blur levels, and diffuse irradiance,
sized by the quality tier and cached as derived data (`engine/Gfx/EnvironmentResources.*`).

- Machine: NVIDIA GeForce RTX 5090, Windows 11. Packaged Release of the Elite Force remaster, `--quality <tier>`.
- Scene: the Voyager opening (`SpaceNebula_8k.exr`, 8192x4096), 1920x1080, fixed step, capture at 3 s.
- "Cold" is the first run with an empty cache (decode, reduce, store); "cached" is the next run.
- The reference picture is the previous build, which used the full 8k sky (with a 14-level chain, 341 MB) for both
  the sky and reflections.
- Steam Deck: **not measured**.

| Tier | Sky | Reflections | GPU memory | Prepare (cold) | Prepare (cached) | Scene ready (cached) | PSNR vs previous |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Low | 1024x512 | 128x64, 8 levels | 4.1 MB | 658 ms | 46 ms | 0.60 s | 33.0 dB |
| Medium | 2048x1024 | 256x128, 9 levels | 16.3 MB | 652 ms | 112 ms | 0.63 s | 34.3 dB |
| High | 4096x2048 | 512x256, 10 levels | 65.3 MB | 828 ms | 318 ms | 0.59 s | 40.6 dB |
| Ultra | 8192x4096 | 1024x512, 11 levels | 261.3 MB | 1,070 ms | 998 ms | 1.19 s | 62.6 dB |

Preparation runs on a worker while the scene is held, so it shows only in "scene ready". Cold and cached pictures
match (67–88 dB).

## Findings

1. **Memory scales by four per tier**, from 341 MB at every tier before to 4–261 MB.
2. **The cache pays off up to High.** At Ultra the cached file (about 260 MB of half floats) takes as long to read
   as the EXR takes to decode on every core; compressing the cached data (BC6H) would fix both size and time.
3. **This sky is a star field, so Low and Medium look visibly softer** (stars become blurred blocks; see the
   comparison sheet `env_tiers.png` attached to the thread). A sky without fine detail would lose much less. BC6H
   compression would let Medium (the Deck's tier) keep a 4096-wide sky in about 16 MB.
4. Reflections changed little in this shot (the hull is rough); mirror-like surfaces now reflect the reflection
   map's top level (512 wide on High) instead of the 8k sky.

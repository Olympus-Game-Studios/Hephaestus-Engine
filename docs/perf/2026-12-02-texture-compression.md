# Texture compression (2026-12-02)

Material textures are now prepared for the GPU by the asset pipeline: mip levels first, then block compression chosen
by how the texture is used. The source files are never changed. Code: `engine/Assets/TextureFormat.*` (runtime),
`engine/Assets/TextureBuild.*` (encoder, editor and builds only), `VulkanTexture::LoadPrepared`, and
`PackageStager`'s texture step.

| Use | Format | Notes |
| --- | --- | --- |
| Colour (albedo, layers, lightmaps) | BC7 sRGB | Alpha kept. Mips averaged in linear light. |
| Tangent-space normal map | BC5 | X and Y kept. The shader rebuilds Z. Mips renormalised. |
| Grey mask (one channel, opaque) | BC4 | Sampled as RRR1, so every channel reads the same. |
| Other data, packed masks | BC7 unorm | |
| Object-space normals (surface-detail maps) | BC7 unorm | All three components plus the coverage mask, not BC5. |
| HDR files (.hdr, .exr) | BC6H unsigned | Never reduced to 8 bits. The fallback is RGBA16F. |
| Override: Uncompressed | RGBA8 / RGBA16F | |

Machine: RTX 5090, Windows 11, Release build. Project: Elite Force Remaster (EF).

## GPU memory, measured

The Voyager opening, packaged, 1920x1080, High. These are the allocation sizes VMA reports for every loaded material
texture, logged at the end of a benchmark run.

| Package | Material textures on the GPU |
| --- | --- |
| Source textures (RGBA8, mips made on the GPU) | 1,983 MB (49 textures: 29 RGBA8, 20 RGBA8 sRGB) |
| Prepared | 448 MB (49 textures: 20 BC7 sRGB 283 MB, 8 BC5 100 MB, 7 BC4 49 MB, 14 BC7 14 MB) |

That is 77% less. The Delta Flyer launch and the ship zoo show the same (1,990 to 450 MB, 1,979 to 447 MB).

EF's interiors (`voy1` and the other levels) use the original game's textures, which the game reads from the player's
own installation. They are not part of the package, so nothing prepares them. They load decoded as before: 214
textures, 34 MB.

## Picture

Captures were taken at fixed time steps with the same executable, comparing the package without prepared textures to
the one with them:

- Voyager opening at 3 s (whole frame, ship small): 61.5 dB PSNR, largest difference 109 (a few hull texels).
- Voyager opening at 12 s: 67.0 dB for the whole frame, 54.3 dB over the ship. Side by side there is no visible
  difference.

Per texture, `TextureBuildTests <use> <files>` reports the PSNR of the top level against the source, and for normal
maps the angle between source and prepared normals:

- **Colour (23 textures):** 44.6 to 65.3 dB. Hull 51.3, markings and name 47.5, windows (emissive) 48.7, LCARS
  48.4, transparent plant 44.8.
- **Tangent normals (9):** the Voyager and Type 9 maps are 0.05 to 0.36° off on average (0.6 to 1.4° at the 99th
  percentile). The Delta Flyer's cockpit is 1.2° (3.6°). Its noisy "bumpy plastic" is 3.5° (9.4°).
- **Masks (9):** 52 to 73 dB. Eight are grey (BC4). `greebles_ROUGH` is packed, so it is BC7.
- **Surface-detail object normals (20):** 0.4 to 2.0° off on average. At the 99th percentile it is 2.5 to 17.4°, and
  most maps are 7 to 12°. High quality does not change this, and neither did filling uncovered texels (tried, then
  removed). The error is in the high-frequency normals of the covered texels. These are the weakest results here and
  are not yet checked by eye at close range. If they show, the options are uncompressed RGBA8 for these maps (about
  4x the memory: 68 MB instead of 17 MB for EF's 20 maps) or an octahedral two-channel encoding (shader change).

## Time and cache

- The editor compressed the Voyager scene's 37 textures in the background in about 11 s after the scene opened
  (231 MB of derived data). Until then the decoded textures show.
- Encoding times per texture (CMP_Core, all cores, default quality): 0.4 to 2.8 s for a 4096 BC7, 0.5 to 0.7 s for a
  4096 BC5, 0.4 s for a 4096 BC4, and 4.4 s for the 8192 `borg_greebles`.
- Packaging EF from the editor took 40 s from start to finish, with every texture already in the project's derived
  data. It prepared 61 textures: 23 colour, 9 normal, 9 mask and 20 surface-detail maps. A cold package
  (empty derived data) was not timed.

## Package size

| | Package |
| --- | --- |
| Source textures only | 1,084 MB |
| With prepared textures | 1,634 MB (+549 MB of `.htex`) |

Prepared textures are written beside their sources, and the sources still ship, because UI, scripts or shader graphs
may load the same files. BC data is also larger on disk than PNG: the 41 material sources are 238 MB, and their
prepared copies are larger. Not done yet:

- leaving out sources that only materials use;
- compressing the container (BC data compresses well with LZ-type codecs).

## Load and frame time

Scene-ready times are within run-to-run noise (0.56 to 0.94 s against 0.67 to 0.77 s). Frame times at 1920x1080 on
this GPU did not change: p50 16.66 ms at vsync, and p95 and p99 match. This GPU is not memory bound at these sizes, so
the saving matters for smaller GPUs (Steam Deck, Low and Medium tiers). None was measured here.

## Environment skies (BC6H)

Skies and reflection maps are BC6H when the GPU samples it and they exist. A package carries them per tier as
`<hdri>.<sky>_<reflections>_bc6h.henv`, and the editor's derived data has them once the editor has compressed them in
the background. Each tier gets its own sky width when compressed (`RenderQualityProfile::compressedSkyWidth`: 2048,
4096, 8192, 8192). Reflection widths are unchanged (128, 256, 512, 1024), and diffuse is the SH. Each of the three is
set separately.

The Voyager opening (SpaceNebula 8k), 1920x1080, capture at 3 s, cached loads:

| Tier | Half floats before | BC6H now | Cached load | PSNR against Ultra half floats (whole frame) |
| --- | --- | --- | --- | --- |
| Low | 1024 sky, 4.1 MB | 2048 sky, 2.0 MB | 44 → 22 ms | 33.0 → 34.2 dB |
| Medium | 2048, 16.3 MB | 4096, 8.0 MB | 124 → 62 ms | 34.3 → 37.1 dB |
| High | 4096, 65.3 MB | 8192, 32.2 MB | 316 → 167 ms | 40.6 → 56.0 dB |
| Ultra | 8192, 261.3 MB | 8192, 32.7 MB | 1,030 → 175 ms | 56.5 dB (BC6H against half floats, same size) |

The star field on Low is visibly sharper. Some stars show slight block shapes at 2x zoom. The Graveyard 8k sky in an EF
level (voy5, mostly interior) differs by 67 to 87 dB between half floats and BC6H.

Encoding cost: the full mip chain of an 8k HDRI as BC6H took 8.8 s. Packaging EF prepared both 8k HDRIs and the
editor's 1k studio sky for all tiers, adding 153 MB of `.henv` files (2 + 8 + 32 + 33 MB for each 8k sky). A game that
finds no `.henv`, or a GPU without BC6H, builds and caches half floats as before.

## Not covered

- Shader-graph textures. They are found only from a compiled graph and load decoded.
- Textures the original EF game data supplies at run time.
- macOS and ARM. They are not verified: CMP_Core's CPU detection is x86-only.
- Surface-detail object-space normals. The 7–17° 99th-percentile errors above are open, and nobody has checked them by eye at close range.

## Tests

- **Windows:** 108 of 109 pass. `CharacterEditorTests` did not run: Windows Application Control blocked the freshly relinked executable. This is an environment issue, not a test failure.
- **Linux (WSL Ubuntu 24.04, GCC 13):** everything builds and 102 of 103 pass, including `TextureBuildTests` (22/22). `AsyncResourcesTests` hangs presenting to its hidden window under WSLg (lavapipe, inside `vkQueuePresent` waiting on Wayland). A build of the previous commit (7eff7a11) hangs the same way, so the hang predates this work.

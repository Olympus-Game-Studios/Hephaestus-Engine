# Renderer Consolidation: final report

31 December 2026. Result of milestone C9 and the end of the [Renderer Consolidation](RENDERER_CONSOLIDATION_PLAN.md). The course of the work is in the [status document](RENDERER_CONSOLIDATION_STATUS.md).

- **Universal** is 19839aa (`feature/universal-rendering`), **Foundations** is 971d813 (`fix/no-qt-lottie`). Both are contained in `integration/renderer-consolidation`.
- C8 is d44ac90 and is pushed. The C9 commits are local.
- Everything was measured on one computer: Windows 11, i9-13900KF, 64 GB, RTX 4090 with driver 621.47. **No other graphics card has run this code.** A Linux build was tested in a container with a software driver.

## Contents

1. [Readiness](#1-readiness)
2. [What C9 changed](#2-what-c9-changed)
3. [Features](#3-features)
4. [Architecture](#4-architecture)
5. [Performance](#5-performance)
6. [Memory](#6-memory)
7. [Layered materials](#7-layered-materials)
8. [Pictures](#8-pictures)
9. [Stability](#9-stability)
10. [Hardware](#10-hardware)
11. [Integration audit](#11-integration-audit)
12. [Open defects](#12-open-defects)
13. [Performance exceptions](#13-performance-exceptions)
14. [Modeler](#14-modeler)
15. [Migration](#15-migration)
16. [Merging and rolling back](#16-merging-and-rolling-back)
17. [Technical debt](#17-technical-debt)
18. [Volumetrics](#18-volumetrics)
19. [Not checked](#19-not-checked)

## 1. Readiness

| Purpose | Ready? | Why, and what is missing |
|---|---|---|
| **Continued engine development** | **Yes** | Both histories are one engine, all tests pass, and the performance limits are met but for the listed exceptions |
| **Merging into main** | **Yes, after CI has passed** | main has no commits of its own since the branches split, so there are no conflicts. CI has never run on this branch, because it runs only for main and pull requests |
| **Internal game production** | **Yes, on Windows with NVIDIA cards** | Old projects open and package. Teams with other cards should first run the [validation package](#10-hardware) |
| **External developer testing** | **Not yet** | Needs one passing run each of the validation package on AMD, on Intel and on a card with 8 GB or less |
| **Public release** | **No** | As above, and in addition: Linux on a real graphics card and macOS tested or declared unsupported, a processor without AVX2 refused with a message, and a person's judgement of the pictures in real game content |

## 2. What C9 changed

| Commit | Change |
|---|---|
| ca429e3 | `--user-data <dir>` for packaged games. Tests started by hand no longer write into personal folders |
| 6e1b3f2 | Modeler patch: ray-traced lighting is a view option and off at first |
| 7d77063 | The first discrete GPU is chosen instead of the first one listed |
| 92cbf25 | Layered surfaces no longer read a glow map they do not show |
| ee9711c | Undo history ends with its scene |
| 6f41f3a | Material textures stay within the limits of smaller graphics drivers |
| abeda60 | Linux builds again and finds the built-in meshes |
| b0ebafe | Textures compressed at the same time come out right |
| 1a1a958 | Validation package for other computers |
| this commit | This report, the volumetrics plan revised |

**Checking on other systems and for a long time found eight faults.** All but the glow map read are older than the consolidation. Seven are fixed:

| Fault | Effect | Shown by |
|---|---|---|
| **Texture compression raced** | The first textures packaged or imported together had a few wrong blocks, up to 75 of 255 off, different ones each time. AMD's encoder marks its tables ready before it fills them | A test: 12 to 15 of 16 textures wrong before, 0 now |
| **More textures than small drivers allow** | The surface shader has 512 textures. Some drivers allow 200 images or 64 samplers for each shader stage, others 16 samplers. What happens beyond that is undefined | Simulated limits: 14 validation errors before, 0 now, same pictures |
| **Linux did not build** | One missing include | GCC 13 |
| **Linux did not draw built-in shapes** | `builtin://cube` lost a slash, and tests crashed on the missing mesh | Three test programs crashed before and pass now |
| **Undo could restore another scene** | Undo steps were kept by the scene's memory address and never removed. A later scene at the same address received them. They also filled memory: 4.6 GB after 180 edited and saved scenes | A test that fails without the fix |
| **Laptops would use the integrated GPU** when it is listed first | Slow without a message | By reading; there is no such computer here |
| **Layered surfaces read a glow map they do not show** | 0.001 to 0.003 ms | Measured |

The eighth is not fixed: GPU memory grows when the editor window is resized, see [open defects](#12-open-defects).

**Games packaged before b0ebafe should be packaged again.** The texture cache of a project renews itself.

## 3. Features

| Area | From Universal | From Foundations |
|---|---|---|
| Renderers | Standard Fidelity and Standard Performance, registry, capabilities, quality profiles, live quality changes | Settings of its passes, in the same table |
| Scene | `RenderScene`, incremental synchronisation, spatial index | FrameScene as input for applications without an ECS |
| Drawing | Instancing, culling, persistent instance rows and materials | Automatic mesh levels, surface detail, up to 4 camera views, render targets |
| Materials | Universal materials, graphs, compiler, cooking, compatibility reports | Layers, lightmaps, Multiply, vertex waves, glow maps |
| Temporal | – | Motion vectors, temporal accumulation, engine upscaler, FSR 1, FSR 3.1, dynamic resolution, depth of field, motion blur |
| Lighting | Shadow culling | Light grid, area lights, emissive lights, light importance, cached shadow tiles, camera-following GI, ray-traced reflections, screen-space reflections |
| Pipelines | Prepared before the first draw, checked cache file | Joined to the same preparation |
| Animation | – | Curves, clips, Sequencer, cinematics, physical cameras |
| Assets | – | `.he*` names, project upgrade, compressed textures and skies, automatic import, OpenEXR, background loading |
| Runtime | Scene load tracing, faster scene writer | Game modules, archives, video, runtime meshes, UI paths, UI in render targets, graphics settings screen |
| Tools | `renderer.*` automation, percentiles, baseline script | Frame benchmark, picture regression tests, Linux build |
| Libraries | – | `HephaestusFoundation`, `HephaestusQtViewport`, boundary tests |

Where both had their own version, one was chosen: Universal's for scene, batching, materials, pipelines and quality settings, Foundations' for passes, temporal work, lighting and assets. The full list of replaced code is in the status document, one table per milestone.

## 4. Architecture

```mermaid
flowchart TD
  Plugin[HephaestusPluginCore] --> Material[HephaestusMaterialCore]
  Material --> Foundation["HephaestusFoundation<br/>RenderScene, FrameSync, renderers,<br/>meshes, textures, Vulkan"]
  Foundation --> Runtime["HephaestusRuntime<br/>ECS, SceneSync, physics,<br/>scripting, audio, game UI"]
  Runtime --> Editor[HephaestusEditorCore]
  Runtime --> Game[HephaestusGame]
  Editor --> Engine[HephaestusEngine]
  Viewport["HephaestusQtViewport<br/>(Qt only)"] --> Engine
  Foundation --> Modeler[Hephaestus Modeler]
  Viewport --> Modeler
```

An arrow points from a library to what uses it. A frame:

```mermaid
flowchart LR
  ECS -->|SceneSync, changes only| RS[RenderScene]
  FS[FrameScene] -->|SyncFrameScene, compared by value| RS
  RS --> R{Registry}
  R --> F[Standard Fidelity]
  R --> P[Standard Performance]
  F & P --> S[Shadows] --> G[GI, reflections<br/>if enabled] --> M[Main pass] --> T[Temporal and<br/>upscaling if enabled] --> O[Post effects,<br/>tone map, overlays]
```

**Boundaries, each held by a test or the build:**

| Rule | Held by |
|---|---|
| Foundation includes no ECS, physics, scripting, game UI or Qt | Source test, and a program that links Foundation alone and draws in both renderers |
| Renderers draw only a `RenderScene` | Interface: `RenderFrame` takes nothing else |
| The engine never builds a `FrameScene` | Not enforced. True today: only the adapter and two tests name the type |
| The game has no Qt dependency | CI looks at the finished program |
| The material compiler is not in packages | Packaging test |
| Modeler links only Foundation and the viewport | Its own dependency check |

One specialization constant removes layers, lightmaps, glow maps, cut-outs and blending from the surface shader for materials that need none. No further variants exist or are recommended.

## 5. Performance

Frame time and GPU time in ms, medians, High, no frame limit, windowed. Scenes marked \* are new in C8 and have material layers, which Universal ignores and Foundations' build did not have as a scene, see [exceptions](#13-performance-exceptions).

**Standard Fidelity, 1080p**

| Scene | Frame ms | against Universal | against Foundations | Slowest 1% against Universal | GPU ms | against Universal | against Foundations |
|---|---|---|---|---|---|---|---|
| Static | 0.306 | -1.4% | -50.8% | -0.8% | 0.055 | -7.1% | -85.8% |
| Lighting | 0.320 | -9.9% | -87.6% | -7.2% | 0.070 | -33.0% | -87.6% |
| Materials 5,000 | 0.469 | -2.0% | -88.6% | -1.2% | 0.057 | -4.3% | -94.2% |
| Shadow lights 10,000 | 0.944 | -47.1% | -95.6% | -41.8% | 0.513 | -22.9% | -90.1% |
| Outdoor 10,000 | 0.937 | +0.8% | -90.9% | +1.8% | 0.253 | -7.5% | -92.3% |
| Animated | 0.476 | +2.0% | -78.9% | +1.2% | 0.082 | -27.4% | -95.4% |
| Transparent | 0.322 | -1.6% | -72.6% | -1.5% | 0.071 | -7.2% | -93.2% |
| Mixed 5,000 | 1.126 | +0.7% | -83.5% | +1.7% | 0.162 | -8.4% | -88.5% |
| Mix \* | 0.653 | +3.4% | – | +8.7% | 0.090 | -2.4% | – |
| Complex \* | 0.744 | +11.2% | – | +12.4% | 0.090 | -2.0% | – |

**Standard Performance, 1080p**

| Scene | Frame ms | against Universal | against Foundations | Slowest 1% against Universal | GPU ms | against Universal | against Foundations |
|---|---|---|---|---|---|---|---|
| Static | 0.290 | -0.3% | -45.0% | -0.2% | 0.039 | -2.4% | -62.5% |
| Lighting | 0.303 | -4.4% | -88.2% | -2.2% | 0.052 | -20.7% | -83.1% |
| Materials 5,000 | 0.454 | -2.5% | -87.1% | -2.0% | 0.039 | -6.7% | -87.8% |
| Shadow lights 10,000 | 0.877 | -32.1% | -94.2% | -27.1% | 0.387 | -8.6% | -90.1% |
| Outdoor 10,000 | 0.894 | +0.3% | -90.1% | +2.9% | 0.199 | -2.7% | -88.3% |
| Animated | 0.477 | +1.7% | -17.5% | +1.6% | 0.066 | -29.1% | -48.2% |
| Transparent | 0.303 | -1.1% | -46.5% | +1.6% | 0.052 | -6.3% | -59.8% |
| Mixed 5,000 | 1.100 | -0.1% | -82.6% | +1.3% | 0.136 | +0.3% | -88.8% |
| Mix \* | 0.618 | +3.4% | – | +8.4% | 0.063 | -7.9% | – |
| Complex \* | 0.690 | +9.6% | – | +12.4% | 0.067 | -3.8% | – |

**Standard Fidelity, 4K**

| Scene | Frame ms | against Universal | against Foundations | Slowest 1% against Universal | GPU ms | against Universal | against Foundations |
|---|---|---|---|---|---|---|---|
| Static | 0.426 | -1.1% | -65.8% | -1.0% | 0.143 | -3.0% | -82.2% |
| Lighting | 0.502 | -6.3% | -79.6% | +7.5% | 0.216 | -12.9% | -75.6% |
| Materials 5,000 | 0.477 | +0.7% | -87.6% | -0.6% | 0.127 | -2.5% | -86.0% |
| Shadow lights 10,000 | 1.163 | -35.2% | -94.5% | -23.7% | 0.869 | -13.4% | -86.7% |
| Outdoor 10,000 | 0.943 | +0.5% | -90.7% | +4.3% | 0.438 | -5.9% | -84.7% |
| Mix \* | 0.652 | +3.9% | – | +5.9% | 0.194 | -4.2% | – |
| Complex \* | 0.749 | +8.2% | – | +11.3% | 0.195 | -4.1% | – |

**Standard Performance, 4K**

| Scene | Frame ms | against Universal | against Foundations | Slowest 1% against Universal | GPU ms | against Universal | against Foundations |
|---|---|---|---|---|---|---|---|
| Static | 0.385 | -0.2% | -26.4% | -1.3% | 0.102 | -1.0% | -61.8% |
| Lighting | 0.450 | -1.6% | -82.0% | +0.2% | 0.165 | -4.1% | -71.7% |
| Materials 5,000 | 0.433 | -6.5% | -87.2% | -0.6% | 0.090 | -3.4% | -81.3% |
| Shadow lights 10,000 | 0.885 | -32.0% | -94.3% | -14.9% | 0.567 | -10.1% | -90.5% |
| Outdoor 10,000 | 0.901 | +1.1% | -89.8% | +5.1% | 0.319 | +0.3% | -82.7% |
| Mix \* | 0.616 | +3.4% | – | +5.8% | 0.141 | -6.7% | – |
| Complex \* | 0.689 | +7.3% | – | +13.8% | 0.147 | -4.0% | – |

Shadow lights and all layered scenes have 3 rounds, Animated 16, the others at 1080p 8. At 4K Lighting and Outdoor have 8 and the others 3. Foundations has 1 round. Animated and the repeated 4K scenes use the final build, the others the one before the last three engine changes; the final build was compared with that one in four scenes and is within 1.5% in frame time and 0.5% in GPU time, which is noise.

**Against the thresholds, without the layered scenes:**

| Requirement | Result | Met |
|---|---|---|
| GPU frame, +3% | -33 to +0.3% | **Yes** |
| Frame time, +3% | -47 to +2.0% | **Yes** |
| GPU memory, +5% | -32 to -8% | **Yes** |
| Main pass, +3% | -24 to +2.1%, but Mixed 5,000 in Performance at 1080p | **No**, 0.002 ms |
| Slowest 1% of frames, +5% | -42 to +4.3%, but Lighting in Fidelity +7.5% and Outdoor in Performance +5.1%, both at 4K | **No**, 0.06 ms each |
| Render CPU without synchronisation, +3% | up to +10% | **No**, at most 0.017 ms |
| Synchronisation and render CPU together | -61 to +3.6% | For information |
| Pipelines built while drawing, 0 | 0 | **Yes** |

**Start of a packaged game** until the first scene is ready (Mix, 6 rounds):

| | Fidelity C7 | Fidelity C9 | Performance C7 | Performance C9 |
|---|---|---|---|---|
| The driver has never seen the shaders | 1.51 s | 1.66 s | 1.14 s | 1.24 s |
| Warm, with the pipeline cache | 0.44 s | 0.45 s | 0.44 s | 0.44 s |

The first start is 0.1 to 0.15 s longer because of the lightweight surface variant approved in C8. Universal was not measured here, because it cannot keep its pipeline cache away from the personal one.

## 6. Memory

GPU memory of the process in MB, as Windows counts it. In brackets: against Universal, against Foundations. The limit was +5%.

| Scene | Fidelity 1080p | Performance 1080p | Fidelity 4K | Performance 4K |
|---|---|---|---|---|
| Static | 187 (-30.5%, -72.0%) | 137 (-10.2%, -79.5%) | 352 (-18.9%, -72.1%) | 270 (-8.2%, -78.6%) |
| Lighting | 220 (-18.2%, -67.1%) | 145 (-9.7%, -78.3%) | 385 (-11.3%, -69.5%) | 278 (-8.0%, -77.9%) |
| Materials 5,000 | 194 (-29.8%, -71.0%) | 135 (-15.1%, -79.7%) | 359 (-18.6%, -71.6%) | 277 (-8.0%, -78.0%) |
| Shadow lights 10,000 | 227 (-17.8%, -66.1%) | 143 (-14.4%, -78.5%) | 392 (-11.1%, -69.0%) | 285 (-7.8%, -77.4%) |
| Outdoor 10,000 | 194 (-29.8%, -71.0%) | 135 (-15.1%, -79.7%) | 359 (-18.6%, -71.6%) | 277 (-8.0%, -78.0%) |
| Animated | 202 (-31.7%, -78.1%) | 135 (-24.6%, -85.4%) | – | – |
| Transparent | 187 (-30.5%, -72.0%) | 137 (-10.2%, -79.5%) | – | – |
| Mixed 5,000 | 202 (-31.7%, -78.1%) | 135 (-24.6%, -85.4%) | – | – |
| Mix * | 194 (-29.8%, –) | 135 (-15.1%, –) | 359 (-18.6%, –) | 277 (-8.0%, –) |
| Complex * | 194 (-29.8%, –) | 135 (-15.1%, –) | 359 (-18.6%, –) | 277 (-8.0%, –) |

The architecture brings the reduction, not lower settings: large targets have their own allocations, shadow maps, bloom and GI targets exist only while used, and upload buffers are released.

## 7. Layered materials

Measured with a wall that fills a 4K picture, High. Milliseconds of the main pass.

| Material | Fidelity | Performance |
|---|---|---|
| Lit, no layers | 0.301 | 0.136 |
| 1, 2, 3, 4 layers of one colour | 0.100, 0.131, 0.159, 0.184 | 0.074, 0.102, 0.128, 0.153 |
| 1, 2, 3, 4 layers with a texture | 0.125, 0.179, 0.230, 0.284 | 0.095, 0.142, 0.188, 0.235 |
| 1, 2, 3, 4 layers with every feature | 0.148, 0.208, 0.273, 0.339 | 0.114, 0.172, 0.231, 0.292 |

- **Each layer adds the same:** about 0.027 ms with a colour, 0.05 ms with a texture and 0.06 ms with every feature. There is no cliff up to the maximum of 4.
- Layered surfaces are not lit by the scene, so in Fidelity three textured layers cost less than one lit surface.
- Scrolling, rotation, turbulence, environment mapping and alpha test cost nothing measurable. Stretch, waves, noise, specular and picture sequences cost 0.003 to 0.006 ms each.

**Against C7 with equal materials** (4K, Performance): lit surfaces -5% through the lightweight shader, one textured layer +2%, four +6% (0.013 ms on a full 4K screen). One cause was found and removed, the unused glow map read (0.001 to 0.003 ms). The rest was not traced. In Fidelity both are equal. The scenes Mix and Complex, with 5,000 materials each, are within 2% of C7 in Fidelity and 2 to 6% faster in Performance.

**CPU: the one thing to know about scale.** Materials written into the scene are compared with their previous value every frame, and layers make them larger. 5,000 objects that never change:

| Material of each object | Synchronisation | Main pass | GPU memory |
|---|---|---|---|
| Without layers | 0.20 ms | 0.040 ms | 194 MB |
| 1, 2, 3, 4 colour layers | 0.29, 0.37, 0.43, 0.50 ms | 0.047 ms with 4 | |
| 4 textured layers | 0.65 ms | 0.070 to 0.074 ms | 242 MB |
| **4 textured layers from a `.hematerial` file** | **0.16 ms** | 0.056 ms | |

That is about 18 ns for each object and layer. **Use material files for layered materials on many objects:** they are compared by name, and equal ones are drawn together. 5,000 different values instead of equal ones cost no more CPU time and up to 62 MB.

**Glow maps on compiled graphs work.** A graph that needs its own shader program was compared with the same surface as a plain material, both with a glow map: identical in the editor and in a Release package, in both renderers, without validation messages. By design the glow map belongs to the material, not to the graph, and multiplies the graph's emissive colour.

## 8. Pictures

| Comparison | Pictures | Result |
|---|---|---|
| C9 against C8 | 24: 12 scenes, Fidelity at Ultra and Performance at High | **Identical in every pixel** |
| Compiled graph against the same plain material, with a glow map | Editor and package, both renderers | Identical |
| Old project as it was against the same project upgraded | 12: 6 scenes of two projects, packaged | Identical. Before the texture fix, up to 0.14% of the pixels differed |
| Small driver limits simulated against real ones | 4 | Identical |
| Linux with a software driver against Windows | 6 | At most 0.25% of the pixels are more than 8 of 255 off, all on the animated character; mean difference 0.001 to 0.066 |
| The engine's own picture tests | 16 | Pass on Windows and on Linux |

Every one of these runs had the Vulkan validation layer loaded, except the graph comparison in the editor, and it reported nothing. The one known message is FSR 3.1's, see [hardware](#10-hardware). C8 compared the pictures with Universal and Foundations, and the differences explained there still hold, because C9 is identical to C8.

Nobody has judged real game content yet, only test scenes.

## 9. Stability

Release builds. The packaged game changed its scene about every four seconds, and in between the quality, upscaler, GI, shadow size and window size, with moving cameras and lights, a character and up to four camera views. In the editor, automation opened, edited, played, saved and resized.

| Run | Length | Scene loads | Result |
|---|---|---|---|
| Package, Fidelity | 60 min, 4.5 million frames | 855 | No error, clean end |
| Package, Fidelity and Performance | 20 min each | 285 each | No error, clean end |
| Package, Performance, FSR 1 and FSR 3.1 switched as well | 20 min | 285 | No error, clean end |
| Package with validation, both renderers and without ray tracing | 5, 5, 3 and 3 min | 181 in the first three | Nothing reported but FSR 3.1's known message |
| Editor, 120 scenes opened, 260 material edits, play, save | 10 min | 120 | No error |
| Editor with validation | 40 rounds | 40 | Nothing reported |
| Editor, project opened and closed | 6 times | | 6.7 s to open, 0.4 s to close, exit code 0 |

| Watched over the 60 minutes | First quarter | Last quarter |
|---|---|---|
| GPU memory, highest | 676 MB | 673 MB |
| Private memory, median | 1,068 MB | 1,134 MB |
| Working set, median | 423 MB | 490 MB |
| Handles, GDI and user objects | 904, 16, 30 | 906, 16, 30 |

- **GPU memory and descriptors do not grow.** All pools have a fixed size, and running out would have been an error.
- **Main memory still rises slowly:** after the first 20 minutes by about 1 MB each minute, which is 14 scene loads. It is not explained. It would matter to a game that changes scenes for many hours.
- **Frame spikes:** in the 20-minute runs every frame over 100 ms belongs to a scene load, most of them of the scene with 5,000 objects and inline layers. No spike came from drawing, a changed setting or a pipeline. One frame took 2.7 s, when the GI pipelines were compiled for the first time on this computer. The 60-minute run cannot say anything about spikes: builds ran beside it.
- **The first two 20-minute runs never used FSR,** because of a mistake in my test script. It was corrected for the 60-minute run and the third 20-minute run.
- The editor's memory levels off at 900 MB since the undo fix.

## 10. Hardware

| Platform | State |
|---|---|
| Windows 11, NVIDIA RTX 4090 24 GB | **Tested** in every way described here |
| The same without ray tracing (`HEPHAESTUS_DISABLE_RAY_TRACING=1`) | **Tested**: pictures, validation, long run. This checks the fallback, not another card |
| AMD on Windows | **Not tested.** Foundations' author ran FSR on an AMD integrated GPU before the merge |
| Intel on Windows | **Not tested** |
| Cards with 8 GB or less | **Not tested.** The largest measured use was 759 MB, in the long run with windows up to 3,278 pixels wide at Ultra with GI; see [memory](#6-memory) |
| Linux, software driver | **Tested in part:** Ubuntu 24.04, GCC 13, Mesa llvmpipe, without the editor. It builds, 127 of 129 tests pass, among them all picture tests, and a Release package draws three scenes in both renderers with a clean validation layer. Its pictures differ from Windows by at most 0.07 of 255 on average |
| Linux, real graphics card, and the editor on Linux | **Not tested** |
| macOS | **Not tested.** The preset exists and nobody has built it since the merge |

This computer has one graphics card and no integrated GPU, and no Mac is available.

**What is needed elsewhere is prepared.** [`tools/gpu_validation`](../../tools/gpu_validation/README.md) makes a folder that needs no installation: a packaged game with ten test scenes, the engine's picture tests, the Vulkan validation layer, a script and reference pictures. One command checks pictures, validation, every quality profile, the upscalers, speed, memory, the pipeline cache and a longer run, and writes one zip with `results.json`, a readable report and the hardware capabilities. It was run twice on this computer: 58 game starts and the 16 picture tests, with nothing to report. A wrong picture and a missing validation layer were given to it on purpose, and it reported both. The finished package is 35 MB as a zip, was unpacked elsewhere and run again, and is not in Git: `D:/OlympusGames/build/consolidation/hephaestus-gpu-validation.zip`.

**What could differ on other hardware**, from reading the code:

- *Memory:* the sun shadow atlas has 67 MB at High and 268 MB at Ultra, even if the sun is ray traced. On 8 GB cards Ultra at 4K with GI is the case to watch.
- *Ray queries* are used in the fragment shader when available. Intel and older AMD cards may be much slower there. The profiles do not know the vendor; `HEPHAESTUS_DISABLE_RAY_TRACING=1` or the settings turn it off.
- *Number of textures:* of 202 Windows drivers in a public database, some allow 200 images and 64 samplers. Every macOS report allows 256 images or fewer, and nearly all allow 16 samplers. The engine now uses descriptor pools with separate limits there. LunarG's desktop baseline of 2024 was simulated on this computer and is clean in both renderers. The baseline of 2022 is not enough, and the log says so.
- *FSR 3.1:* AMD's library declares one of its images (`rw_luma_history`) with another format than it has, which Vulkan calls undefined. The validation layer reports it on this card too. It is inside AMD's signed file and cannot be fixed here. On the simulated baseline a second message says that the output format needs a feature the baseline does not promise.
- *Depth formats* are asked for, not assumed. Subgroup operations are not used.

## 11. Integration audit

| Area | Result |
|---|---|
| Branches | Every branch on origin is contained, except `HTML-UI` (3 commits, January 2026, a removed HTML editor), `feature/steam-assets` (2, store pictures only) and **`feature/unreal-bridge`** (2, separate as decided) |
| Names | All tests, build targets, options, environment variables, automation tools, module functions, Lua functions, command-line options, editor actions and panels of both parents were compared by script. Nothing is missing without a replacement |
| Replaced | `RenderQualityTests` by `GraphicsSettingsTests`. The settings `upscaling`, `upscaler`, `targetFps`, `dynamicMin` and `meshDetail` by graphics settings, imported from both old files. `FrameSceneAdapter` by `SceneSync` and `FrameSync` |
| Shaders and materials | Interface version 5, material format 3. Older files are read; programs of older packages are compiled again |
| Scenes, prefabs, projects | Two projects from C4 and C7 were opened without and with the upgrade, played and packaged, with validation. The packages draw the same pictures |
| Graphics settings | `graphics.ini` and old project settings are imported once, tested |
| Plugins, game modules, runtime UI, Animation, Sequencer | Their test suites pass in Release and Debug. No sequence was made by hand in C9 |
| Editor and package | Same pictures for the same scene (at most 2 of 255, C8) |
| Renderer choice, profiles | Every profile in both renderers was drawn with validation, and switched every few seconds in the long run |
| Hardware detection | Adapter list, ray queries and memory are reported. Adapter choice corrected, see above |
| Cleanup | Clean end after every run, no Vulkan object left when the editor closes |
| Packaging | Release and Development packages build and run. 27.6 MB without scenes |
| Modeler | See [Modeler](#14-modeler) |

**Still excluded:** Unreal Bridge (it conflicts in six files at present: the changelog, `CMakeLists.txt`, two documents, and `AssetIntake.cpp` with its test), `HTML-UI`, and the store pictures.

## 12. Open defects

| Defect | Effect | Origin |
|---|---|---|
| **GPU memory grows when a window with a Vulkan view inside it is resized** | About 0.5 MB for each step of the size in the editor and Modeler, 0.1 MB in a game window. It returns when the program ends | Before the merge: the original Modeler with the original Foundations engine does it too |
| Glow maps are not saved for materials set on the entity itself, not reachable through automation, and not imported from glTF | The feature works for material files only | Foundations |
| Child lights use their local position | A light parented to a moving object stays behind | Both |
| Environment and ProbeVolume components are left out of prefabs | They have to be added again | Both |
| FSR 3.1 writes to an image declared with the wrong format | None seen on this card, undefined in principle. Inside AMD's library | Foundations |
| Upgrading a project on Linux leaves paths with backslashes unchanged | A project made on Windows should be upgraded there. Its test fails on Linux | Foundations |
| 5,000 objects with layers written into the scene take 0.25 s to load | A visible pause at scene changes; material files avoid it | Foundations |

**On the first:** the engine's own allocations stay the same to the byte, no Vulkan object is left at the end, and the validation layer reports nothing. Extra swapchains that never presented do not add to it, and neither do the present mode, the image usage, passing the old swapchain, a new surface, or waiting before the change. A run that replaced the swapchain 20,000 times reached 3.8 GB, so it has no limit. **The likely cause is the driver or Windows, which was not proven.** Next: see whether it happens on AMD or Intel, and send NVIDIA a small program. If it matters earlier, the viewport could wait with the new size until the mouse button is released.

## 13. Performance exceptions

No threshold was changed. The figures come from the repeated runs. "Approved" would need your decision, so all of these are **proposed**, except that C8 was approved with the first three listed.

| # | Exception | Relative | Absolute | Why it should stay |
|---|---|---|---|---|
| 1 | Render CPU alone, without synchronisation | Up to +10% (Transparent), Static +6.5 to +8%, Materials +3.5%, Mixed +3 to +5%, Outdoor +2 to +3% | 0.004 to 0.017 ms | Work moved here from synchronisation, which became faster. Both together are at most +3.6%, 0.007 ms. Two series of the same build differ by 6 to 9% |
| 2 | Frame time of layered scenes (Mix, Complex) | +3 to +11%, slowest 1% up to +14% | 0.02 to 0.08 ms with 5,000 materials | They draw something Universal does not. Without layers the same number of materials takes no longer. Files instead of inline materials avoid most of it |
| 3 | Main pass of Mixed 5,000 in Performance at 1080p | +9.5% in 8 rounds, +5% before | 0.002 ms of 0.024 ms | The steps of the GPU clock are half as large as the difference. The whole GPU frame is +0.3%. At 4K no main pass measured is above +0.4% |
| 4 | Slowest 1% at 4K: Lighting in Fidelity, Outdoor in Performance | +7.5%, +5.1% | 0.064 ms, 0.059 ms | New in C9. Lighting's median is 6% faster, so the distance grows while the frame does not get slower than 0.92 ms. The cause was not found. At 1080p both are within the limit |

**The two variations asked about are not regressions:**

- **Sun shadow pass.** It takes 0.359 to 0.431 ms depending on the window size, with the same shadow map. Universal varies in the same way (0.359 to 0.422 ms). The means are 0.391 and 0.386 ms, +1.3%. The likely cause is where the driver places the image in memory; that was not proven.
- **GPU time of Mixed 5,000.** 0.115 to 0.139 ms against 0.105 to 0.137 ms in Universal over eight window sizes, means 0.122 and 0.121 ms. With 8 rounds the difference is -8.4% in Fidelity and +0.3% in Performance.

Outdoor was +4.6% in a series of 3 rounds and is +0.8% and +0.3% with 8. Series of 3 rounds are not enough to judge 3%.

## 14. Modeler

The original repository was not changed. [MODELER_C8.md](MODELER_C8.md) has every number. To move Modeler to this engine:

1. Merge this branch, or publish it where Modeler's submodule can reach it.
2. In Modeler, from e81dfb8: `git apply <engine>/docs/universal-rendering/modeler-c8.patch`. It changes six files under `src/`.
3. Point the engine submodule at the merged commit and build. `HephaestusFoundation` and `HephaestusQtViewport` are the only libraries it links.
4. Run its two tests. Then look at one real document, with *View > Ray-Traced Lighting* off and on.

**Decision implemented:** ray-traced lighting is off while modelling, and the menu entry turns on what the original drew with. At equal settings the consolidated engine needs 6 to 49% less CPU and 9 to 67% less GPU time, except for a mesh of 16,000 faces, which is equal. Of the GPU memory, the architecture saves 156 MB with 25 objects (387 to 232 MB) and turning the light off another 122 MB. The final engine was built into the isolated copy again: its 2 tests and all 49 checks of its real window pass.

## 15. Migration

| What | How |
|---|---|
| Projects from before | Open them. The editor offers to upgrade files to the `.he*` names. Without the upgrade they work as before |
| Upgrade | One transaction with a backup in `.hephaestus/transactions/`. **Commit the project first:** the older engine cannot read upgraded files |
| Graphics settings | Imported once into `.hephaestus/graphics.json`. `graphics.ini` is kept. A newer `graphics.json` is never overwritten |
| Light shadows | New lights have a shadow strength of 1.0. Stored lights keep their value, those without one keep 0.7 |
| Ray-traced GI | Existing projects keep what they had |
| Materials with layers on many objects | Put them into `.hematerial` files, see [layered materials](#7-layered-materials) |
| Applications with a `FrameScene` | `CreateRenderer`, `SyncFrameScene`, then `RenderFrame`. See the [note on frame scenes](../code-notes/frame-scene.md) |
| Tests and scripts | `HEPHAESTUS_USER_DATA_ROOT` for editor, launcher and tests, `--user-data <dir>` for Release packages |

## 16. Merging and rolling back

**Before:** CI runs only for main and pull requests. Its configuration without Qt was built and tested on this computer instead: 130 of 130 tests pass. The configuration with Qt passes 135 of 135 in Release and in Debug. CI uses Visual Studio on windows-2022 and Qt 6.10.2, so its first run can still find something.

1. Push the C9 commits to `integration/renderer-consolidation`.
2. Open a pull request to main. CI then runs for the first time: both jobs, on machines without a GPU, where picture tests skip themselves.
3. Merge with a merge commit (`--no-ff`), not a squash. The stages stay searchable, and the whole can be taken back with one command. main is an ancestor, so there is nothing to resolve.
4. Tag main before and after (for example `pre-consolidation`, `renderer-consolidation-1.0`).
5. Move Modeler, then merge Unreal Bridge on its own.
6. Keep `feature/universal-rendering` and `fix/no-qt-lottie` until the first release after the merge.

**Rolling back**

| When | How |
|---|---|
| Before other work lands on main | `git revert -m 1 <merge>`, or a new branch from the tag |
| Later | Fix forward. If one stage is at fault, `git bisect` over the stage commits finds it; the stages are listed in the status document |
| Projects already upgraded | Restore the backup in `.hephaestus/transactions/`, or the project's own commit from before |
| Modeler | Put the submodule back to 971d813 and reverse the patch |

A revert of the merge also means that merging the same branch again later needs a revert of that revert.

## 17. Technical debt

- `EngineFrameRenderer.cpp` has 11,046 lines. Volumetrics should add its passes as files of their own.
- The sun shadow atlas is allocated when the sun is ray traced and the map is not needed (67 to 268 MB).
- Inline materials are compared by value every frame. A change counter on the component would make it free; it is not needed below several thousand layered objects.
- An edited mesh is uploaded whole.
- Dynamic resolution has never been seen to change the resolution. This card draws the heaviest scene at 4K Ultra in 1.3 ms, and the highest target allows 2.8 ms. A slower card will test it.
- Renderer diagnostics and material graphs are part of Foundation (0.5 MB of a host's program).
- The validation script has not been run on Linux or macOS.

## 18. Volumetrics

The [plan](ATMOSPHERE_AND_VOLUMETRICS_PLAN.md) was revised for this engine, in a copy on this branch. Your original in the other checkout is unchanged. **Nothing blocks the start of V0.** What was missing before now exists: sampled scene depth, separate passes, motion vectors and history resets, camera views, the light grid, and settings in one table.

| Step | Genuinely needed first |
|---|---|
| V0 | The merge, and your approval of the revised plan |
| V1 | A render pass file of its own instead of more code in `EngineFrameRenderer.cpp`; a decision how fog time behaves while the game is paused |
| V2 | The volume's history joined to the existing reset function; its targets created on demand, like bloom |
| V3 | Results from a second graphics card, because froxel sizes are chosen by cost |

Room in memory: Fidelity at 4K uses 352 to 392 MB, 49 to 82 MB less than Universal. Fog as planned fits into what the consolidation saved.

## 19. Not checked

- Any graphics card but this one, Linux beyond what the table in [hardware](#10-hardware) says, and macOS.
- A person working in the editor or Modeler for hours. The long editor run used automation.
- Real game content: all scenes are test scenes.
- Sound, input devices and networking under load.
- Why four textured layers cost 0.013 ms more than in C7 in Standard Performance.

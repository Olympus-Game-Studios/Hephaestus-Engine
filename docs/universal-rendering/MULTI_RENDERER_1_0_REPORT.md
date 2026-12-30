# Multi-Renderer 1.0 report

The combined A6 and A7 milestone, implemented 2026-12-25 on top of A5.3 (`a806afa`). Awaiting review.

Design: [MULTI_RENDERER_ARCHITECTURE.md](MULTI_RENDERER_ARCHITECTURE.md), [STANDARD_PERFORMANCE_ARCHITECTURE.md](STANDARD_PERFORMANCE_ARCHITECTURE.md). Production assessment: [PRODUCTION_RENDERING_CHECKPOINT.md](PRODUCTION_RENDERING_CHECKPOINT.md).

## 1. Summary

- Two renderers work in the editor, Play and packages: `standard.fidelity` (default; `standard` is an alias) and `standard.performance`.
- Fidelity draws the A5.3 picture and costs 6.9% less GPU time than A5.3.
- Performance costs 15.6% less GPU time than Fidelity **at equal settings**. Its smaller default settings bring that to 22.7%.
- Performance allocates 79 MB of images where Fidelity allocates 202 MB, in a scene without shadowed local lights.
- CPU gains are much smaller, and in scenes of 50,000 objects frame time is nearly the same with either renderer.
- All 92 tests pass in Release and Debug. Editor and package validation gave no Vulkan validation messages.
- **AMD and Intel GPUs were not tested.** Everything here is from one RTX 4090.

## 2. What was delivered

| Deliverable | Result |
|---|---|
| Registration | One profile and one registration per renderer. `spectra.reference`, `spectra.realtime` and `canvas` are reserved ids: never offered, never created |
| Project selection | `.hephaestus/graphics.json`, edited in **Project Settings > Graphics** |
| Startup selection | Before any renderer resource exists: command line, environment, player, profile, project. Every substitution is logged |
| Quality profiles | Low, Medium, High, Ultra, Custom, separate from the renderer. Live, except turning ray tracing on |
| Hardware validation and fallback | Device needs checked at start. Fallback only to renderers the project names, or from a player's or profile's choice to the project default. Otherwise an error dialog says why |
| Cooking | Only the programs and engine shaders the supported renderers need |
| Scripts | Lua `Graphics` functions read and set the player's choices |

An existing project has no `graphics.json` and gets Fidelity at High, which is what A5.3 did.

## 3. Method

Release editor at 2907×1347, native resolution, RTX 4090, driver 621.47. Four interleaved rounds, 60 warm-up and 300 measured frames per view, median of the rounds. Three more rounds on Material Graph and existing project scenes. GPU clocks were logged.

| Column | Meaning |
|---|---|
| A5.3 | The build at `a806afa` |
| Fidelity | `standard.fidelity`, High |
| Performance, equal settings | `standard.performance`, Ultra, which has Fidelity High's values without ray tracing. The difference from Fidelity is **architectural** |
| Performance, default | `standard.performance`, High. The further difference comes from **smaller settings** |

GPU times are only comparable at the same clock. The sums below use the 26 views that ran at a stable 2805 MHz. Six views ran at about 1050 to 1550 MHz because the GPU had too little to do: Vis_50000 none (Performance only), the three Outdoor_50000 views, Animated Play and Mixed_25000 Play. Their GPU times are left out. These sums weigh expensive views more than cheap ones.

No comparison with another engine was made, and none should be inferred.

## 4. Performance

### Totals over the 26 comparable views (ms)

| | A5.3 | Fidelity | Performance, equal settings | Performance, default |
|---|---|---|---|---|
| GPU median | 19.75 | 18.39 | 15.51 | 14.22 |
| CPU median | 28.22 | 27.68 | 26.34 | 24.30 |
| Frame interval median | 42.35 | 41.85 | 40.01 | 38.06 |

| Change | Fidelity vs A5.3 | Architecture: Performance vs Fidelity, equal settings | Settings: default vs equal settings | Performance default vs Fidelity |
|---|---|---|---|---|
| GPU | −6.9% | −15.6% | −8.4% | −22.7% |
| CPU | −1.9% | −4.8% | −7.8% | −12.2% |
| Frame interval | −1.2% | −4.4% | −4.9% | −9.1% |

### Single views, GPU median (ms)

| View | A5.3 | Fidelity | Performance, equal settings | Performance, default |
|---|---|---|---|---|
| Geometry 0 | 2.40 | 2.38 | 1.96 | 1.70 |
| Geometry 1 | 1.26 | 1.22 | 0.82 | 0.74 |
| Lighting 1 | 0.41 | 0.31 | 0.21 | 0.18 |
| Indoor_25000 room | 1.26 | 0.94 | 0.83 | 0.70 |
| Indoor_25000 corner | 1.72 | 1.35 | 1.22 | 1.04 |
| ShadowLights_10000 street | 0.72 | 0.61 | 0.45 | 0.40 |
| ShadowTowers courtyard | 0.24 | 0.24 | 0.17 | 0.13 |
| Vis_50000 all | 3.13 | 3.13 | 2.93 | 2.94 |
| Material Graph operations | 0.09 | 0.09 | 0.07 | 0.07 |
| 4,000 shared graph materials | 0.43 | 0.41 | 0.32 | 0.30 |
| FPS verification project | 0.18 | 0.14 | 0.10 | 0.10 |

Fidelity's gain comes from the light tiles and from skipping shadow lookups on surfaces that face away. In the Indoor room view the main scene pass fell from 0.663 to 0.342 ms.

### Tail latency

Sums over all 26 steady views, including the downclocked ones, in ms: CPU p99 62.8 / 62.8 / 59.1 / 55.4, interval p99 123.0 / 123.2 / 121.6 / 118.4 (A5.3, Fidelity, Performance equal, Performance default). One view went the other way: Animated Play CPU p99 1.32 / 1.35 / 2.29 / 2.16. Its medians are equal (0.13 to 0.15), its clocks were low, and the cause was not investigated.

**The A5.3 question, Outdoor_50000 overview p99.** With 300 frames p99 is the third-worst frame, so this was repeated with 1,200:

| CPU p99 (ms) | A5.2 | A5.3 |
|---|---|---|
| overview | 6.80 | 6.11 |
| edge | 8.96 | 8.28 |
| eye | 5.07 | 4.71 |

Six rounds, medians equal. The higher p99 reported in A5.3 is not a regression. In four further rounds of A5.3, Fidelity and Performance the overview p99 was 6.68, 6.56 and 6.52 ms.

### Memory and start-up

| | A5.3 and Fidelity | Performance, equal settings | Performance, default |
|---|---|---|---|
| Images, no shadowed local lights | 202 MB | 127 MB | 79 MB |
| Images, with shadowed local lights | 202 MB | 159 MB | 87 MB |
| All GPU allocations (VMA blocks) | 258 to 304 MB | 194 to 241 MB | 146 to 193 MB |

Process memory was about 1,335 MB for Fidelity and 1,221 MB for Performance.

Packaged start, Release, warm caches, six rounds, start to ready: Material Graph package 535.5 (A5.3), 543.0 (Fidelity), 526.0 ms (Performance); 5,000 object package 600.5, 605.5, 605.5. Scene opening is equal within noise. Start-up is not a reason to choose either renderer.

### What the numbers do not show

- Shading was the only thing made cheaper. A game limited by the CPU gains little from Standard Performance.
- An RTX 4090 hides bandwidth costs. The gain on smaller GPUs is probably larger, but that is an expectation, not a measurement.
- Render scale was not used in any number above.

## 5. Cooking

| Package (Release) | A5.3 folder | Fidelity only | Performance only | Both |
|---|---|---|---|---|
| Scenes project | 67 MB | 65.21 MB | 65.12 MB | 65.21 MB |
| Material Graph project | 17 MB | 16.31 MB | 12.96 MB | 16.31 MB |
| Large graph library | 177 MB | 179.24 MB | 103.82 MB | 179.24 MB |

The A5.3 column is rounded disk use, so small differences from it mean nothing. Supporting both renderers costs no more than Fidelity alone, because Performance reads the same raster programs. Performance alone leaves out ray traced programs: 145.5 to 70.2 MB of programs in the library project.

The surface shader changed, so graph programs in the derived data cache are compiled once more after updating.

## 6. Visual comparison

**Fidelity vs A5.3.** Graph validation, parameter edits, all six ray traced shadow captures and the packaged static scene are identical. In the 101-image parity set 90 were identical; 9 of the rest are Play captures, which differ between any two runs, and 2 had one differing pixel. The final build was spot-checked on 43 of those images: 38 identical, 3 Play captures, and 2 images with a largest difference of 4 of 255 on a negligible number of pixels. Probe lighting differs by at most 1 of 255 (one image by 4). Particles are random and differ on 0.05 to 0.07% of pixels.

**Performance vs Fidelity.** The intended differences, listed in [Visual differences](STANDARD_PERFORMANCE_ARCHITECTURE.md#visual-differences):

- Shadows have one softness and no cascade blending.
- Scenes with ray traced shadows differ on 7 to 8.5% of pixels.
- Scenes lit only by hardware ray traced probe volumes differ on about 27% of pixels, because those volumes give no light until baked.
- The Material Graph validation scene differs by at most 3 of 255.

## 7. Validation

"Clean" means exit code 0, no Vulkan validation message, no render scene verification mismatch and no fatal error.

| Level | Both renderers | Result |
|---|---|---|
| Unit and integration tests | n/a | 92 of 92, Release and Debug, final code |
| Release editor | graph validation, parameter and static switch edits, 2,000 shared materials, scene edits, lifecycle, effects, resize, picking and outlines, material, prefab and character previews | clean |
| Release editor, final code | graph validation, parameter edits | clean, captures identical |
| Debug editor | graph validation, parameter edits | clean |
| Debug editor | scene edits | **hangs** at `asset.trash`, killed. Same as A5.2 and A5.3 |
| Editor Play | animated and 5,000 and 25,000 object scenes | clean |
| Development and Release packages | Fidelity only, Performance only, both; scenes, graph and (Release) library projects | clean, no pipeline built at draw time, no graph fallback |
| Selection and failure in packages | 14 cases: defaults, alias, profile, player, command line, fallback, damaged and disallowed choices | correct. Disallowed, reserved or unknown renderers and a damaged project file show an error dialog |
| Live quality changes from Lua | 11 steps, Development and Release | clean |

In the last spot check on the benchmark project, three editor sessions could not be closed and were killed after their work was done, with no validation messages. A "Recover Unsaved Work" prompt left by the killed Debug sessions was open and blocks closing. The same final build closes normally in a project without such a prompt.

**Not tested:** AMD and Intel GPUs, laptop or integrated GPUs, a device without ray queries (only simulated by unit tests), sessions longer than about ten minutes, and the Low and Medium defaults on the hardware they are meant for.

## 8. Found and fixed during validation

| Problem | Fix |
|---|---|
| In the editor, on-demand targets never shrank after a scene that needed them | Released when a new scene is first drawn. Performance returns to 79 MB |
| Probe volumes that need ray tracing went dark on Performance without a word | One warning that says to bake the volume |
| Starting the editor with `--project` ignored the project's renderer, so the advice to restart could never work | The project is known before the renderer is made |
| Turning quality up on Fidelity reported that ray tracing waits for a restart when it did not | Quality is applied before the question is asked |
| Lua saved settings the renderer lacks as the player's choice | They are dropped |

## 9. Changes to know when reviewing

- The packaging error `PACKAGE_LAYER_COPY_FAILED` is now `PACKAGE_SETTINGS_COPY_FAILED`, because it covers `graphics.json` too.
- Render scale stretches with bilinear filtering and does not reduce target memory. The engine had no upscaler and none was added. The editor always draws at full scale.
- Material, prefab and character windows that are already open take quality changes when reopened.
- A different renderer needs a restart. Full runtime switching was out of scope.

## 10. Production readiness and next steps

**Ready to resume game production on NVIDIA hardware. Not ready for a public release until AMD and Intel are tested.** [The checkpoint](PRODUCTION_RENDERING_CHECKPOINT.md) lists the known limits, the remaining milestones and the recommendations. Spectra, Canvas and further rendering features each need their own approval.

Raw data: `build/rendering-baseline/mr1/` (not in the repository).

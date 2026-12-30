# Renderer Consolidation: integration design

Status: **approved 2026-12-27.** C0 to C9 are done on `integration/renderer-consolidation`, approved, not merged. The closeout is done but for CI, and the merge waits for approval. See the [final report](RENDERER_CONSOLIDATION_REPORT.md). Results, the tracked table and changes to this plan are in the [status document](RENDERER_CONSOLIDATION_STATUS.md). The text below is the design as it was reviewed.

This milestone combines the two development histories into one engine, before Atmosphere and Volumetrics starts. It replaces milestone I0 in the volumetrics plan (not on this branch).

| Name used here | Branch | Commit |
|---|---|---|
| **Universal** | `origin/feature/universal-rendering` | 19839aa |
| **Foundations** | `origin/fix/no-qt-lottie` | 971d813 |
| **Base** | `main`, where both started | ea15a53 |

How to read claims: **Measured** and **Verified** were run or read for this document. **Proposed** does not exist yet. **Inferred** follows from the code but was not run. File names without links are in Foundations and not in this checkout.

## Contents

1. [Summary and decisions needed](#1-summary-and-decisions-needed)
2. [Branch ancestry](#2-branch-ancestry)
3. [Baselines](#3-baselines)
4. [Feature inventory](#4-feature-inventory)
5. [Conflicting architectural decisions](#5-conflicting-architectural-decisions)
6. [RenderScene and FrameScene](#6-renderscene-and-framescene)
7. [Subsystem ownership](#7-subsystem-ownership)
8. [File-level conflicts](#8-file-level-conflicts)
9. [Semantic conflicts Git cannot detect](#9-semantic-conflicts-git-cannot-detect)
10. [Integration order and milestones](#10-integration-order-and-milestones)
11. [Performance regression prevention](#11-performance-regression-prevention)
12. [Material and scene compatibility](#12-material-and-scene-compatibility)
13. [Editor, runtime and standalone applications](#13-editor-runtime-and-standalone-applications)
14. [Testing and visual validation](#14-testing-and-visual-validation)
15. [Recovery and rollback](#15-recovery-and-rollback)
16. [Newer and unmerged branches](#16-newer-and-unmerged-branches)
17. [Risks, and what was not checked](#17-risks-and-what-was-not-checked)

---

## 1. Summary and decisions needed

**One merge source is enough.** 971d813 contains every Foundations-side branch, so nothing else has to be merged to get the renderer work, the Sequencer and the asset pipeline.

**Both branches are healthy on this machine.** Foundations had never been built here. It builds and passes 117 of 117 tests, after a one-line build fix that Universal already has. Universal passes 92 of 92.

**Universal is the right foundation, and the measurements confirm it.** With 5,000 to 10,000 objects, Foundations spends 10 to 21 times as much CPU time in its renderer, and takes 27 to 104 seconds to load scenes that Universal loads in under 70 ms ([3.2](#32-performance)). Two things need correcting first. Universal's retained scene cannot yet live inside the Foundation library, and its motion history has a defect that must be fixed before motion vectors use it ([9.4](#94-motion-history)).

**Merge in stages, not once.** Foundations' history is a straight line, and its renderer features arrived in mostly separate commits. Merging it at seven chosen points gives small conflicts, a build that can be tested at each point, and few enough changes per step to check each one. A single merge would put 5,410 conflicting lines of one file into one commit.

**The dangerous conflicts are the ones Git does not report.** Section 9 lists 24. Examples: the same material buffer bytes mean different things on each side, both sides call their different shader formats "version 2", and edits to Foundations' new material properties would never reach the GPU.

### Decisions needed

| # | Decision | Recommendation |
|---|---|---|
| Q1 | Merge strategy | Seven staged merges on one integration branch, in milestones C0 to C9 ([10](#10-integration-order-and-milestones)) |
| Q2 | FrameScene's future | Keep it only as an input description for standalone applications, converted into RenderScene. The engine itself stops using it ([6](#6-renderscene-and-framescene)) |
| Q3 | Where the renderers live | In `HephaestusFoundation`, so standalone applications keep a renderer without the ECS |
| Q4 | Settings file | `graphics.json` with Universal's setting table. Import `graphics.ini` once ([5.3](#53-quality-settings)) |
| Q5 | Should High turn on camera-following ray-traced GI? | Foundations does; Universal does not. Make it a setting: on for Fidelity High and Ultra, off for Performance. **This changes how existing Universal projects look at High** |
| Q6 | What Medium means | Foundations' Medium has no ray tracing; Universal's Fidelity Medium keeps it. Keep Universal's meaning, and convert Foundations' Medium to "Medium with ray tracing off" |
| Q7 | Default shadow strength for new lights | 1.0. Foundations changed it from 0.7 on purpose, because 0.7 let sunlight into closed rooms |
| Q8 | `feature/unreal-bridge` | Merge after consolidation, as its own small change ([16](#16-newer-and-unmerged-branches)) |

---

## 2. Branch ancestry

**Verified** after `git fetch origin`, 2026-12-27.

```text
ea15a53  main, 2026-11-19
 |
 +-- 10 commits -------------------------------> 19839aa  feature/universal-rendering
 |
 +-- 86 first-parent commits (103 in all):
      timelines, game modules, materials --> camera views, outline --> 54b5ab9 GI and temporal
      --> 24a4174 Sequencer, FSR, LOD --> cfc083a asset pipeline --> 158129b feature/rendering-foundations
      --> 31599c6 feature/game-modules --> 8a52459 feature/ui-vector-paths --> 971d813 fix/no-qt-lottie
```

Neither side has been merged to `main`.

| Branch | Position | Action |
|---|---|---|
| `feature/rendering-foundations`, `feature/game-modules`, `feature/ui-vector-paths` | Ancestors of 971d813 | Included |
| `feature/animation-mode`, `camera-preview`, `timeline`, `timeline-automation`, `dynamic-gi`, `probe-gi`, `material-graphs`, `usd-import`, `fix/editor-add-component-popup-and-naming`, `fix/runtime-lifecycle-test-timeline` | Ancestors of 971d813 | Included |
| `feature/unreal-bridge` | 2 commits in neither side | [Section 16](#16-newer-and-unmerged-branches) |
| `HTML-UI` | 3 commits from January 2026, in neither side | Not proposed |
| `feature/steam-assets` | 2 commits of store images | Unrelated to rendering |

**The seven commits after 158129b** add image decoding for game modules, emissive textures, UI paths, UI drawn into render targets, per-text fonts, mouse picking, a limit on loaded UI images and a Qt deploy fix. Two touch the renderer: emissive textures (31599c6) and UI render targets (487fd42).

| Size since the base | Universal | Foundations |
|---|---|---|
| Files changed | 234 | 589 |
| Lines | +39,134 / −4,289 | +91,760 / −6,466 |
| Files changed by both | 66 | 66 |

---

## 3. Baselines

### 3.1 Build and tests

**Measured** on this machine: RTX 4090, driver 621.47, Windows 11, Visual Studio 2022, Qt 6.12.1, Release.

| | Universal 19839aa | Foundations 971d813 |
|---|---|---|
| Build | Existing Release build of the same sources | Clean build succeeded, no errors |
| Tests | **92 of 92 passed** | **117 of 117 passed** |
| Shared tests | 80 | 80 |
| Own tests | 12 | 37 |
| Render regression | No equivalent | All cases passed |

Notes on the Foundations result:

- **As pushed, it silently builds without the editor on this machine.** `CMakeLists.txt` asks for Qt `WebEngineWidgets` as a required component. Its Positioning dependency is not installed here, so CMake resets `Qt6_FOUND` and drops the Qt editor with only a warning. Universal already uses `OPTIONAL_COMPONENTS`. I applied that one line in the throwaway worktree. **Universal's version must survive the merge.**
- **Render regression is weaker evidence here than it looks.** Its reference pictures come from an RTX 5090. On another GPU the test enforces only the frame counters and reports the pictures for information. They did match: all 16 pictures reached 58 dB or better, 10 of them exactly, with no pixel past the threshold.
- Not run: a Debug build, the Vulkan validation layer, editor Play by hand, and Linux or macOS.

### 3.2 Performance

**Measured** with packaged Release builds of each branch, at 1920×1080, on the same benchmark project and scene cameras. Runs were interleaved and GPU clocks logged. Values are medians.

- **Universal** runs at High with the present mode set to immediate.
- **Foundations** runs with vsync off and a fixed step, using its own `--benchmark` mode.
- The five small scenes were run 3 times, the 5,000-object scenes twice, and the 10,000-object scenes once.

**The features are not the same.** Foundations' High includes ray-traced GI and reflections that Universal does not have. Its Medium has no ray tracing, but includes SSR and the temporal resolve. Medium is the closer comparison.

**CPU time in the renderer per frame, ms**

| Scene | Objects | Universal Fidelity | Universal Performance | Foundations Medium | Foundations High |
|---|---|---|---|---|---|
| Static | 400 | 0.06 | 0.06 | 0.47 | 0.53 |
| Lighting | few, many lights | 0.15 | 0.10 | 2.42 | 2.42 |
| Animated | characters | 0.10 | 0.09 | 0.29 | 0.43 |
| Transparent | small | 0.08 | 0.07 | 0.46 | 0.56 |
| ShadowTowers | small | 0.07 | 0.07 | 0.50 | 0.60 |
| Materials | 5,000 | 0.24 | 0.21 | 2.88 | 3.40 |
| Mixed | 5,000 | 0.33 | 0.31 | 4.34 | 4.87 |
| Geometry | 10,000 | 0.37 | 0.39 | 7.83 * | 9.21 * |
| ShadowLights | 10,000 | 1.47 | 0.98 | 14.37 * | 20.76 * |

\* Foundations passed its limit of 1,024 materials in these scenes. It drew the rest with a default material and logged an error every frame, which adds some time.

**GPU time per frame, ms**

| Scene | Universal Fidelity | Universal Performance | Foundations Medium | of which temporal | Foundations High | of which ray tracing |
|---|---|---|---|---|---|---|
| Static | 0.06 | 0.04 | 0.18 | 0.04 | 0.45 | 0.22 |
| Lighting | 0.10 | 0.07 | 0.18 | 0.05 | 0.58 | 0.28 |
| Animated | 0.11 | 0.09 | 0.20 | 0.06 | 1.93 | 1.44 |
| Transparent | 0.08 | 0.06 | 0.33 | 0.05 | 1.15 | 0.46 |
| ShadowTowers | 0.12 | 0.07 | 0.28 | 0.04 | 1.39 | 0.39 |
| Materials | 0.06 | 0.04 | 0.18 | 0.05 | 0.46 | 0.27 |
| Mixed | 0.15 | 0.14 | 0.41 | 0.05 | 1.00 | 0.59 |
| Geometry | 0.58 | 0.42 | 0.71 | 0.05 | 0.93 | 0.29 |
| ShadowLights | 0.63 | 0.41 | 0.93 | 0.05 | 1.22 | 0.29 |

**Upscaling in Foundations at High: total GPU time, ms.** Quality draws 67% of each side.

| Scene | Native | Native AA | Quality, engine | Quality, FSR 3.1 |
|---|---|---|---|---|
| Static | 0.45 | 0.45 | 0.42 | 0.60 |
| Lighting | 0.58 | 0.58 | 0.48 | 0.66 |
| Animated | 1.93 | 1.93 | 1.74 | 1.98 |
| Transparent | 1.15 | 1.15 | 0.81 | 1.03 |
| ShadowTowers | 1.39 | 1.38 | 1.03 | 1.14 |

**Scene load time**

| Scene | Universal | Foundations |
|---|---|---|
| 5,000 objects (Materials, Mixed) | 33 to 36 ms | 27 to 28 s |
| 10,000 objects (Geometry, ShadowLights) | 61 to 67 ms | **104 s** |

What this shows:

1. **Universal's CPU architecture must be the base.** With 5,000 to 10,000 objects, Foundations' Medium spends about 10 to 21 times as much CPU time in the renderer.
2. **Foundations' loading problem disappears in the merge.** Universal fixed the shared JSON number parser in milestone A2 ([report](RENDERING_A2_REPORT.md)). Only Universal changed `Json.cpp`, so the fix merges cleanly. Its `SceneLoadScaling` test must be kept.
3. **The temporal resolve costs about 0.04 to 0.06 ms at Medium**, and it always runs. Native and Native AA therefore cost the same.
4. **FSR 3.1 did not pay for itself in three of five scenes** on this GPU at this resolution, because its pass costs about 0.22 to 0.31 ms. Slower GPUs and higher resolutions should favour it more. That was not measured.
5. **Foundations uses 2.4 ms of CPU on a tiny scene with many lights.** I have not found the cause. The light grid and shadow tile checks are the likely places. It must be profiled before that code is ported in C5 and C6.

Read these numbers with care:

- The two profilers are different. Draw and triangle counts are left out because each side counts them differently.
- Foundations' larger scenes ran at a 2,535 MHz GPU clock, and the others at about 2,800 MHz.
- One Foundations frame-time result varied by 39% between runs (ShadowTowers with FSR 3.1). Its GPU time was stable.

**Still missing. C0 must capture these:**

| Missing | Why |
|---|---|
| Foundations with the temporal resolve off | It has no switch. The stage time above is the best figure until a measuring build adds one |
| Foundations with 25,000 objects or more | Loading takes too long. A measuring build needs Universal's parser fix |
| GPU memory in Foundations | Its benchmark does not report it. Universal peaks at 205 to 231 MB in Fidelity and 100 to 127 MB in Performance |
| Moving cameras and objects | All cameras were still |
| Editor and Editor Play | Packaged Release only |
| Pictures of the same scene from both branches | Needed before C2, to know which differences already exist |

### 3.3 Where the baselines are kept

| Item | Location |
|---|---|
| Foundations worktree and build, detached | `D:/OlympusGames-foundations` |
| Logs, packages, results and the benchmark script | `D:/OlympusGames/build/consolidation` (ignored by Git) |
| Universal's own milestone baselines | `D:/OlympusGames/build/rendering-baseline/mr1` |

---

## 4. Feature inventory

### 4.1 Only in Universal

| Area | What |
|---|---|
| Renderer choice | `Renderer` interface, registry, Standard Fidelity and Standard Performance, capabilities, setting table, live quality changes |
| Scene | `RenderScene`: stable identities, incremental synchronization, content stamps, spatial index |
| Drawing | Automatic instancing with persistent rows, main and shadow view culling, skinned bounds, GPU mesh library with safe retirement |
| Materials | Universal materials, graph IR, Standard Material Compiler, compatibility reports, material store, persistent GPU materials, cooked programs, no compiler in packages |
| Pipelines | Preparation before the first draw, checksummed cache, late-creation counters |
| Tools | `renderer.*` automation, render profiling with percentiles, `tools/rendering_baseline.py`, scene load tracing, faster scene writer |
| Rules | [Performance charter](HEPHAESTUS_PERFORMANCE_CHARTER.md) and the A2 to A7 reports |

### 4.2 Only in Foundations

| Area | What |
|---|---|
| Temporal | Motion vectors, temporal resolve, upscaling, FSR 1, FSR 3.1, dynamic resolution, jitter, history resets, depth of field, motion blur |
| Targets | Sampled scene depth, separate scene and tone-map passes, up to 4 camera views, render targets, screenshots, frame export |
| Lighting | World light grid (1,024 lights), area lights, emissive lights, light importance, cached local shadow tiles, camera-following GI, ray-traced reflections, SSR, skinned meshes in the ray-traced scene |
| Geometry | Automatic mesh levels, surface detail baking |
| Materials | Layers, lightmaps, Multiply blending, vertex waves, emissive textures, 512 texture slots |
| Animation | Curves, clips, sequences, Sequencer, cinematics, motion rigs, physical cameras, timelines, undo per track |
| Assets | `.he*` names, project upgrade, native mesh and texture assets, BC and BC6H compression, environment resources, automatic import, OpenEXR |
| Loading | Background jobs, async uploads with a time budget, scenes prepared ahead |
| Game modules | `HPScriptHostAPI` additions, archive mounts, video, runtime meshes, picking, image decoding, Key Values |
| Game UI | Paths with holes, UI in render targets, fonts per text, letter spacing, image limit, graphics settings screen |
| Libraries | `HephaestusFoundation`, `HephaestusQtViewport`, `Hephaestus::*` aliases, two boundary tests, shader lookup beside the program |
| Tests and platforms | Render regression, frame benchmark, image compare, Linux build |

### 4.3 In both, built separately

These need one owner each, chosen in [section 7](#7-subsystem-ownership): instancing, frustum culling, GPU timers, frame statistics, pipeline cache file, quality profiles, texture slot sharing, removal of `texturesWarmed`, a renderer input that hides the ECS, and crash report addresses.

---

## 5. Conflicting architectural decisions

### 5.1 Renderer input

Covered in [section 6](#6-renderscene-and-framescene).

### 5.2 Frame structure

| | Universal | Foundations | Consolidated (proposed) |
|---|---|---|---|
| Main pass | One pass with two subpasses, split in two when bloom runs | Always split | Foundations' split, built from Universal's existing `sceneOnly` and `resume` passes |
| Depth | Attachment only | Stored and sampled | Sampled usage always. Stored only when something reads it |
| Colour format | Chosen per renderer (Performance uses B10G11R11) | Fixed RGBA16F | Per renderer. Temporal history stays RGBA16F because it keeps depth in alpha |
| Temporal resolve | None | **Runs on every frame, even with upscaling set to Native** | Runs only when something needs it |

The last row matters most. Foundations has no way to turn the temporal resolve off, in games or in the editor. Universal's charter says an unused feature costs nothing, so consolidation adds a real off switch. With temporal, SSR, depth of field, motion blur and upscaling all off, no history is allocated and no resolve is recorded.

### 5.3 Quality settings

| | Universal | Foundations |
|---|---|---|
| Choice | Renderer, then profile low to ultra or custom | One tier, Low to Ultra |
| Settings | Table of 13 named settings | Fixed profile per tier |
| Resolution | `renderScale`, simple bilinear | Upscale mode, upscaler, target frame rate, range |
| Saved in | `graphics.json` for project and player | `project_settings.json`, `game.ini`, `graphics.ini` |

**Proposed:** Universal's table is the only model. It gains `upscaleMode`, `upscaler`, `targetFps`, `dynamicMin`, `dynamicMax`, `temporal`, `dynamicGi`, `reflections`, `skySize`, `reflectionSize` and `meshDetail`. `renderScale` stays as the custom scale for the same upscaler, so only one system controls resolution. Old Foundations files are read once and converted.

New capabilities go in `RendererCapability`, so features ask what a renderer can do and never check its name.

| Feature | Standard Fidelity | Standard Performance |
|---|---|---|
| Motion vectors, temporal, FSR 1, dynamic resolution, light grid, mesh levels, shadow tile cache, lightmaps, layers, camera views, render targets | Yes | Yes |
| FSR 3.1, SSR, depth of field, motion blur | Yes | Yes, off by default |
| Ray-traced reflections and shadows, camera-following GI, skinned ray tracing | Yes | No: this renderer has no ray-traced programs |

### 5.4 Materials

Universal lowers every material to one renderer-independent form. Foundations adds features directly to the component and the shader. **Proposed:** Universal's path stays the only one, and its material form learns each Foundations feature. Until it can express a feature, that material is reported as incompatible. It is never drawn wrongly without a message.

### 5.5 Drawing

| | Universal | Foundations | Keep |
|---|---|---|---|
| Batching | Sorted batches, persistent rows, only changes uploaded | Merges neighbouring identical draws | Universal |
| Culling | Main and every shadow view, skinned included | Main view, static meshes only | Universal |
| Materials | Changed entries only | Rebuilt every frame | Universal |
| Mesh levels | None | With hysteresis per part | Foundations, choosing the index range inside Universal's batch key |
| Lights | 16 + 16, screen tiles | 1,024, world grid | Foundations. Screen tiles belong to one view and cannot serve camera views |
| Local shadow cache | None | By tile signature | Foundations, with the signature built from Universal's change stamps |

---

## 6. RenderScene and FrameScene

### 6.1 What each does well

| | `RenderScene` | `FrameScene` |
|---|---|---|
| Lifetime | Kept between frames, updated where things changed | Filled again before every call |
| Identity | `RenderObjectId` with generations | A host-chosen `RenderId`, and a scene key |
| Previous transforms | Kept in the scene | Kept in the renderer's own map |
| Without the ECS | **No.** It includes entt, `Components.h` and `Scene.h` | Yes. This is its main benefit |
| Who uses it | Both Standard renderers | Editor, Play, games, tests and, according to Foundations' own notes, Hephaestus Modeler |

**Verified:** Universal's renderer reads only `const RenderScene*` while drawing. The registry is touched in `RenderScene::Synchronize` and in one probe-baking helper. The ECS dependency is therefore in the filling code, not in the renderer.

### 6.2 Recommendation

Split `RenderScene` into retained data and the code that fills it. Give it two ways to be filled.

```mermaid
flowchart LR
    subgraph Runtime["HephaestusRuntime (ECS)"]
        S[Scene registry] --> SY[SceneSync]
    end
    subgraph Standalone["Standalone application, no ECS"]
        A[Its own data] --> FS[FrameScene description] --> FY[FrameSync]
        A -.or directly.-> W
    end
    subgraph Foundation["HephaestusFoundation"]
        W[RenderScene writer: upsert, remove, end] --> RS[(RenderScene: the only scene)]
        RS --> F[Standard Fidelity]
        RS --> P[Standard Performance]
    end
    SY --> W
    FY --> W
```

| Part | Library | Role |
|---|---|---|
| `RenderScene` | Foundation | Records, identities, change stamps, spatial index. No entt, no component headers |
| Writer | Foundation | Create or update a record by host id, remove it, finish. The only way to change a scene |
| `SceneSync` | Runtime | Today's `Synchronize`, unchanged in method: compares component values and writes only differences |
| `FrameScene` + `FrameSync` | Foundation | Optional input for standalone hosts. Compares by `RenderId` and calls the same writer |

**FrameScene survives as an input description only.** Nothing draws it and nothing stores it.

- **No second representation.** Renderers accept `RenderScene` and nothing else.
- **No duplicate ownership.** `FrameScene` holds pointers that are valid only during the call. `RenderScene` owns the copies.
- **No extra cost for games or the editor.** They use `SceneSync` directly and never build a `FrameScene`.
- **Standalone hosts choose.** A small tool can fill a `FrameScene` each frame and pay for the comparison. A large one can call the writer only when something changes, and pays nothing for the rest. The first form is what Modeler's existing calls look like.

**Rejected alternatives**

| Alternative | Why not |
|---|---|
| Send everything through `FrameScene` | Rebuilds a full mesh list every frame and loses the incremental synchronization of A5.2 |
| Delete `FrameScene` now | Breaks Modeler for no gain. The adapter is small, and can go when Modeler uses the writer |
| Move renderers out of Foundation | Quick, but standalone applications lose the renderer |

### 6.3 What RenderScene must gain

| Addition | Needed for |
|---|---|
| Previous drawn matrix, and correct settling ([9.4](#94-motion-history)) | Motion vectors |
| Previous bone palette | Motion on characters |
| Light right axis, size, importance and "adds to baked light" | Area lights, light grid |
| Render target name on a mesh | Render targets. Without it those meshes would appear in the world |
| Camera lens and "cinematic holds the view" | Depth of field, motion blur, Sequencer cameras |
| All Foundations material fields in the comparison | Correct updates |
| A cut marker and a scene generation | History resets |

### 6.4 Proof required

- `FoundationBoundaryIncludes` and `FoundationBoundaryLink` pass with `RenderScene` and both renderers inside Foundation.
- A new test fills the same small scene through `SceneSync`, `FrameSync` and the writer, and expects identical records and pictures.
- Synchronization time on the A5.2 benchmark scenes stays within the gate in [section 11](#11-performance-regression-prevention).
- Modeler builds against the result. **Its repository is not on this machine, so this needs your other machine or a checkout here.**

---

## 7. Subsystem ownership

"Method" says how the other side's work arrives. Nothing is dropped.

| Subsystem | Owner | Method |
|---|---|---|
| Renderer interface, registry, capabilities | Universal | Add Foundations' operations: camera views, upload budget, pending resources, history reset, overlay hook |
| Render scene | Universal | Split as in section 6 |
| ECS extraction | Universal's sync | Port `FrameSceneAdapter`'s behaviour, then remove it from Runtime |
| Batching, culling, instance rows, GPU materials | Universal | Drop Foundations' versions after their tests pass on Universal's |
| Pass structure, sampled depth | Foundations | Built on Universal's split passes |
| Motion vectors, temporal, FSR, dynamic resolution, post effects | Foundations | Keep the files. Rewrite only how they receive draws |
| History resets | New, small | One function that both sides' triggers call ([9.5](#95-other-rendering-conflicts)) |
| Light grid, light importance, shadow tile cache | Foundations | Read RenderScene lights and stamps |
| GI, reflections, ray-traced scene | Foundations | Keep Universal's fixes in `ProbeGI` and `ProbeRayTracer` |
| Mesh levels, surface detail | Foundations | Index range in the batch key, detail in the material key |
| Material model, compiler, cooking | Universal | Extend it with Foundations' features |
| Material file reading and writing | Universal's `MaterialAsset` | Add Foundations' keys |
| GPU mesh ownership | Universal's `GpuMeshLibrary` | Async loading uploads through it |
| Texture slots, async preparation, uploads | Foundations | Slots in use by cached materials must be marked as used |
| Pipeline creation and cache | Universal | Foundations' pipelines join preparation |
| Quality and settings | Universal | As in 5.3 |
| Profiling | Both, joined | Universal's samples are the source. Foundations' benchmark, CSV and `render.stats` read them |
| Asset pipeline, native names, project upgrade | Foundations | Universal's tools and tests learn the new names |
| Animation, Sequencer, cinematics, audio, video | Foundations | As is |
| Scene file writer | Universal's faster writer | With Foundations' fields |
| Lua and game modules | Foundations | Host calls go through `Renderer` and `GpuMeshLibrary` |
| Game UI | Foundations | Universal's shared device services |
| Library layout | Foundations | Add `HephaestusMaterialCore` below Foundation. The material compiler stays out of packages |

---

## 8. File-level conflicts

**Verified** with an in-memory trial merge of 19839aa and 971d813. No branch, index or file changed.

**43 files conflict, with 240 regions and 9,442 lines inside them.** The seven newest commits added no conflicting files and 38 lines.

| File | Regions | Lines | Difficulty | Approach |
|---|---|---|---|---|
| `engine/Gfx/EngineFrameRenderer.cpp` | 114 | 5,410 | **Very high** | By feature, never by side. This is why the merge is staged |
| `engine/Gfx/EngineFrameRenderer.h` | 18 | 983 | High | Universal's class, Foundations' members |
| `engine/Scene/SceneSerializer.cpp` | 5 | 535 | High | Universal's writer. One region needs both sides at once: Universal's file opening with Foundations' path lookup. Either alone breaks loading |
| `engine/Game/GameMain.cpp` | 10 | 223 | High | Merge by hand. Contains hidden breaks outside the regions ([9.6](#96-host-and-settings-conflicts)) |
| `engine/Automation/ViewportAutomation.cpp`, `.h` | 2 | 220 | Low | Keep both tool sets |
| `engine/Scripting/LuaScriptEngine.cpp` | 3 | 194 | Medium | Keep every function name |
| `engine/Gfx/VulkanPipeline.cpp`, `.h` | 7 | 191 | High | Vertex format, blend modes, push constants |
| `engine/Gfx/ProbeGI.cpp`, `.h` | 14 | 203 | High | Foundations' cascades, Universal's scene input |
| `shaders/triangle_skinned.vert`, `triangle.vert`, `shadowmap.vert` | 5 | 220 | High | Instance rows from Universal, waves and lightmap UV from Foundations |
| `CHANGELOG.md` | 3 | 162 | Low | Keep all entries |
| `engine/UI/MaterialEditor/MaterialAssetSerializer.cpp` | 2 | 138 | High | Universal's shared reader, with Foundations' keys added |
| `CMakeLists.txt` | 6 | 132 | High | Foundations' libraries, Universal's targets, Universal's Qt fix |
| `shaders/triangle.frag` | 6 | 127 | High | New binding table ([9.1](#91-gpu-layouts)) |
| `engine/UI/QtEditor/EditorMainWindow.cpp`, `QtEditorEngine.cpp` | 12 | 173 | Medium | Combine |
| `engine/Scene/Components.h` | 1 | 87 | Low | **Misleading.** Take Foundations: it already contains Universal's only change |
| `engine/Build/PackageStager.cpp` | 3 | 73 | Medium | Combine the filters. The two sides pass different path forms |
| `engine/Core/EngineLog.cpp` | 1 | 45 | Low | Foundations. It also records the call stack |
| `CharacterLuaTests.cpp`, `MaterialShaderCompiler.cpp`, `CompiledMaterialShader.h`, `CharacterRuntimeGpu.cpp`, `PackagedAutomation.cpp`, `SettingsWindow.cpp`, `VulkanHUIRenderer.cpp` | 10 | 108 | Medium | Case by case. `CompiledMaterialShader.h` looks like a comment change and is not ([9.2](#92-materials)) |
| `VulkanDevice`, `VulkanSwapchain`, `VulkanTexture`, `VulkanGizmo`, `VulkanLightGizmo`, `ProbeRayTracer` | 11 | 153 | Medium | Combine |
| `lighting_common.glsl`, `tonemap.frag`, `bloom.comp` | 5 | 36 | Medium | Follow the pass structure |
| `docs/code-notes/hephaestus.md`, `docs/user-guide/packaging.md` | 2 | 14 | Low | Combine |

A further **23 files changed on both sides and merge without a conflict**. They still need reading, because several of the problems in section 9 are in them or caused by them. Main ones: `ProjectValidator.cpp`, `PluginSystem.cpp`, `MaterialGraphQtEditorDialog.cpp`, `QtEditorEngine.h`, `LuaScriptEngine.h`, `MeshAsset.h`, `RuntimeSceneLifecycleTests.cpp` and `shadowmap_masked.frag`.

---

## 9. Semantic conflicts Git cannot detect

Each of these can merge, and some can build and pass tests, while being wrong. Found by reading both sides. Rows marked † were also re-read by hand for this document.

### 9.1 GPU layouts

| # | Conflict | Effect | Resolution |
|---|---|---|---|
| 1 | Material buffer bytes 136 and 140 are graph parameters in Universal, and lightmap use and slot in Foundations. The texture slots after them are at the same offset, so the size checks still pass | Wrong lightmaps, or wrong graph values | Move the lightmap pair after Universal's data. Check every offset at compile time |
| 2 | Lighting buffer from byte 4976: screen light tiles in one, reflection and light grid values in the other | Wrong lighting | Foundations' block. The screen tiles go away with the light grid |
| 3 | Set 0 bindings 7, 8 and 9 mean instance rows, instance stream and graph parameters, or previous frame, matrices and grid lights † | Wrong buffer read | Universal keeps 7 to 9. Foundations moves to 10, 11 and 12 |
| 4 | Vertices are 44 bytes in Universal and 52 in Foundations. **Universal writes `sizeof(float) * 11` by hand in two places in `EngineFrameRenderer.cpp` (lines 2873 and 7933)** † | Scrambled geometry. Foundations already shipped and fixed this exact bug in its shadow maps | Use `sizeof(Vertex)`. A test covers every pipeline's stride |
| 5 | The masked shadow push constant holds different matrices, and `shadowmap_masked.frag` merges without a conflict † | Cut-out shadows in the wrong place | Universal's form |
| 6 | Texture slot limit: 128 or 512, in C++ and in several shaders † | Out-of-range access | 512, from one shared definition |

### 9.2 Materials

| # | Conflict | Effect | Resolution |
|---|---|---|---|
| 7 | Both sides set `kMaterialShaderInterfaceVersion` to 2 for different formats. Universal also accepts version 1 † | Old compiled shaders load and read wrong data | Version 3, and accept nothing older |
| 8 | Universal's blend mode conversion treats an unknown mode as opaque. Foundations adds Multiply and Multiply 2x † | Decals and stains become solid | Add both. Unknown modes become a compatibility error |
| 9 | Universal's material reader keeps unknown keys but ignores them: layers, lightmap, emissive texture, emissive light, waves | Those materials draw without the feature | Read them, and add capability bits |
| 10 | `SameMaterial` in `RenderScene.cpp` lists fields by hand. Foundations' new fields are not in it † | **Edits, undo and Sequencer changes to them never reach the GPU.** The verification mode uses the same list, so it cannot find this | Add them. A test changes every field and expects a new revision |
| 11 | Compiling a graph clears layers, lightmap and waves. This bug is already in Foundations | Lost authored data | Fix while porting |
| 12 | Foundations frees texture slots not used recently. Universal's cached materials skip the call that marks them as used (inferred) | Live textures replaced after a while | Mark slots of every drawn material |

### 9.3 Names and libraries

| # | Conflict | Effect | Resolution |
|---|---|---|---|
| 13 | `RenderLight`, `RenderEnvironment` and `RenderProbeVolume` exist on both sides, in different namespaces, with different contents | The compiler may pick the wrong one, depending on includes | Rename Universal's records first, in C1 |
| 14 | `FrameSceneAdapter` arrives as a new file without a conflict, and calls functions Universal's renderer does not have | Build failure at best | Port its behaviour, then remove it |
| 15 | Foundation's sources include `RenderScene.h`, which includes the ECS | Boundary tests fail | The split in section 6 |
| 16 | On systems without the SDK's glslang, the merged CMake file gives the compiler to a library that no longer holds it | Material compiler missing on Linux, with no error | Point it to `HephaestusStandardMaterialCompiler` |

### 9.4 Motion history

`RenderObject` already has `previousWorld`, and nothing reads it yet. **It has two defects that would appear only once motion vectors use it** †:

| # | Defect | Effect |
|---|---|---|
| 17 | After an object stops, its previous matrix catches up without marking the record as changed. Copies on the GPU keep the old value | Permanent blur on objects that have stopped |
| 18 | The catch-up is skipped when the object changes for another reason in the same frame, and is never retried. A character that stops walking but keeps animating does this | The same, on characters |

**Fix:** catch up every object that did not *move* this frame. Do not store previous matrices in the persistent rows. Write a small separate motion buffer each frame, holding only objects that moved. Static scenes then upload nothing, and object motion no longer needs Foundations' 192-byte push constant, which is above the 128 bytes Vulkan guarantees.

Expected behaviour, each with a test:

| Case | Motion |
|---|---|
| First frame of an object, or after a cut | None |
| Object comes back into view | Correct at once, because hidden records are still synchronized. Foundations has a one-frame gap here |
| Skinned mesh | From the previous pose |
| First-person view model | Fixed to the screen |
| Particles and transparent surfaces | Marked reactive |
| Mesh level changes | Same index range as the visible draw |

### 9.5 Other rendering conflicts

| # | Conflict | Effect | Resolution |
|---|---|---|---|
| 19 | **Existing Foundations bug:** drawing a camera view overwrites the main view's previous camera matrix † | Wrong object motion while a camera preview is open | Per-view state |
| 20 | **Existing Foundations bug:** camera views never notice a scene change, because the main view records it first † | Old scene ghosting in previews | Per-view scene key |
| 21 | History resets are decided in several places, and miss large rotations and quality changes | Smearing | One reset function. Triggers: new scene, scene generation, cut marker, large rotation or move, resize, quality change, entering or leaving Play |

### 9.6 Host and settings conflicts

| # | Conflict | Effect | Resolution |
|---|---|---|---|
| 22 | `--quality` is read twice in the merged `GameMain.cpp`. Foundations' branch comes first, so Universal's never runs † | The profile option silently does nothing | One option feeding Universal's settings |
| 23 | Preparing the next scene while one is drawn. Universal's material cache releases everything when the scene pointer changes | The current scene loses its materials during a transition | A second `RenderScene` for preparation, and a prepare path that releases nothing |
| 24 | `tools/rendering_baseline.py` copies `.hpscene` files that Foundations renamed. Packages also skip ray-traced shaders by a list of two names, while Foundations has more | Benchmarks break, and packages carry unused shaders | Update both |

**The plugin interface is safe.** Universal did not change it, so Foundations' additions to `HPScriptHostAPI` merge without a layout conflict.

---

## 10. Integration order and milestones

### 10.1 Why stages

Trial merges of Universal with successive points of Foundations' history (**Verified**):

| Up to | Contents added | Conflicting files | Conflict lines | Renderer file lines |
|---|---|---|---|---|
| 3f34e33 | Game modules, layers, lightmaps, render targets, timelines | 11 | 1,717 | 963 |
| 515521d | Camera views, outline, material waves | 16 | 3,288 | 2,244 |
| ca1c9a0 | Quality tiers, temporal, SSR, GI, timers | 32 | 5,053 | 2,895 |
| 24a4174 | Sequencer, upscaling, motion, FSR, light grid, mesh levels | 34 | 6,124 | 3,572 |
| 754fa92 | Second pass on geometry, lighting and cinematics | 37 | 6,945 | 4,043 |
| cfc083a | Async loading, environments, textures, native assets | 39 | 7,663 | 4,334 |
| 971d813 | Foundation library, FrameScene, UI, module additions | 43 | 9,442 | 5,410 |

The numbers are cumulative. In a staged merge, regions already resolved mostly do not return, so each stage is much smaller than its row. The last stage is large mainly because Foundations rewrote the renderer to read `FrameScene`. Universal already solved that, so much of it is replaced and not re-merged.

| | One merge | Staged merges | Port features by hand |
|---|---|---|---|
| Conflicts per step | 9,442 lines at once | Part of that | None |
| Can test between steps | No | **Yes** | Yes |
| Risk of losing a feature silently | High. Git considers everything merged afterwards | Low. Each stage's diff is small enough to check line by line | High |
| History kept | Yes | **Yes** | No |

### 10.2 Milestones

All work happens on a new branch, `integration/renderer-consolidation`, in its own worktree, starting from 19839aa. Each milestone is built, tested, measured and reported before the next.

| | Milestone | Contains | Exit criteria |
|---|---|---|---|
| **C0** | Baselines | This document, plus what [3.2](#32-performance) lists as missing. Foundations' regression references recorded for this GPU. A "temporal off" build of Foundations for measuring only | Both baselines complete and repeatable |
| **C1** | Preparation | No merge. On Universal: split `RenderScene`, rename the three clashing types, fix strides, fix motion settling (17, 18), field-by-field material test, one binding table shared by C++ and shaders | 92 tests pass. Pictures identical to 19839aa. No slower |
| **C2** | Merge to 3f34e33 | Layers, lightmaps, Multiply, 512 slots, render targets, game modules, timelines | Material format version 3. Every new material feature drawn through Universal's path in both renderers |
| **C3** | Merge to 515521d | Camera views, outline, waves | Four views at once, each with its own state. Bugs 19 and 20 cannot occur |
| **C4** | Merge to ca1c9a0 | Split passes, sampled depth, temporal resolve, SSR, GI grids, ray-traced reflections, settings merged | Pictures with every new feature off match C3. The temporal switch works |
| **C5** | Merge to 24a4174 | Animation, Sequencer, motion vectors, FSR, dynamic resolution, light grid, mesh levels, benchmark mode | Motion cases of 9.4 pass. Regression cases for motion, cuts and FSR added |
| **C6** | Merge to 754fa92 | Shadow tile cache, light importance, surface detail, cinematic tools, Linux build | Many-lights scene at or better than Foundations |
| **C7** | Merge to cfc083a | Async loading, texture and environment pipeline, native names, project upgrade | Old and upgraded projects load, cook and package. No pipeline built while drawing |
| **C8** | Merge to 971d813 | Foundation library with both renderers inside, `FrameSync`, UI, module additions | Boundary tests pass. FrameScene, writer and ECS produce the same picture |
| **C9** | Validation | Full matrix, both hosts, both package types, report, documentation, volumetrics plan updated | [Section 14](#14-testing-and-visual-validation) complete, reviewed by you |

**Review points:** I propose stopping for your review after C1, C4 and C9. C1 proves the scene split. C4 settles the pass structure and settings.

### 10.3 Rules for every stage

1. For each file changed by the stage, compare the stage's own diff with the result. Every change is present, replaced with a named equivalent, or listed as moved to a later stage.
2. That list is a tracked table in this directory. C9 cannot finish while it has open rows.
3. A stage never ends with a feature that works in one renderer and fails silently in the other. It works, or the renderer reports it as unsupported.
4. Existing bugs found on the way are fixed in the stage that brings them, each with a test, and listed in the report.
5. No volumetrics, no Spectra, and no refactoring that the merge does not need.

---

## 11. Performance regression prevention

The [performance charter](HEPHAESTUS_PERFORMANCE_CHARTER.md) applies in full.

**Comparison builds.** Snapshots of 19839aa and 971d813 stay on disk. Every stage is run interleaved against 19839aa and against the previous stage, with GPU clocks logged.

**Every scene is measured in these states**, so a feature's cost is never mistaken for a regression:

| State | Compared with | Answers |
|---|---|---|
| **A. New features off** | 19839aa at the same settings | Did integration cost anything? **This is the regression gate** |
| **B. Temporal on, native resolution** | A | What does temporal cost? |
| **C. Upscaled: engine, FSR 1, FSR 3.1** | A and B | What does upscaling save after its own cost? |
| **D. GI and ray-traced reflections on** | B, and 971d813 | What do they cost, and are they as fast as before? |
| **E. Mesh levels on and off** | A | What do they save? |

**Gates for state A**, from the existing [validation rules](RENDERING_VALIDATION_AND_BENCHMARKS.md):

| Measure | Limit |
|---|---|
| Median CPU and GPU frame time | 3%, once outside measured noise |
| p99 | 5% |
| Peak GPU memory | 5%, and no history or motion memory while temporal is off |
| Pipelines created while drawing | 0 |
| Bytes uploaded for an unchanged scene | Same as 19839aa |
| Synchronization time | 3% |

A result outside a limit stops the stage until it is explained or fixed.

**Known risks to these gates**

| Risk | Prevention |
|---|---|
| The tone-map subpass is lost when passes are split | Measure at C4. Keep the single-pass path only if the split costs more than noise with nothing reading depth |
| 52-byte vertices instead of 44 | Measure at C2 on the geometry scenes. If it shows, move lightmap UVs to a separate stream |
| Foundations' limit of 1,024 materials | Keep Universal's growing buffers |
| Material records grow from 208 to 912 bytes | Persistent materials upload only changes, so expect no per-frame cost. Keep layer data in a separate buffer if memory exceeds the gate |
| World light grid instead of screen tiles. Foundations' small lighting scene already costs 2.4 ms of CPU | Profile it before porting. Measure 0, 16, 256 and 1,024 lights. Build nothing with no local lights |
| Texture slot marking on every frame (12) | Once per material, not per object |
| 512 texture descriptors | Check descriptor update time at load |

---

## 12. Material and scene compatibility

| Content | Requirement |
|---|---|
| Universal projects (`.hpscene`, `.hpprefab`, universal materials) | Open and render as before. The upgrade to `.he*` names is offered, never forced |
| Foundations projects (`.hescene`, layered materials, sequences) | Open and render as before in Standard Fidelity |
| Projects from `main` | Open, through either path |
| Compiled materials (`.hemshader`, `.hemprogram`) | Rebuilt automatically under version 3. Old files are rejected with a message |
| Materials with unknown extensions | Kept when saved, as today |
| Packages | Must be rebuilt |

- **Scene version stays at 1.** Both sides added keys without raising it, and I found no key with two meanings. Older builds of either branch cannot read all new content, for example area lights.
- **Legacy material names:** Universal's reader, cooker and validator accept only `.hematerial`. They must use Foundations' lookup, which also accepts older names.
- **The project upgrade changes files in place.** It has its own rollback. It is tested on copies, never on a real project, until C9 passes.
- **Default shadow strength** (Q7) affects only new lights and files that do not store the value.

**Fixtures:** Universal's benchmark project, Foundations' regression scenes, an upgraded copy of each, the package portability project, and a mixed scene that uses layers, a graph material and a sequence together.

---

## 13. Editor, runtime and standalone applications

| Host | Must work after consolidation |
|---|---|
| **Editor** | Viewport, picking, outline, gizmos, camera previews, Material Editor preview, Sequencer, live quality changes. Changing the renderer still needs a restart, as today |
| **Editor Play** | Temporal and upscaling as in games, history reset on entry and exit, cinematics hold the view |
| **Packaged game** | Both renderers, command line options from both sides, graphics settings screen, scene transitions without stalls, no shader compiler in the package |
| **Standalone application** | Links Foundation only. Creates a device, picks a renderer from the registry, fills a scene, renders. No Qt, ECS, physics, scripting or game UI |
| **Tools** | `HephaestusBuild` cooks materials (Universal), mesh levels and textures (Foundations) in one pass |

**Settings:** Project Settings shows one graphics page. Foundations' rendering rows move into it, and its in-game graphics screen edits the same settings.

**Lua:** every function from both sides remains, and both sets act on one set of settings.

**Automation:** no tool names collide. `render.stats` and `renderer.*` both stay.

**Overlay:** Universal's renderer header includes the game UI. It changes to Foundations' `IOverlayRenderer`, so the renderer no longer depends on the UI library.

**A sample standalone host** is added as a test, not a product: a small program that links Foundation, renders one scene through the writer and one through `FrameScene`, and compares the pictures.

---

## 14. Testing and visual validation

**Automated:** both suites together are **129 distinct tests** (80 shared, 12 from Universal, 37 from Foundations). All must pass at C9. A test is changed only when its expectation is truly obsolete, and each change is listed.

`RenderRegression` checks exact draw counts. Universal's batching changes those counts even when the picture is the same. The counters are therefore updated once, in the same commit as proof that the pictures match.

**New tests**

| Test | Catches |
|---|---|
| Every material field changes the revision | 10 |
| Buffer offsets and strides match between C++ and shaders | 1 to 6 |
| Motion cases of 9.4 | 17, 18 |
| Two views, one scene change | 19, 20 |
| Reset triggers, one by one | 21 |
| Three ways to fill a scene, one picture | Section 6 |
| Settings import from `graphics.ini` | 22 |

**Pictures**

| Comparison | Expected |
|---|---|
| Consolidated, new features off, against 19839aa | Identical, or explained |
| Consolidated Fidelity against 971d813 at matching settings | Within the regression tolerance: 50 dB, 0.02% of pixels |
| Static camera, temporal on against off | Converges to the same picture |
| Moving camera and objects, frame by frame | No ghosting after stops, cuts and reappearance |
| Standard Performance against Fidelity | Reviewed by eye, with documented differences |

New regression cases are needed because Foundations' suite has **no coverage of temporal, FSR or motion**.

**Hosts:** editor, Editor Play, packaged Development and packaged Release, reported separately. Vulkan validation runs in Debug on all of them.

**Hardware:** this RTX 4090, and your RTX 5090 for the original reference pictures. Foundations tested FSR on an AMD integrated GPU, and that should be repeated. **No AMD, Intel or Linux result can come from this machine.**

---

## 15. Recovery and rollback

| Situation | Action |
|---|---|
| Original branches | Never written to. Both exist on the remote |
| Before any work | Record both commits, and keep both built worktrees |
| A stage fails its gates | Return the integration branch to the previous stage's commit. Later stages do not exist yet, so nothing else is lost |
| A conflict was resolved wrongly, found later | The stages are separate commits. Finding the stage that caused it is a search over a few steps |
| A stage proves impractical | Stop and report. Splitting it at an intermediate commit is possible, because the history is linear |
| The whole approach fails | Delete the integration branch and worktree. Volumetrics falls back to option C of the volumetrics plan |

- Stage commits stay local until you approve each commit and push. If you prefer no commits before a review, each stage is left uncommitted in its worktree, but only one stage can then be in progress. **Staged merging needs your approval to commit locally on the integration branch.**
- Commits use your Git identity, with no AI attribution, as `AGENTS.md` requires.
- The untracked planning documents in this checkout are not touched. The integration work is in another folder.
- Conflict reuse (`git rerere`) is not switched on, because it changes shared repository settings.

---

## 16. Newer and unmerged branches

| Branch | Assessment | Proposal |
|---|---|---|
| Anything newer than 971d813 | None on the remote on 2026-12-27 | Fetch again before each stage. New commits on top of 971d813 become one more stage at the end. **Please avoid renderer changes on that line during consolidation** |
| New work on `feature/universal-rendering` | None | Pause it during consolidation, or it needs its own stage |
| `feature/unreal-bridge` | Imports meshes, materials and textures from Unreal: 17 files, +1,140 lines. Six conflicting files against either side. Its material import must target the consolidated material reader | Merge after C9 as its own change. Merging it earlier means doing the material part twice |
| `HTML-UI` | An HTML editor shell from January 2026, 15 conflicting files | Leave. Say if it is still wanted |
| `feature/steam-assets` | Store images only | Any time, unrelated |

After C9 is accepted, bringing the integration branch to `main` is a separate decision.

---

## 17. Risks, and what was not checked

| Risk | Likelihood | Effect | Reduced by |
|---|---|---|---|
| A feature is lost during conflict resolution | Medium | High | Stages, the line-by-line rule, the tracked table |
| Universal's gains are lost | Medium | High | State A gates at every stage |
| Pictures change unnoticed | Medium | High | Two reference builds, new regression cases |
| The scene split breaks Modeler | Unknown | Medium | Needs its repository at C8 |
| A newer branch appears midway | Medium | Medium | Fetch before each stage |
| Stage C5 is too large: 22,235 added lines in one commit | High | Schedule | Most of it is separate animation and editor code. Its renderer part is about 2,700 lines |

**Not checked**

- Section 9 comes from two reading passes over both sides. The files that merge without conflicts were sampled, not all read. More compile errors and a few more semantic conflicts should be expected.
- `FsrUpscaler` and `PostEffects` internals, most of `VulkanHUIRenderer`, and most of `EditorMainWindow`.
- Linux, macOS, AMD and Intel.
- Hephaestus Modeler's code. The FrameScene recommendation relies on Foundations' notes about it.
- Neither editor was used by hand for this document.

# Hephaestus Modeler on the consolidated engine

Result of milestones C8 and C9, 2026-12-30. All work was done in clones. The original checkout (e81dfb8) and its engine submodule are unchanged. The changes are in [modeler-c8.patch](modeler-c8.patch) and have to be applied by hand when Modeler moves to this engine.

- **Original:** Modeler e81dfb8 with the Foundations engine at 971d813.
- **Consolidated:** the same Modeler with the patch and this branch.

## Changes Modeler needs

Six files, 77 lines added and 41 removed. One menu entry is new, *View > Ray-Traced Lighting*; no file format changes. Its dependency check (`cmake/ModelerBoundary.cmake`) passes unchanged: only `Hephaestus::Foundation` and `Hephaestus::QtViewport` are linked.

| Original | Consolidated | Why |
|---|---|---|
| `EngineFrameRenderer` created directly | `CreateRenderer()`, called before it `PrepareRendererTarget()` | Renderers are chosen through the registry |
| `Init(device, swapchain, true)` | `Init({device, swapchain, true, false, quality})` | Quality is chosen by the application. The patch uses the built-in High |
| Gizmo calls on the renderer | On `EditorFeatures()`, available after `Init` | Editor features are optional in a renderer |
| `UploadDynamicMesh`, `ReleaseDynamicMesh`, `WaitGpuIdle` on the renderer | On `Meshes()` | Renderers share the mesh library |
| `RenderFrame(&frameScene, ...)` | `SyncFrameScene(frameScene, renderScene, ...)`, then `RenderFrame(&renderScene, ...)` | FrameScene stays the input; the retained RenderScene is what is drawn |
| Ray-traced light always on | `ViewportWidget::SetRayTracedLighting`, off at first | Decided after C8, see below |
| `device->pipelineCacheFile = ...` | Removed | The engine puts the cache into the application's own cache folder |

## What was exercised

A test program (not part of either repository) drives Modeler's real window with mouse, keyboard and menu events: startup and shutdown, perspective and orthographic view, orbit, pan and zoom, grid, all five primitives, click, shift-click, box selection and select all, outlines, the move, rotate and scale gizmos, face, edge and vertex editing, extrude, inset, bevel, undo and redo, duplicate and delete, a material change, save and reopen, resize, and 60 document replacements.

- **Consolidated: all 49 checks pass**, in Release, and in Debug with Vulkan and synchronisation validation, which reported nothing.
- **Original: 4 checks fail**, all of the form "the same picture again". Its ray-traced light and temporal accumulation leave a small remainder of what was shown before.
- Modeler's own tests pass on both: 2 of 2 in Release, and on the consolidated engine in Debug too.
- Moving, rotating and scaling, and a material change, upload no mesh. GPU memory does not grow over 60 document replacements.

**Two faults were found and fixed in the engine:** the sun's direction gizmo appeared in the middle of the view, and the pipeline cache went into the engine's folder instead of Modeler's.

## Pictures

In 25 pairs of pictures the empty view is identical, and views of the whole scene differ in less than 0.3% of the pixels by more than 4 of 255.

## Ray-traced lighting

The original always draws with ray-traced global illumination and reflections, accumulated over frames. On plain surfaces they show as soft blotches. The patch leaves them off while modelling. *View > Ray-Traced Lighting* turns on what the original drew with; the entry is greyed out on GPUs without ray queries. The choice is not saved between runs.

| Compared, mean difference of 255 | 25 objects | 1,024 objects | Extruding |
|---|---|---|---|
| Original and consolidated, both with ray-traced light | 0.12 | 0.16 | 0.01 |
| Original and consolidated, both without | 0.00 | 0.22 | 0.01 |
| Original (with) and consolidated as delivered (without) | 0.43 | 0.32 | 0.02 |

At most 0.5% of the pixels differ by more than 8, all in the view of 1,024 objects. An earlier close-up of single objects showed up to 48.

**Switching:** the first switch took 17 ms with warm driver caches and 2.6 s with cold ones, because the ray-tracing pipelines are created then. Later ones take 11 to 13 ms on and 8 to 11 ms off. In a scene of 25 objects, memory goes from 131 to 268 MB and back to 131 MB. After 20 switches it is the same, and so is the picture.

## Performance

Medians of 5 runs with 600 frames each at 1280 x 800, without vsync. The original without ray-traced light is its Medium quality, set by the test program.

**CPU per frame, ms**

| Case | Original, with | Consolidated, with | Original, without | Consolidated, without |
|---|---|---|---|---|
| 25 objects, unchanged | 0.123 | 0.108 | 0.091 | 0.063 |
| 25 objects, navigation | 0.138 | 0.109 | 0.083 | 0.072 |
| 25 objects, one moved every frame | 0.157 | 0.147 | 0.125 | 0.099 |
| 1,024 objects, unchanged | 1.403 | 0.781 | 1.284 | 0.744 |
| 1,024 objects, navigation | 1.433 | 0.789 | 1.271 | 0.708 |
| 1,024 objects, one moved every frame | 1.402 | 0.738 | 1.256 | 0.637 |
| Mesh of 16,000 faces, unchanged, edit mode | 4.408 | 4.427 | 4.345 | 4.394 |
| The same, extruded further every frame | 16.837 | 16.526 | 14.441 | 14.272 |

**GPU per frame, ms**

| Case | Original, with | Consolidated, with | Original, without | Consolidated, without |
|---|---|---|---|---|
| 25 objects, unchanged | 0.477 | 0.346 | 0.124 | 0.048 |
| 25 objects, navigation | 0.464 | 0.353 | 0.112 | 0.063 |
| 25 objects, one moved every frame | 0.482 | 0.417 | 0.115 | 0.059 |
| 1,024 objects, unchanged | 0.674 | 0.385 | 0.413 | 0.187 |
| 1,024 objects, navigation | 0.665 | 0.371 | 0.403 | 0.168 |
| 1,024 objects, one moved every frame | 0.661 | 0.454 | 0.397 | 0.132 |
| Mesh of 16,000 faces, unchanged, edit mode | 0.515 | 0.531 | 0.152 | 0.080 |
| The same, extruded further every frame | 1.515 | 1.385 | 0.336 | 0.142 |

- **At equal settings, CPU time falls by 6 to 49%, and GPU time by 9 to 67%.** The exception is the dense mesh: its CPU time is equal within 2%, and in edit mode with ray-traced light the GPU needs 3% more (0.016 ms). C8 measured +14% there with 3 runs.
- In the last two cases nearly all CPU time is Modeler's own: projecting components for the overlay, and evaluating and converting the mesh. A further 32 ms per step is spent in the edit itself, in both versions. This limits editing of dense meshes, not the renderer.
- With vsync the frame rate is the display's in all cases but the last.

**GPU memory, MB**

| | 25 objects | 1,024 objects |
|---|---|---|
| Original, with ray-traced light | 387 | 569 |
| **Saved by the architecture**, same light | **-156** | **-196** |
| Consolidated, with | 232 | 373 |
| **Saved by turning the light off** | **-122** | **-186** |
| Consolidated, without (as delivered) | 110 | 187 |

The original without the light needs 352 and 405 MB. Without the light on both sides the architecture saves 242 and 218 MB.

On a GPU without ray tracing (simulated with `HEPHAESTUS_DISABLE_RAY_TRACING=1`, one run) the original needs 530 and 584 MB, and the consolidated engine 131 and 205 MB. The times are the same as without the light.

| Uploaded per frame | 25 objects | 1,024 objects | Extruding 16,000 faces |
|---|---|---|---|
| Consolidated | 8 KB | 22 KB | 3.7 MB, the edited mesh |

The unchanged frame uploads no geometry, texture or material. What remains is the camera, the lights and the lists of visible instances, 4 bytes for each instance and view. The start until the first picture takes 0.46 s in the original and 0.42 s here, with a warm driver cache.

## Size

| | Original | Consolidated |
|---|---|---|
| `HephaestusModeler.exe` | 2,097,664 | 2,876,416 (+37%) |
| Shaders | 744,716 | 762,490 |
| Everything needed to run, with Qt | 30,873,380 | 31,669,906 (+2.6%) |

The DLLs are the same. No game runtime, ECS, physics, scripting, audio, editor or automation code is linked. The growth is the renderer's diagnostics (228 KB), the universal materials and material graphs (250 KB) and the retained scene, visibility and batching (about 130 KB).

## Not tested

Linux and macOS, other GPUs, and use by a person over a longer time.

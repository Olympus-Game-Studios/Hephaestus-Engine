# Hephaestus Modeler on the consolidated engine

Result of milestone C8, 2026-12-30. All work was done in clones. The original checkout (e81dfb8) and its engine submodule are unchanged. The changes are in [modeler-c8.patch](modeler-c8.patch) and have to be applied by hand when Modeler moves to this engine.

- **Original:** Modeler e81dfb8 with the Foundations engine at 971d813.
- **Consolidated:** the same Modeler with the patch and this branch.

## Changes Modeler needs

Five files, 50 lines added and 41 removed. No feature, file format or user interface changes. Its dependency check (`cmake/ModelerBoundary.cmake`) passes unchanged: only `Hephaestus::Foundation` and `Hephaestus::QtViewport` are linked.

| Original | Consolidated | Why |
|---|---|---|
| `EngineFrameRenderer` created directly | `CreateRenderer()`, called before it `PrepareRendererTarget()` | Renderers are chosen through the registry |
| `Init(device, swapchain, true)` | `Init({device, swapchain, true, false, quality})` | Quality is chosen by the application. The patch uses the built-in High |
| Gizmo calls on the renderer | On `EditorFeatures()`, available after `Init` | Editor features are optional in a renderer |
| `UploadDynamicMesh`, `ReleaseDynamicMesh`, `WaitGpuIdle` on the renderer | On `Meshes()` | Renderers share the mesh library |
| `RenderFrame(&frameScene, ...)` | `SyncFrameScene(frameScene, renderScene, ...)`, then `RenderFrame(&renderScene, ...)` | FrameScene stays the input; the retained RenderScene is what is drawn |
| `device->pipelineCacheFile = ...` | Removed | The engine puts the cache into the application's own cache folder |

## What was exercised

A test program (not part of either repository) drives Modeler's real window with mouse, keyboard and menu events: startup and shutdown, perspective and orthographic view, orbit, pan and zoom, grid, all five primitives, click, shift-click, box selection and select all, outlines, the move, rotate and scale gizmos, face, edge and vertex editing, extrude, inset, bevel, undo and redo, duplicate and delete, a material change, save and reopen, resize, and 60 document replacements.

- **Consolidated: all checks pass**, in Release, and in Debug with Vulkan and synchronisation validation, which reported nothing.
- **Original: 4 checks fail**, all of the form "the same picture again". Its ray-traced light and temporal accumulation leave a small remainder of what was shown before.
- Modeler's own tests pass on both: 2 of 2 in Release, and on the consolidated engine in Debug too.
- Moving, rotating and scaling, and a material change, upload no mesh. GPU memory does not grow over 60 document replacements.

**Two faults were found and fixed in the engine:** the sun's direction gizmo appeared in the middle of the view, and the pipeline cache went into the engine's folder instead of Modeler's.

## Pictures

In 25 pairs of pictures the empty view is identical, and views of the whole scene differ in less than 0.3% of the pixels by more than 4 of 255.

**One difference is visible in close-ups** (up to 8% of the pixels, at most 48 of 255): the original draws with ray-traced global illumination and reflections, which show as soft blotches on plain surfaces. High in the consolidated engine leaves them off, so surfaces are even. Modeler can turn them on with `temporal`, `dynamicGi` and `rayTracedReflections`. **This is your decision**; the patch keeps them off, which suits modelling.

## Performance

Medians of 3 runs with 600 frames each, without vsync, in ms. "With GI" is the consolidated engine with the original's ray-traced light turned on, which is the like-for-like comparison.

| Case | CPU: original / consolidated / with GI | GPU: original / consolidated / with GI |
|---|---|---|
| 25 objects, unchanged | 0.130 / 0.062 / 0.108 | 0.476 / 0.048 / 0.346 |
| 25 objects, navigation | 0.132 / 0.059 / 0.106 | 0.463 / 0.058 / 0.353 |
| 1,024 objects, unchanged | 1.396 / 0.740 / 0.799 | 0.673 / 0.188 / 0.384 |
| 1,024 objects, navigation | 1.417 / 0.696 / 0.807 | 0.660 / 0.168 / 0.370 |
| 1,024 objects, one moved every frame | 1.394 / 0.640 / 0.740 | 0.661 / 0.131 / 0.451 |
| Mesh of 16,000 faces, unchanged, edit mode | 4.367 / 4.362 / 4.403 | 0.472 / 0.083 / **0.538** |
| The same, extruded further every frame | 16.79 / 14.44 / 16.65 | 1.520 / 0.142 / 1.382 |

- **With GI, edit mode costs 14% more GPU time than the original** (0.066 ms). Everything else is lower.
- In the last two cases nearly all CPU time is Modeler's own: projecting components for the overlay, and evaluating and converting the mesh. A further 33 ms per step is spent in the edit itself, in both versions. This limits editing of dense meshes, not the renderer.
- With vsync the frame rate is the display's in all cases but the last.

| | Original | Consolidated | With GI |
|---|---|---|---|
| GPU memory, 25 objects | 387 MB | 110 MB | 232 MB |
| GPU memory, 1,024 objects | 569 MB | 187 MB | 373 MB |
| Uploaded per unchanged frame, 25 / 1,024 objects | not counted | 8 / 22 KB | 8 / 22 KB |
| Uploaded per frame while extruding 16,000 faces | not counted | 3.7 MB, the edited mesh | 3.7 MB |
| Start until the first picture, warm driver cache | 0.46 s | 0.42 s | |

The unchanged frame uploads no geometry, texture or material. What remains is the camera, the lights and the lists of visible instances, 4 bytes for each instance and view.

## Size

| | Original | Consolidated |
|---|---|---|
| `HephaestusModeler.exe` | 2,097,664 | 2,876,416 (+37%) |
| Shaders | 744,716 | 762,490 |
| Everything needed to run, with Qt | 30,873,380 | 31,669,906 (+2.6%) |

The DLLs are the same. No game runtime, ECS, physics, scripting, audio, editor or automation code is linked. The growth is the renderer's diagnostics (228 KB), the universal materials and material graphs (250 KB) and the retained scene, visibility and batching (about 130 KB).

## Not tested

Linux and macOS, other GPUs, and use by a person over a longer time.

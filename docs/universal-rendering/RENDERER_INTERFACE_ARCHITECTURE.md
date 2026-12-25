# Renderer interface and ownership (A5.3)

Implemented 2026-12-25 on top of A5.2 (`f8291fb`). Measurements and validation are in [the A5.3 report](RENDERING_A5_3_REPORT.md). This is the minimum renderer architecture Multi-Renderer 1.0 needs ([revised order](STANDARD_FIDELITY_IMPLEMENTATION_PLAN.md#revised-order-after-a52)). It follows the [target architecture](UNIVERSAL_RENDERING_ARCHITECTURE.md#ownership-and-minimum-contracts) and the [A2 ownership map](RENDERER_OWNERSHIP_A2.md). Standard Fidelity is the only implementation.

## What changed

Before A5.3, every host constructed `EngineFrameRenderer`: the editor's `QtEditorEngine` (which also backs the Material Editor preview, the Character Editor and the Prefab Editor) and the packaged game's `GameMain`. Everything else that uploads or looks up meshes took an `EngineFrameRenderer*`: character binding, built-in meshes, Lua, construction shapes, editor mesh loading and the automation services. A second renderer would have had to be a subclass of Standard, or every one of those call sites would have had to change.

Now:

- `Renderer` (`engine/Render/Renderer.h`) is the interface every host renders through.
- `CreateRenderer(id)` makes a renderer from a registration record (`RendererRegistration`: the A4.6 `RendererProfile` and a factory). No host names a renderer class.
- `GpuMeshLibrary` (`engine/Gfx/GpuMeshLibrary.h`) is the mesh service. It was moved out of Standard and has no Standard-specific code. Hosts, characters, Lua and construction shapes depend on it instead of the renderer.
- `RendererEditorFeatures` holds the editor composition a renderer may provide. A renderer without it returns null, and editor hosts go without those features.

`EngineFrameRenderer` keeps its name and its rendering code. It now implements `Renderer` and `RendererEditorFeatures`, and the registry lists it as `standard`.

## The interface

| Concern | Interface | Notes |
|---|---|---|
| Identity and capabilities | `Profile()` | The A4.6 `RendererProfile` (id, contract version, capabilities, graph operations, extensions, device requirements). Material compatibility is evaluated against the same object. `renderer.get_stats` reports `renderer.id` and `renderer.name`. |
| Initialization and shutdown | `Init(RendererCreateInfo)`, `Shutdown()`, `IsInitialized()`, `HasDeviceLost()` | `RendererCreateInfo` borrows the device and the presentation target and states the host's needs: editor overlays, and asset change checks (off in packaged games). It replaces the old `Init(device, swapchain, editorOverlays)` plus `SetAssetChangeChecks`. |
| Scene activation | `SetProjectRoot`, `PrepareScene(scene, playing)` | Activation prepares what the synchronized scene's records need (A5.1). There is no unload call. Scene-dependent resources (material registry entries, programs, pipelines, record caches) are released when no record uses them any more (A4.7 dependents, A5.1 retirement). Meshes are released by the host through `InvalidateMesh`, as before. |
| Common inputs | `Meshes()`, `Materials()`, `SceneSyncOptions(editorData)` | Hosts synchronize the Shared Render Scene with `SceneSyncOptions`: this renderer's mesh bounds and material store. That replaces the hand-built `RenderSceneSyncOptions` in each host. |
| Frame rendering | `SubmitHUICommands`, `RenderFrame(scene, camera, config, dt)`, `PacedFrameSeconds()` | One call records and presents one view of one synchronized scene. `RenderCamera` and `FrameRenderConfig` moved to `Renderer.h` unchanged. |
| View and camera | `RenderCamera`, `FrameRenderConfig` | `FrameRenderConfig` carries the editor composition inputs (selection, hidden, isolated and locked entities, gizmo mode, debug lines). A renderer without editor features ignores them. |
| Render target changes | `OnResize(w, h)` | The host recreates the target (swapchain) and then calls `OnResize`, as before. |
| Readback | `RequestFrameCapture`, `PollFrameCapture`, `CancelFrameCapture` | Automation captures (`viewport.capture`) in both hosts. |
| Resource preparation | `PrepareScene`, `SetMaxMaterialTextureSize` | Preparation inside `RenderFrame` is the renderer's own business (A5.1). |
| Diagnostics | `GetLastFrameStats`, `RenderedFrameCount`, `LatestGpuSample`, `DescribeState`, `SummarizeProfile` | `DescribeState` and `SummarizeProfile` return the existing `renderer.get_stats` and `renderer.profile` JSON. Standard still produces them through `RendererDiagnostics`, which reads Standard's own counters. |
| Comparison switches | `GetOptimizations`, `SetOptimizations` (`RendererOptimizations`) | Visibility, shadow culling, instancing and material cache. These are shared-service switches that automation turns off for comparisons. Both automation hosts now go through them instead of four Standard setters each. |
| Gameplay post effect | `SetScopeLens` | Default no-op. A renderer without the effect ignores it. |

`RendererEditorFeatures` provides picking (`PickEntityAt`, `TakeViewportPickResult`), the transform gizmo (CPU hit testing and drag math in `VulkanGizmo`), wireframe availability, the Material Editor's compiled-graph override and probe-bake geometry. Outlines, light gizmos, billboards, the grid and debug lines are drawn from `FrameRenderConfig` and need no extra call.

What the interface does not contain: Standard's passes, shadow maps, probe GI, bloom, tone mapping, pipeline preparation internals, the material registry, draw lists and instancing buffers. A renderer with a different algorithm (Spectra, Canvas) implements the same interface without implementing any of them.

## Shared services and what stays in the renderer

| Service | Owner after A5.3 | Shared how |
|---|---|---|
| Graphics device, queues, command pool, VMA allocator | `VulkanDevice` (host, process lifetime) | Borrowed by every renderer through `RendererCreateInfo`. Unchanged. |
| Pipeline cache | `VulkanDevice` (A2) | Process-wide. The counted pipeline wrappers use it. Unchanged. |
| Presentation target | `VulkanSwapchain` (host) | Borrowed. The host recreates it and calls `OnResize`. Unchanged. |
| GPU meshes (upload, lookup, aliases, invalidation, frame-delayed release, bounds) | `GpuMeshLibrary` | **Moved out of Standard in A5.3.** One instance per renderer, exposed as `Renderer::Meshes()`. The renderer drives retirement from its frame timeline (`BeginFrame`). Renderer-specific per-mesh resources attach through `Hooks`: Standard allocates skinned bone descriptor sets when a mesh is added, and drops its probe acceleration structure and frees the set before a mesh is destroyed. |
| Shared Render Scene | Host (`RenderScene`, A3/A5.2) | Every renderer reads the same records. |
| Universal materials and identities | `MaterialStore` (shared pointer, A4.2) and `UniversalMaterial` (A4.3) | The renderer creates the store. The render scene keeps it alive while it holds ids. |
| Material asset library and compatibility | `MaterialAssetLibrary`, `HephaestusMaterialCore` (A4.6) | Already renderer-independent. Each renderer sets its own compatibility target (Standard: `StandardRendererProfile`). |
| Visibility, spatial index, shadow-view queries, batching | `engine/Render` (`RenderVisibility`, `RenderBatching`) | Already renderer-independent code (S2–S4, I1). A renderer instance owns its query results and buffers. |
| Pipeline preparation tracking | `RenderPreparation` (A5.1) | Renderer-independent tracker. Pipeline building stays in Standard. |
| Performance counters | `RenderProfiling` (`Costs()`, `FrameSampleHistory`, `GpuPassTimer`) | `Costs()` is process-wide device-level accounting (pipeline, shader module and upload counts), as in A1. Frame history and GPU timers are per renderer instance. |
| Material texture slots, Standard material registry, graph programs and pipelines, parameter blocks | `EngineFrameRenderer` | Standard-specific GPU layout (`MaterialUBO`, set 0 bindings). Standard Performance can reuse them by sharing Standard's implementation (see below). |
| Passes, shadow maps, probe GI, skybox, bloom, tone map, scope, HUI overlay, editor overlays | `EngineFrameRenderer` | Renderer-specific algorithms and resources. |

Not moved, deliberately. Each would be a rewrite that Multi-Renderer 1.0 does not need:

- Material textures and the Standard material registry. Their layout is Standard's, and the second renderer is a Standard variant that shares the implementation.
- Pipeline building. It is tied to Standard's render passes, and the render-pass extraction milestone changes it anyway.
- GPU allocation policy, budgets and residency. These belong to the L series.

## Ownership and destruction order

```
host
 ├─ VulkanDevice           (created first, destroyed last; pipeline cache saved in Cleanup)
 ├─ VulkanSwapchain        (presentation target; recreated on resize or surface change)
 ├─ RenderScene            (shared records; holds a reference to the renderer's MaterialStore)
 └─ Renderer               (CreateRenderer → Init(device, target) … Shutdown → destroy)
     ├─ GpuMeshLibrary     (meshes, retired meshes, lookup)
     ├─ MaterialStore      (shared_ptr: may outlive the renderer inside the RenderScene)
     ├─ frame resources    (command buffers, fences and semaphores per frame in flight, uniform buffers)
     ├─ target resources   (render passes, framebuffers, swapchain-extent pipelines)
     └─ Standard resources (materials, programs, pipelines, shadow maps, probe GI, editor overlays, HUI)
```

- **Startup.** The host creates the device, then the target, then `CreateRenderer()` and `Init`. A failed `Init` returns false. The host reports the error and destroys the renderer before the target and the device, as before.
- **Frames in flight.** The renderer owns fences and semaphores, two frames in flight. Meshes, character bone palettes and pipelines replaced during a frame retire after the frames that can read them (`GpuMeshLibrary::BeginFrame`, `RetireIdleEntries`).
- **Scene switching.** The host resets or resynchronizes the render scene, re-registers meshes (`InvalidateMesh` after `WaitGpuIdle` for reloaded files) and calls `PrepareScene`. The renderer keeps its device-lifetime resources.
- **Resize.** The host waits for the device, recreates the swapchain and calls `OnResize`. The renderer rebuilds its target resources and re-prepares graph pipelines (A5.1). Meshes and materials are untouched.
- **Shutdown.** The host waits for the device and calls `Renderer::Shutdown`. It waits again, releases every renderer-owned resource (meshes last among GPU buffers, after the skinned descriptor pool) and leaves the device and target alone. The host then destroys the renderer, cleans up the target and then the device. The `MaterialStore` lives on only as long as the render scene holds it. It owns no GPU resources.
- **Future selection.** A host would pick the id before `CreateRenderer`. Nothing in the host depends on the class. Switching renderers at runtime is not implemented and would need a shutdown, a new instance and re-registered meshes (or a mesh library owned by the host).

## Hosts

| Host | How it renders | Notes |
|---|---|---|
| Editor viewport (`QtEditorEngine` in `EditorMainWindow`) | `CreateRenderer()`, editor overlays on | Picking, outlines, gizmos, grid, billboards and debug lines through `RendererEditorFeatures` and `FrameRenderConfig`. Automation (`viewport.capture`, `renderer.*`) goes through the interface. |
| Material Editor preview | Its own `QtEditorEngine` and renderer | The compiled-graph override goes through `RendererEditorFeatures::SetMaterialShaderOverride`. |
| Character Editor (animation preview) | Its own `QtEditorEngine` and renderer | Skinned uploads go through `Meshes()` (`CharacterDocument::BindPreview`). |
| Prefab Editor | Its own `QtEditorEngine` and renderer | Same code path as the viewport. |
| Packaged game (`GameMain`) | `CreateRenderer()`, overlays and asset checks off | Packaged automation goes through the interface. |
| Probe baking | CPU (`BakeProbeVolume`) over `RendererEditorFeatures::CollectProbeBakeGeometry` | Needs the renderer's CPU mesh copies (editor only). |
| Asset thumbnails | CPU software rasterizer (`AssetThumbnailRenderer`) | A separate path by design: it runs without a device in the asset browser and the launcher, and reads mesh files, not GPU meshes. It is not a renderer and does not implement the interface. |

The editor and the packaged game run the same production renderer: both call `CreateRenderer()` with no id and get `EngineFrameRenderer`.

## What Multi-Renderer 1.0 builds on

- **Registration.** Add Standard Performance's profile to `KnownRendererProfiles` with its real capabilities, and add a `RendererRegistration` beside Standard's. `CreateRenderer(id)` already selects by profile id.
- **Selection.** Project and startup selection only choose the id that is passed to `CreateRenderer`. Device capability validation (`Profile().requiredDevice`) happens before `Init`.
- **Implementation sharing.** Fidelity and Performance differ in passes, features and defaults (plan). The smallest step: turn `EngineFrameRenderer`'s Standard core into the shared implementation, with a feature set chosen at `Init`, and register two profiles over it. The mesh library, render scene, materials, visibility, batching and preparation are already shared.
- **Ids.** The current profile id is `standard`, with the name "Standard", and the planned one is `standard.performance`. Whether `standard` becomes `standard.fidelity` is a compatibility decision for A6/A7, because material compatibility results name the id.

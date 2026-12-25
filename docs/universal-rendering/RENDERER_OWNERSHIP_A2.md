# Renderer ownership and boundaries (milestone A2)

Recorded 2026-12-19 against the working tree based on `ea15a53`. This maps what exists today, what triggers each lifetime, and where each responsibility should land according to [the target architecture](UNIVERSAL_RENDERING_ARCHITECTURE.md#ownership-and-minimum-contracts). A2 moved no code between owners. It fixed lifetimes where a contained fix existed and wrote down the rest so that A3 and later milestones can make the moves one at a time. Measurements are in [the A2 report](RENDERING_A2_REPORT.md).

**A5.3 update.** Hosts no longer construct `EngineFrameRenderer`. They create a `Renderer` through `CreateRenderer`, and the mesh library moved into `GpuMeshLibrary`, still at renderer lifetime. The current ownership and destruction order is in [RENDERER_INTERFACE_ARCHITECTURE.md](RENDERER_INTERFACE_ARCHITECTURE.md). The tables below describe the state A2 recorded.

## Lifetimes that exist today

| Lifetime | Begins | Ends | Examples |
|---|---|---|---|
| Process | first `VulkanDevice::Init` | `VulkanDevice::Cleanup` | instance, device, queues, command pool, VMA allocator, **pipeline cache (new in A2)** |
| Renderer | `EngineFrameRenderer::Init` | `destroyAllResources` | mesh library, material texture slots, dummy texture, shadow maps, skybox, probe GI core, GPU timer, **editor icon textures (moved here in A2)** |
| Swapchain | `VulkanSwapchain` create / `RecreateSwapchain` | `cleanupSwapchainResources` | render passes, framebuffers, depth/HDR targets, almost every graphics pipeline, descriptor pool and sets, uniform buffers, command buffers, sync objects |
| Frame slot | fence wait for slot | next wait on the same slot | retired meshes (`RetireIdleEntries`), HUI retired textures, timestamp query ranges (per swapchain image) |
| Scene | `EditorContext::LoadScene` / runtime `SceneLoad` stage | next scene load | mesh registration (`RebuildSceneMeshes`, runtime `loadSceneMeshes`), material slots for that scene's assets |

The swapchain lifetime is far too wide. A resize tears down and rebuilds everything in that row, although only two pipelines bake the extent (see below). This is the main lifetime problem A2 found. It is documented, not refactored (see *Deferred*).

## Ownership map

| Area | Current owner | Lifetime trigger | Target owner (architecture table) | A2 action and next step |
|---|---|---|---|---|
| Device and capabilities | `VulkanDevice` (first enumerated adapter, fixed extension list); `RendererDiagnostics` reports supported vs enabled | Process | Gfx device context | Unchanged. Adapter/profile selection belongs to R4. `VK_EXT_memory_budget` and descriptor indexing remain supported-but-off. |
| Presentation | `VulkanSwapchain` owns surface format, present mode, images, **the three render passes**, framebuffers, depth and HDR targets. `EngineFrameRenderer::RenderFrame` owns fences, semaphores, acquire, submit, present and out-of-date recovery. | Swapchain | Presentation and frame coordinator | Added `HEPHAESTUS_PRESENT_MODE` (benchmark override). Render passes and scene targets living in the swapchain are why every pipeline is presentation-dependent; split them out with R5 pass extraction. |
| GPU allocation | VMA allocator in `VulkanDevice`; `VulkanBuffer`/`VulkanTexture` call it directly. No budgets, no pooling policy. | Process | Gfx device context (budgets) | Unchanged. Allocation stats are reported (A1). |
| Resource lifetime and retirement | Per-feature: `m_retiredMeshes` (frame-slot retirement), HUI retired textures, everything else destroyed at swapchain or renderer teardown | mixed | Gfx device context (retirement timeline) and optional GPU services (leases) | Fixed a pre-existing editor shutdown leak (debug-overlay pipeline, layout, two vertex buffers were never destroyed in `destroyAllResources`). Editor icon textures no longer reload on every resize. |
| Shaders and pipelines | Built-in pipelines in `VulkanPipeline` and `EngineFrameRenderer::create*`; material pipelines from `MaterialShaderGenerator` cached in `m_materialShaderPrograms`; HUI pipeline in `VulkanHUIRenderer`; probe pipelines in `ProbeGI`/`ProbeRayTracer`. All create calls go through `CreateGraphicsPipelinesCounted`/`CreateComputePipelinesCounted`. | Swapchain (most), Renderer (compute, shadow) | Gfx device context (modules, cache); renderer instance (specialized tables) | **Persistent `VkPipelineCache`** owned by `VulkanDevice`, supplied to every existing call site through the counted wrappers (no call-site changes). Classification below. |
| Render scene data | None. Each pass walks the ECS registry itself: main pass and ID pass via `GetEntitiesWith<Transform, MeshRenderer>`, shadow views via `drawShadowCasters` (once per shadow view), outlines, probe sun pass, RT instance collection. World transforms and materials are resolved again in every walk. | per frame, per pass | Extraction and asset services (immutable snapshot) | Not started in A2. **Done in A3:** see [SHARED_RENDER_SCENE_ARCHITECTURE.md](SHARED_RENDER_SCENE_ARCHITECTURE.md). Requirements below. |
| Pass execution | Fixed order in `RenderFrame`: ID picking (now on demand) → directional shadow → probe scene → local shadows → probe GI → main render pass (subpass 0 scene, bloom split/resume, subpass 1 tone map + overlays + HUI) → capture | per frame | Renderer instance (plan) | Unchanged order. Timestamp placement verified (report). |
| Lighting and shadows | `EngineFrameRenderer` (lighting UBO, directional and local shadow maps, masked-shadow pipeline), `ProbeGI` (probe irradiance compute, sun map), `SkyIrradiance` | Renderer + swapchain | Renderer instance and features | Unchanged. Shadow culling requirements below. |
| Post | `EngineFrameRenderer` bloom chain and tone map (`m_toneMap`), scope lens | Swapchain | Renderer instance | Unchanged. Tone map writes the swapchain image, which is what places host composition in the same render pass. |
| Ray-tracing infrastructure | `ProbeRayTracer` (BLAS per mesh, TLAS per frame slot, used by probes and `triangle_rt.frag`), `ProbeBake` | Renderer + frame slot | Optional GPU services (shared AS) | Unchanged (R8). Note: TLAS instances are collected from a separate full registry walk every frame. |
| Editor rendering | Inside `EngineFrameRenderer`, gated by `m_editorOverlays` / `config.isEditorMode`: ID picker, outlines, transform gizmo, light gizmos, billboards, grid, debug overlay. Host: `QtEditorEngine`. | Swapchain (pipelines), Renderer (icons) | Host composition | **ID pass is demand-driven**: it records only on frames with a pending pick, so it costs nothing idle and nothing in Play. Gizmo hover is ray-based and never used the ID pass. |
| Runtime HUI | `VulkanHUIRenderer` (`m_uiOverlay`) in the final subpass | Swapchain (pipeline, buffers), Renderer (textures, atlases) | Host composition | Unchanged. Already separates swapchain-dependent from retained resources, which is the pattern the other overlays should follow. |

## Pipeline dependency classification

Investigated because every resize recreated 29 graphics pipelines and 1 compute pipeline in the editor.

| Dependency | Pipelines | Why |
|---|---|---|
| Bakes the swapchain extent (static viewport/scissor) | Skybox (`createSkyboxResources`), billboards (`CreateBillboardPipeline`) | Only these two; all others use dynamic viewport and scissor |
| Bakes the shadow-map resolution | Directional and local shadow, masked shadow, skinned shadow | Shadow settings, not presentation |
| Render-pass compatibility only | Every main-pass, overlay, ID, outline, tone-map, HUI, probe-debug and material pipeline | Built against `VulkanSwapchain::renderPass`, which is destroyed and recreated with the swapchain. A recreated render pass with the same formats and subpasses is *compatible*, so these pipelines would remain valid if the render pass were kept or only its framebuffers recreated. |
| Device only | Probe GI compute, probe tracer compute | Already renderer lifetime |

Decision: retaining the render-pass-compatible pipelines across resize needs (a) render passes owned outside the swapchain and recreated only on format change, and (b) splitting ~14 cleanup groups that currently mix pipelines with descriptors, buffers and framebuffers. That is the per-pass lifetime work of R5, so A2 does not attempt it. A2 instead made the remaining recreation cheap: with the pipeline cache warm, the 29 per-resize pipelines cost 2.1 ms in total (13.4 ms before over the same 6 resizes with only the driver cache), and the 9 icon texture reloads per resize (~9 ms each) are gone.

## Pipeline cache

- Owned by `VulkanDevice`; created after the allocator, saved and destroyed in `Cleanup` after `vkDeviceWaitIdle`.
- File: `<user data>/Hephaestus/PipelineCache/vk-<vendorID>-<deviceID>.bin`, i.e. one file per GPU model. The header is engine magic + payload size + FNV-1a 64-bit hash, followed by the driver blob.
- Invalidation: the payload is rejected unless the hash matches and the Vulkan cache header matches this device's vendor ID, device ID and `pipelineCacheUUID`. A driver update changes the UUID, so the cache starts empty.
- Recovery: any rejection (missing, truncated, corrupt, wrong device, driver refusal) logs the reason and continues with an empty cache. Saves go to `.tmp` and are renamed, so an interrupted save cannot corrupt the existing file. Size is capped at 512 MiB.
- `HEPHAESTUS_PIPELINE_CACHE=0` disables it. `renderer.get_stats` reports the state in `costs.pipelineCache`.
- Not shipped in packages: the cache is per machine and per driver, built on first run.
- Limitation: one device per process is assumed (the default cache is a process global used by the counted wrappers). A second device would need the cache passed explicitly.

## Visibility and submission: requirements for A3 and the scalability milestones

No visibility system was built in A2 (per brief). Today there is no culling of any kind. Every visible mesh is drawn in every pass, and each pass re-walks the ECS and re-resolves transforms and materials. These are the requirements any solution has to meet, and who should own each part.

### Requirements

1. **One extraction, many consumers.** Visibility is computed from the shared render scene (R2 snapshot), never from the ECS inside a pass. Main, shadow (per cascade/light), ID, outline, probe and RT consumers read the same records.
2. **Per-view, per-pass lists.** Camera, each shadow view, and editor views get their own visibility result. Eligibility flags (cast shadows, visible in game, editor-only, view model, trace-eligible) live on the record and are applied before culling, not inside draw loops.
3. **Bounds on the record.** World-space AABB per record, updated from the dirty journal. Skinned and deforming meshes need conservative bounds (bind-pose bounds inflated, or per-pose bounds from animation), otherwise characters disappear at screen edges.
4. **Shadow culling is not camera culling.** A directional shadow view must keep casters outside the camera frustum whose shadows land inside it (culling against the light-space frustum extruded toward the camera volume). Local lights cull against their own frusta/spheres. Shadow culling is the single largest measured GPU win (directional shadow is 4.9–5.6 ms of a 7–7.5 ms frame on Bench_Geometry).
5. **RT is never camera-culled.** The TLAS must contain off-screen geometry (architecture rule). RT eligibility is its own list.
6. **Incremental.** Large static scenes must not pay full-scene cost per frame. A spatial structure (BVH or loose grid) over static records is rebuilt or refit only for dirty ranges. Dynamic records go through a cheap list. Load-time construction must be linear in entity count.
7. **Picking and temporal stability.** Stable record keys survive culling (picking, outlines and temporal history must not depend on draw order).
8. **Instancing-friendly output.** Visible lists are sorted/grouped by pipeline, mesh and material so that R6-style instancing and indirect draws can consume them unchanged. `multiDrawIndirect` and `drawIndirectFirstInstance` are supported and would be enabled then.
9. **Renderer-family neutral.** Standard Fidelity and Performance share the CPU frustum stage. Spectra consumes the RT list. Canvas uses 2D chunk visibility with the same "per-view list from shared records" contract but its own spatial structure (tiles), not the 3D BVH.
10. **Measurable.** Counters for records tested, records visible per view, draws submitted per pass, and time for extraction and culling, exposed through `renderer.get_stats` like the A1 counters.

### Ownership

| Concern | Owner |
|---|---|
| Bounds, flags, dirty journal | Extraction (R2) |
| Spatial structure over static records | Extraction / shared render scene (scalability milestone *Visibility and spatial acceleration*) |
| Per-view frustum tests, shadow-view tests | Renderer-family-neutral culling stage that consumes the snapshot |
| Sorting, batching, instance buffers | Renderer instance (Standard), milestone *Instancing and draw batching* |
| GPU-driven culling (Hi-Z, compute compaction) | Later, only after CPU culling is measured and if the CPU stage dominates |

### What not to do before R2

Do not add bounds or culling inside `recordMainPass`/`drawShadowCasters`. Those loops will be replaced by snapshot consumers. Culling there would be a second, renderer-specific visibility path that A3 has to remove.

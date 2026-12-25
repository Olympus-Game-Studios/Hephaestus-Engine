# One scene, multiple execution paths

Draft for review. [Current evidence](CURRENT_RENDERING_AUDIT.md) · [Decision register](RENDERING_ARCHITECTURE_DECISIONS.md)

Keep two 3D renderer families and an independent lightweight Canvas module. Standard owns two genuinely different pass plans. Spectra owns two estimators with different error budgets. Canvas can ship alone. Present all five choices as named modes in the editor. A profile may select a mode without changing an asset. Do not promise a sprite game can be rendered as arbitrary 3D geometry or that an arbitrary native shader has a meaningful path-traced equivalent.

~~~mermaid
flowchart LR
 ECS[Scene after animation and physics] --> X[Extraction and change journal]
 A[Asset versions] --> X
 X --> S[Immutable CPU snapshot]
 S --> R[Standard draw lists]
 S --> T[Optional RT scene]
 S --> C[Canvas sprites and tiles]
 T --> F[Fidelity hybrid]
 R --> F
 R --> P[Performance]
 T --> B[Spectra Reference or Real-Time]
 F & P & B & C --> O[View output]
 O --> D[Display transform and host overlays]
 O --> W[Linear capture or bake]
 D --> H[Present]
~~~

## Ownership and minimum contracts

|Owner|Owns|Borrows or returns|
|---|---|---|
|Qt, GLFW or future offline host|Surface lifetime, logical view identity, input, simulation clock, user preferences|Requests a view and receives completed image, diagnostics or cancellation|
|Gfx device context|VulkanDevice, allocator, enabled capabilities, queues, command pools, retirement timeline or existing fences|Supplies device-scoped uploads, shader modules, descriptors and allocation budgets|
|Presentation and frame coordinator behind EngineFrameRenderer|Swapchain binding, acquire, frame slots, submissions, capture coordination, present and recovery|Imports target state and releases it in declared final layout. Offline jobs can own a non-present target later|
|Extraction and asset services|Immutable CPU records, references to versioned assets and change log|No device handles in gameplay or serialized scenes|
|Optional GPU services|Resident geometry and textures, shared samplers, optional skin cache and AS per device and compatible geometry policy|Provides leases pinned to completion. Per-view history stays with its consumer|
|Renderer instance and features|Pass selection, specialized tables, intermediate targets, history and quality policy|Returns scene-linear color or declared display output, optional depth, IDs, velocity, statistics and validity|
|Host composition|Editor gizmos, selection, debug, runtime HUI and output encoding|Requests depth or ID only when needed. Keep legacy overlay ordering until capture parity is established|

**Implemented in A5.3** ([design](RENDERER_INTERFACE_ARCHITECTURE.md)). Hosts render through `Renderer` (`engine/Render/Renderer.h`) and create it with `CreateRenderer` from a registration record (the A4.6 `RendererProfile` plus a factory). The device and the presentation target stay with the host and are borrowed. GPU meshes moved out of Standard into `GpuMeshLibrary`. Editor composition a renderer may provide (picking, gizmo, wireframe, material preview, probe-bake geometry) is `RendererEditorFeatures`. Standard Fidelity (`EngineFrameRenderer`) is the only implementation, and the presentation and frame coordinator is still inside it. A view request is still `RenderCamera` plus `FrameRenderConfig`. The richer request above (prior camera, jitter, crop, output semantics) waits for a consumer that needs it.

A view request carries snapshot epoch, camera and prior camera, render/output extent, crop, jitter, exposure, feature request, output semantics and reset flags. A plan declares required inputs, outputs and work. Record through a bounded context. Engine alone submits. Start with internal C++ calls and one graphics queue. Keep Vulkan-specific stage masks, layouts and allocation in Gfx. A future Metal or DX12 prototype must first demonstrate a second shipping target. Portable asset semantics and pass intent already leave room for it.

## Scene extraction

~~~mermaid
sequenceDiagram
 participant S as Simulation
 participant X as Extractor
 participant G as GPU services
 participant V as View
 S->>X: Publish completed tick and changed IDs
 X->>X: Resolve hierarchy, versions and bounds
 X->>G: Pin versions and queue changed ranges
 X->>V: Immutable snapshot and camera
 G->>V: Ready resources and dependencies
 V->>G: Completion token for referenced versions
~~~

1. Start with a full deterministic gather after hierarchy, camera and pose evaluation. Compare with old lists before using it. Stable key combines scene epoch, entity generation and submesh or attachment identity. Dense GPU indices may move. Preserve a mapping for picking and temporal reuse. Reused ECS slots cannot inherit history.
2. Store world and previous transforms, bounds, mesh ranges, material/instance IDs, light type and units, environment, camera projection, layers, cast/receive flags, per-view visibility inputs, current and previous pose handles. Keep view models, editor isolation, transparent order and particle billboarding view-dependent. Maintain separate camera, shadow and trace eligibility.
3. Track spawned, changed and removed records by generation. Propagate parent changes and asset reloads. Detect untracked direct ECS writes with development full-gather comparisons. Snapshot pages use copy-on-write only if measured. Bounded queues apply backpressure. Never hand a worker mutable registry pointers. Partition immutable ranges, merge deterministically, upload coalesced dirty intervals.
4. Advance previous state from the last frame actually rendered by each view. Rebase both transforms to the same origin for large worlds. Keep higher precision at extraction when source precision permits. Reject history on cuts, teleports, missing pose, topology or origin discontinuity. Compute motion from current and previous deformed positions including morph and skin data. Publish unjittered previous-minus-current UV and separate jitter.
5. Pin geometry, texture and material versions through GPU completion. Stream coarse LODs first with explicit missing-resource flags. A replacement changes shading and possibly BLAS versions. Maintain conservative bounds for deformation. Start CPU frustum testing before Hi-Z occlusion. Validate thin, newly visible and fast-moving objects. Never camera-cull the entire RT world.

## Frame planning

~~~mermaid
flowchart LR
 A[Acquire or import] --> U[Uploads and skin]
 U --> Z[Shadows or AS]
 Z --> L[Scene shading or integration]
 L --> R[Optional reconstruction]
 R --> M[Display mapping]
 M --> O[Overlay and present]
 L --> E[Linear export]
~~~

Initially annotate existing command order and time it. A small graph becomes worthwhile when optional effects share intermediates. Declare image subresource or buffer range, access, stage, layout, queue, initial/final state, size class and persistence. Reject uninitialized reads, missing writers, incompatible formats and cycles. Version writes, capture read-after-write, write-after-read and write-after-write edges. Preserve load/store behavior. Root culling at presentation, readbacks, external side effects and history writes. Keep imported swapchain, persistent history and cached AS outside transient allocation.

Compile a stable order, emit barriers around existing render passes, account for implicit transitions once, then compare validation logs and captures. Example: bloom storage write to fragment sampled read requires compute-write visibility and a compatible layout. A resize invalidates extent resources and plan keys. Cache by capability set, view signature and pass topology. Expose pass timings, dependencies, resource lifetimes and peak bytes. Pool first. Alias only disjoint lifetimes with compatible memory requirements, discard semantics and explicit barriers. Add queue transfers and semaphore waits only after timestamps prove overlap exceeds synchronization and memory costs. Extension passes declare the same contract.

## Execution plans

- **Fidelity.** Keep existing forward PBR, probes, shadow maps, transparency and post. Prototype tiled/clustered light lists if light loops dominate. Deferred adds bandwidth and complicates transparent/custom lobes. Require measured opaque overdraw or lighting benefit before adopting it. Add optional SSR with probe misses, then ray-query substitution, volumetrics and temporal reconstruction individually.
- **Performance.** Select a bounded forward plan before allocation. Limit lights per object, share static batches, instance compatible opaque ranges, sort blended ranges, use baked probes and a small shadow atlas. Omit AS, tracing layouts, full G-buffer, velocity, temporal history and bloom chain unless requested. Test direct output where exposure permits, otherwise one compact color target. Compare attachment traffic and resident bytes against Fidelity. Reject a mode that only changes toggles.
- **Canvas.** Request sprite/tile fragments only. Orthographic pixel snapping after camera projection, integer scale with letterbox, nearest atlas sampling with gutters, stable layer/order sorting, adjacent compatible instancing, dirty tile chunks, optional normal/light buffer, 2D shadow polygons and lightweight particles. No mandatory mesh tables, 3D light UBO, probes, AS or HDR post. Isometric ordering needs project-defined depth ties. 2.5D explicitly imports a Standard color/depth layer with agreed projection and blend space. Share texture upload, command scheduling, output and UI. Revisit device minimums before claiming low-end support.

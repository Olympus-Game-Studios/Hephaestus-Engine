# Atmosphere and Volumetrics 1.0: architecture audit and implementation plan

Status: **architecture approved 2026-12-27 with corrections. Not started.** The branch integration it waited for (I0) is done as [Renderer Consolidation](RENDERER_CONSOLIDATION_PLAN.md), on `integration/renderer-consolidation`. V0 and V1 can begin once that is accepted, with fresh baselines. Planning only so far: no source, shader, project or build file was changed, nothing was built or tested, and no performance was measured. Audit baseline: checkout `D:/OlympusGames`, branch `feature/universal-rendering`, commit 19839aa (Multi-Renderer 1.0).

**Revision 3 (2026-12-30)** checks every premise against the consolidated engine (d44ac90). **[Section 2.9](#29-after-the-consolidation) has the result and wins over older text.** Sections 2.0 to 2.8 are kept as the audit they were: they describe 19839aa before the consolidation, line numbers included.

**Revision 2 (2026-12-27)** corrects the first audit, which read one branch and described the result as "the engine". It also records the review decisions ([17.2](#172-decisions)).

How to read claims in this document:

| Mark | Meaning |
|---|---|
| **Verified** | Read in the source at 19839aa. Links point to the file; line numbers are from that commit. |
| **Foundations** | Read in the source of `origin/feature/rendering-foundations` at 158129b. Those files are not in this branch, so their names are not links. |
| **Published** | A figure or method from a cited public source, on that source's hardware. Not a Hephaestus result. |
| **Proposed** | A design in this plan. It does not exist. |
| **Assumption** | Believed but not verified or measured. Each has a milestone that settles it. |
| **Future** | Outside the initial scope. |

Unmarked statements in sections 2 and 3 are verified or published as those sections say. Everything from section 4 onwards is proposed unless marked otherwise.

## Contents

1. [Executive summary](#1-executive-summary)
2. [Existing engine audit](#2-existing-engine-audit)
3. [Research and references](#3-research-and-references)
4. [Recommended architecture](#4-recommended-architecture)
5. [Alternatives and trade-offs](#5-alternatives-and-trade-offs)
6. [Architecture and data flow](#6-architecture-and-data-flow)
7. [Render pass ordering](#7-render-pass-ordering)
8. [GPU resources and memory](#8-gpu-resources-and-memory)
9. [Renderer compatibility](#9-renderer-compatibility)
10. [Quality profiles](#10-quality-profiles)
11. [Components and volume materials](#11-components-and-volume-materials)
12. [Editor and artist workflows](#12-editor-and-artist-workflows)
13. [Performance strategy](#13-performance-strategy)
14. [Correctness and temporal stability](#14-correctness-and-temporal-stability)
15. [Milestones](#15-milestones)
16. [Testing and acceptance](#16-testing-and-acceptance)
17. [Risks and unresolved decisions](#17-risks-and-unresolved-decisions)
18. [Recommended initial scope](#18-recommended-initial-scope)
19. [Future expansion](#19-future-expansion)
20. [Complexity assessment](#20-complexity-assessment)

---

## 1. Executive summary

**Recommendation.** Build a froxel volumetric system in compute that runs *before* the main pass, and apply its result *inside the surface shader*. Pair it with an analytic height fog that both renderers share. Deliver V0 to V3 first: baselines, shared fog, shadowed volumetric lighting, then local volumes and volume materials.

The engine is a better starting point than expected in some places and a worse one in others:

| Helps | Hinders |
|---|---|
| Shadow maps and probes are finished before the main pass, so froxels can be lit there with no pass restructuring | No 3D textures anywhere in the engine |
| One surface shader draws opaque, masked, transparent, skinned and particle geometry, so fog applied there covers them all | That shader is now compiled in several variants, and fog must be in each |
| The camera-cut decision is made once, before any pass, and covers jumps, turns and zooms | Shadow maps are only made visible to the fragment stage |
| Temporal history, motion vectors, sampled depth, FSR and dynamic resolution exist | A ray traced sun skips the cascade maps that fog would need |
| Lights are in a world-space grid that a compute shader can read | The engine has only been measured on an RTX 4090 |

**Where this plan departs from the brief**, with reasons in the linked sections:

1. **No depth-aware composition pass for fog.** The froxel volume already holds the answer for every depth. Reading it per fragment is simpler here than resolving depth, and it handles transparency correctly ([4.3](#43-applying-fog)).
2. **Fewer components.** Four new ones over the whole initiative, not six. `VolumeEmitterComponent` becomes fields on the particle emitter, and wind becomes scene data when clouds need it ([11.1](#111-components)).
3. **Volume materials come in two steps**: fixed parameters first, then the material graph. A Volume domain in the graph compiler before the look is proven would be the riskiest item in the first phase ([11.3](#113-volume-materials)).
4. **The first visible result moves into V1.** Analytic height fog in both renderers proves the shared data path. A milestone of pure foundations would not be independently testable.
5. **V8 is not a phase for performance and correctness.** Those are gates in every milestone. V8 only covers combined scenes, hardware breadth and documentation.
6. **The combined budgets are plausible for fog and sky, but not for Medium with volumetric clouds** ([13.2](#132-the-proposed-budgets)). They also cannot be verified on current hardware.
7. **Sequencer, FSR, motion vectors and temporal history are reused.** They came with the consolidation. Nothing of the kind is built again.

**Order of work.** V0, then V1. V0 adds benchmark scenes, moving-camera capture and baselines, with no engine change. V1 adds the Fog component, its scene record and analytic height fog in both renderers, and measures the per-fragment cost of applying fog. V2 waits for review of those results.

---

## 2. Existing engine audit

All findings in this section are verified unless marked.

### 2.0 Repository state and correction

**What was audited:** `D:/OlympusGames`, branch `feature/universal-rendering`, commit 19839aa, with no source changes and equal to its remote. A second worktree, `D:/OlympusGames-a48`, is detached at f8291fb, an earlier commit of the same branch.

> **Update, 2026-12-27:** the newest work is `origin/fix/no-qt-lottie` at 971d813, seven commits after 158129b, and it contains every related branch. Branch facts, conflicts and the approach are now kept in the [consolidation plan](RENDERER_CONSOLIDATION_PLAN.md). The rest of this section records what was known when option A was chosen.

**What was missed:** `origin/feature/rendering-foundations`, last commit 158129b (2026-12-03). All five files named in the review are there. They were not moved or deleted here. This branch never had them.

| | `feature/universal-rendering` | `feature/rendering-foundations` |
|---|---|---|
| Fork point | ea15a53, `main`, 2026-11-19 | The same |
| Commits since | 10 | 96 |
| Size of change | 234 files, +39,134 lines | 556 files, +82,925 lines |
| Merged to `main` | No | No |
| Hardware noted in its documents | RTX 4090 | RTX 5090, and an AMD integrated GPU for FSR |

No other copy of the named files was found on this computer's drives. The newer work was on another machine and has since been pushed.

**What `rendering-foundations` provides** (Foundations):

| System | Where | State |
|---|---|---|
| Temporal accumulation and upscaling | `engine/Gfx/TemporalResolve.*`, `shaders/temporal_resolve.comp` | Two full-size histories, depth and colour rejection. Jitter only in Play and games |
| Motion vectors | `engine/Gfx/MotionVectors.*` | Moving and skinned meshes. Transparent surfaces mark pixels reactive |
| FSR 1 and FSR 3.1 | `engine/Gfx/FsrUpscaler.*`, `extern/FidelityFX-SDK` submodule | FSR 3.1 needs AMD's DLL and falls back to the engine's upscaler |
| Dynamic resolution | `UpscaleMode::Dynamic` in `RenderQuality.h` | Driven by GPU frame time |
| Sampled scene depth | `VulkanSwapchain.cpp` | `SAMPLED` usage, stored after the scene pass. Scene and tone map are already separate passes |
| Camera cuts | `EngineFrameRenderer.cpp`, about line 7090 | Resets on a scene change, another view camera, a jump over 5 m, or `ResetTemporalHistory()`. A pure rotation cut by the same camera is not detected |
| Several views per frame | `SetCameraViews`, up to 4 | Each view has its own temporal history |
| Sequencer | `engine/Animation/`, `SequencerPanel.cpp` | Animates anything in `AnimatablePropertyRegistry` |
| Lighting | `LightGrid.*`, `ProbeCascades.*` | World-space light grid, camera-following GI grids, area lights |
| Animated meshes in the ray traced scene | `ProbeRayTracer.*` | Skinned meshes included |
| Rendering regression suite | `RenderRegressionTests.cpp` | Fixed scenes with reference images |

A search of both branches found no 3D textures, and a search of every branch found no volumetric or froxel code. **Volumetrics duplicate nothing.**

**What stands in the way.** The branches solved several of the same problems differently:

| Concern | Universal | Foundations |
|---|---|---|
| What the renderer reads | `RenderScene`, retained and incrementally synchronized | `FrameScene`, a snapshot rebuilt each frame, in a Foundation library that must not see `Scene`. Hephaestus Modeler depends on that boundary |
| Renderer choice | Registry with two renderers | One renderer |
| Quality | `RendererQualitySettings`, `graphics.json` | `RenderQuality` and `UpscaleSettings`, `graphics.ini` |
| Materials | Universal materials, registry, cooked programs | Layered materials, more blend modes, native asset pipeline |
| Batching, culling, GPU timers | Own versions | Own versions |
| Scene files | `.hpscene` | `.hescene`, with a project upgrade |

A trial merge in memory (`git merge-tree`; no branch or file was touched) gives **43 conflicting files, 240 conflict regions and about 9,400 lines inside them**. `EngineFrameRenderer.cpp` alone has 114 regions. Files V1 must change are among them: `Components.h`, `SceneSerializer.cpp`, `EngineFrameRenderer.cpp`, `VulkanPipeline.cpp`, `triangle.frag` and `CMakeLists.txt`.

**Options**

| | A. Integrate first | B. Port selected systems | C. V0 and V1 now, integrate before V2 |
|---|---|---|---|
| Work | New branch in its own worktree. Merge everything, with the universal architecture as the base | Bring temporal, motion vectors, depth and FSR here: about 1,200 lines in their own files, plus wiring. Sequencer later | No integration yet |
| For | One engine afterwards. Baselines and fog costs are measured once, with the real temporal pipeline | Smaller. Gives V2 what it needs | Fog is visible soonest. V1 needs no temporal system |
| Against | Large. Needs an answer on `RenderScene` and `FrameScene` | Those systems then exist twice and conflict again in the later merge. Sequencer still missing | V0 baselines and V1 measurements must be repeated. V1 adds to conflicts in at least six files |

**Recommendation: A**, as its own milestone **I0** with its own review ([15](#15-milestones)). Both branches have to reach `main` eventually, and the cost grows with every commit on either. Proposed ground rules:

- Universal's registry, `RenderScene`, quality table and material system stay. Foundations' temporal pipeline, upscalers, light grid, GI grids, Sequencer and asset pipeline move onto them.
- The open question is the renderer's input. `RenderScene` already keeps the renderer away from `Scene`, but it reads `Scene` itself. The proposal is to separate its retained data from the code that fills it, so the data satisfies the Foundation boundary and Modeler can fill it without a `Scene`. **This needs a short design note and approval before any merge.**

The rest of section 2 describes `feature/universal-rendering` unless it says Foundations.

### 2.1 Renderers, selection and scene data

| System | What exists | Reuse | Missing or limiting |
|---|---|---|---|
| Renderer interface | One `Renderer` per target, one view per `RenderFrame` ([Renderer.h](../../engine/Render/Renderer.h)) | As is | `RenderCamera` has no view identity and no cut signal. Foundations has both, outside `RenderCamera` |
| Registration | `RendererRegistration` with a profile, factory and target preparation ([RendererRegistry.cpp](../../engine/Gfx/RendererRegistry.cpp)) | As is | Nothing |
| Standard Fidelity and Performance | One shared core, `EngineFrameRenderer`, with `StandardFeatures` switches ([EngineFrameRenderer.cpp](../../engine/Gfx/EngineFrameRenderer.cpp), 8,796 lines) | Fog is implemented once in the core and scaled by settings | The file is already very large. Volumetrics must live in their own class |
| On-demand targets | `neededTargets` and `updateRenderTargets` (lines 356 and 382) create and release shadow, probe and bloom targets | The model for all volumetric memory | Changes call `vkDeviceWaitIdle`. Fidelity allocates everything up front, which fog must not do |
| Quality settings | One table describes each setting for files, editor, Lua and the resolver ([GraphicsSettings.h](../../engine/Render/GraphicsSettings.h)) | Add rows | Nothing |
| Capabilities | `RendererCapability`, `DeviceCapability` and `RendererProfile` ([MaterialCompatibility.h](../../engine/Material/MaterialCompatibility.h)) | Add a volumetric capability when a renderer can differ | Nothing |
| Shared Render Scene | `RenderScene::Synchronize`. `syncOthers` (line 777) copies lights, environment, probe volumes and particles each frame ([RenderScene.cpp](../../engine/Render/RenderScene.cpp)) | Fog records follow `RenderProbeVolume` | `CompareWithFreshExtraction` (line 881) must learn new records |
| Hosts | Editor and packaged game both synchronize and then call `RenderFrame` ([GameMain.cpp](../../engine/Game/GameMain.cpp), [QtEditorEngine.cpp](../../engine/UI/QtEditor/QtEditorEngine.cpp)) | As is | Hosts must report cuts |

### 2.2 Vulkan, frame order and depth

The frame records in this order: ID picking (when asked), sun cascades, probe scene, local shadow atlas, probe GI, **main render pass**, capture. There is one command buffer, one graphics queue and two frames in flight.

- **Insertion point.** After probe GI and before `recordMainPass` ([EngineFrameRenderer.cpp:1200](../../engine/Gfx/EngineFrameRenderer.cpp)), every light input is ready. No other pass has to move.
- **Barriers.** The shadow render pass makes its maps visible to the *fragment* stage only ([line 2782](../../engine/Gfx/EngineFrameRenderer.cpp)). It needs the compute stage too, or froxel lighting would race the shadow writes.
- **Main pass.** Subpass 0 draws the skybox first, then opaque and masked batches, then sorted transparents including particles. Subpass 1 tone maps, then draws the editor overlays and runtime UI. Overlays and UI are therefore outside the fogged image by construction.
- **Depth.** `D32_SFLOAT` where supported, cleared to 1, created with attachment usage only and mostly discarded ([VulkanSwapchain.cpp](../../engine/Gfx/VulkanSwapchain.cpp)). There is no prepass and no reconstruction. In Play, view models, draw-over-world meshes and the world occupy separate viewport depth ranges. Reconstructing position from depth would have to undo that.
- **HDR.** Fidelity uses RGBA16F, Performance R11G11B10F with RGBA16F as the fallback. Neither depends on destination alpha.
- **3D images.** None. [VulkanTexture.h](../../engine/Gfx/VulkanTexture.h) is 2D only.
- **Descriptors.** Set 0 uses bindings 0 to 12, so 13 and up are free. Its texture array alone is above what some drivers allow; there the set comes from an update-after-bind pool, and every pool for it needs the same flag (`VulkanDevice::textureSetsUpdateAfterBind`). Set 1 is skinning and set 2 is probe GI.
- **Compute.** Bloom (`recordBloom`, line 7514) and [ProbeGI](../../engine/Gfx/ProbeGI.h) are the precedents. There is no compute queue, subgroup use or 16-bit float use.
- **Device.** The first Vulkan device is chosen ([VulkanDevice.cpp](../../engine/Gfx/VulkanDevice.cpp)). Storage writes to R11G11B10F need an optional feature; RGBA16F storage is core.
- **Render scale.** The scene is drawn into the top left of full-size targets, then upscaled bilinearly. Froxel lookups must divide by the scene extent, not the target size.

### 2.3 Lighting, shadows, sky and post

| System | What exists | Consequence for volumetrics |
|---|---|---|
| Lighting block | `LightingUBO` in [lighting_common.glsl](../../shaders/lighting_common.glsl), already used by the probe compute shader | A froxel shader can include it unchanged |
| Local lights | 16 point and 16 spot at most. A 32×18 screen-tile bitmask picks them; perspective only | Reuse the mask per froxel column. It has no depth range, so each light still needs a sphere test |
| Light falloff | `1/(c + l·d + q·d²)`, cut to zero at `range` | The cut is visible as a hard sphere in fog. Volumetric lighting needs a smooth window |
| Light units | Unitless intensity | Presets cannot be physically calibrated. A photometric change is out of scope |
| Light transforms | `RenderLight.position` and `direction` ignore parents ([RenderScene.h:135](../../engine/Render/RenderScene.h)) | A parented flashlight is already wrong on surfaces. Beams will make it obvious. Fixing it changes existing scenes, so it needs its own decision |
| Sun shadows | Up to four cascades in a 2×2 atlas, 500 m default reach | Usable by froxels. The sampling functions use the surface normal, so they need a normal-free variant |
| Shadow strength | `shadowStrength` defaults to 0.7 | **30% of the sun would scatter inside closed rooms.** Fog needs its own strength, defaulting to 1 |
| Local shadows | Four point and eight spot lights at most, fewer on lower profiles | Lights without a tile would scatter through walls |
| Ray traced sun | Skips the cascade pass (line 1166 and `m_sunRayTraced`) | Fog would be unshadowed. Handled in [4.9](#49-sun-shadows-for-fog) |
| Ray traced local lights | Get no atlas tile | Same problem, same rule |
| Shadow casters | Kept for the whole camera slice of each cascade | Correct for froxels inside the view. Tall casters beyond the cascade depth range are a known gap |
| Orthographic views | Editor disables shadows ([QtEditorEngine.cpp:2451](../../engine/UI/QtEditor/QtEditorEngine.cpp)), all lights evaluated | Froxels are not worth running there |
| Probe GI | First enabled volume only, irradiance and visibility atlases | Candidate for indirect in-scattering. Costs eight probe fetches per lookup |
| Sky | Solid colour or HDRI. Ambient light comes from the HDRI as spherical harmonics. HDRI `rotationYaw` is authored but not applied in the shader | Both must keep working. V5 must feed the same ambient and reflection inputs |
| Tone mapping | Manual exposure only, bloom from the scene image | Fog lands before both, which is correct. There is no auto exposure to interact with |
| Shader time | Wall clock since start (line 3285), never paused | Fog animation needs its own pause-aware time |

### 2.4 Materials and shaders

- [triangle.frag](../../shaders/triangle.frag) shades every surface. Material Graph programs are compiled against the same source, so a change there reaches graph materials too. It also changes the surface hash, so every graph program recompiles once into the derived cache. Multi-Renderer 1.0 did this as well. Packaged games must be recooked.
- Additive materials and the Unlit view return early (lines 437 and 443). Each needs its own fog treatment.
- Alpha blending uses source alpha over, and keeps destination alpha.
- [UniversalMaterial.h](../../engine/Material/UniversalMaterial.h) describes surfaces only. The graph has no volume output, noise operation or 3D texture sampling. The `Instance` material kind exists without a producer.
- Shaders are listed by hand in [CMakeLists.txt](../../CMakeLists.txt) (from line 1340). [PackageStager.cpp](../../engine/Build/PackageStager.cpp) filters some shaders per renderer.

### 2.5 Particles, authoring, profiling and validation

- **Particles.** CPU simulated and deterministic per seed ([Components.h:543](../../engine/Scene/Components.h)). Drawn as one camera-facing quad per draw, 768 at most (line 5208), with no soft intersection. Usable as a density source, but the draw cap must not limit it.
- **A new component touches many files.** Components, serializer, prefab capture and apply, prefab overrides, automation metadata, inspector selection model, editor window, an inspector class, icons, viewport drawing, Lua and tests. **`ProbeVolumeComponent` and `EnvironmentComponent` are missing from prefab support**, so copying their pattern would inherit that gap.
- **Profiling.** `GpuPass` timers, 4,096 frames of history, and `renderer.get_stats` and `renderer.profile` ([RenderProfiling.h](../../engine/Gfx/RenderProfiling.h)). New passes extend the enum.
- **Benchmarking.** [rendering_baseline.py](../../tools/rendering_baseline.py) generates scenes and profiles fixed cameras. **It cannot move a camera**, so it can show neither ghosting nor motion cost.
- **Tests.** 93 `add_test` entries. They were not run for this plan.

### 2.6 Systems on this branch, on Foundations, and on neither

| Item | This branch | Foundations | Effect on the plan |
|---|---|---|---|
| FSR, temporal upscaling and anti-aliasing | No | Yes | Reuse. Fog lands before the resolve, so it is accumulated and upscaled with the scene |
| Motion vectors | No | Yes | Froxels do not need them. Fogged pixels move with their surface |
| Camera cut decision | No | Yes | **One decision for all histories.** It is made after the scene pass today and must move before the froxel pass. Rotation cuts are added there |
| Dynamic resolution | No | Yes | The grid does not depend on resolution. Lookups use the drawn extent |
| Sampled depth, split scene pass | No | Yes | Integration meets the V6 cloud prerequisite |
| Sequencer | Clip timeline for characters only | Yes | Fog fields are registered as animatable properties. No fog-specific timeline work |
| Several views in one frame | No | Up to 4 | Extra views use analytic fog ([8.3](#83-ultra-allocation-review)) |
| Rendering regression suite | No | Yes | V1 adds fog cases to it |
| Async compute | No | No | Not used until a measurement justifies it |
| Material instances | Reserved, no producer | Not checked | Component overrides replace them at first |
| Large-world coordinates | 32-bit world space | 32-bit world space | Noise is evaluated relative to a local origin |
| Networking | No | Not checked | Multiplayer smoke is a determinism requirement only |

### 2.7 Prerequisites found by the audit

| Prerequisite | Needed by | Size |
|---|---|---|
| **I0: integration with `rendering-foundations`** | V0 (option A) or V2 (option C) | Very large |
| Moving-camera capture in the benchmark tool | V0 | Small |
| Camera cut decision shared by all histories, made before the froxel pass | V2 | Small after I0 |
| 3D image support | V2 | Small |
| Compute stage in shadow pass dependencies | V2 | Small |
| Shadow lookup without a normal, in a shared include | V2 | Medium |
| Sun visibility for fog when surface shadows are ray traced ([4.9](#49-sun-shadows-for-fog)) | V2 | Medium |
| Parented light transforms ([2.8](#28-parented-lights)) | V2 | Small, with its own review |
| Sampled scene depth and a main pass split | V6 only | None after I0 |
| Ambient and reflection inputs from something other than an HDRI file | V5 only | Large |

### 2.8 Parented lights

**Cause.** `RenderScene::syncOthers` ([RenderScene.cpp:777](../../engine/Render/RenderScene.cpp)) copies the light's local position and a direction built from its local rotation. It already computes the correct world matrix, for gizmos. Lights reach the renderer through those two fields, so correcting them there corrects surface lighting, shadows and fog together. Foundations behaves the same way in `FrameSceneAdapter.cpp` and documents it as kept on purpose.

**Fix.** Position comes from the world matrix. Direction is the world matrix applied to the light's −Z axis, normalized. No volumetric code computes a light transform.

**Compatibility survey.** A script read 1,093 scene, prefab and blueprint files: those under `C:/Users/azamb` and on `D:`, without the older worktree and automation build copies, plus those on Foundations. They hold 7,358 lights, most of them in generated benchmark scenes. **None is parented.** One deliberately broken test file could not be parsed.

| Case | Effect of the fix |
|---|---|
| Light without a parent | Same position. Rotation order is the same (X·Y·Z), so direction differs by float rounding at most |
| Light under a parent | Moves to where its gizmo already is |
| Prefab instance placed under another entity | As above. Lights parented by scripts at run time cannot be found by a file survey |
| Foundations' `local_lights` regression case | Contains a parented point light on purpose. Its reference image changes and needs approval |

Projects on other machines were not surveyed. The Elite Force remaster and FPS Redline, named in Foundations' changelog, should be checked there.

### 2.9 After the consolidation

Checked by reading the source at d44ac90. Nothing here was measured or built for volumetrics.

| Topic | The plan assumed | Consolidated engine | Effect |
|---|---|---|---|
| **Camera cuts** | Decided after the scene pass, without rotation. Had to move | `IsCameraCut` in [FramePicture.h](../../engine/Render/FramePicture.h), decided while the frame's uniforms are filled, before every pass. Scene or projection change, over 5 m, over 60° or a zoom by 1.5 in one frame; tighter when the active camera changes | **Prerequisite met.** Froxel history reads `m_view.cut`. No host change |
| **Previous camera** | To be added | `m_view.previousViewProj`, without jitter | Reprojection can use it |
| **Temporal history** | One per view, on the other branch | `TemporalHistory`, one per view, for the main and up to four camera views. Off in Performance and with FSR 3.1 | Fog is accumulated with the scene. With temporal off, froxel history alone must be stable. That is the Performance case |
| **Motion vectors** | Moving and skinned meshes | The same, plus blended surfaces marked for FSR 3.1. Nothing for froxels | As planned: fogged pixels move with their surface |
| **Jitter** | Known only for Foundations | Drawn projection only. Culling, shadows and `m_view` stay unjittered | Froxels are placed with the unjittered matrices. Surfaces look them up by position |
| **Sampled depth** | Needed for V6 | `SAMPLED`, stored after the scene, barrier to compute present | V6 prerequisite met |
| **Dynamic resolution** | "Not available" ([13.1](#131-techniques)) | `renderScale`, `dynamicResolution`, `minimumRenderScale`, `targetFps`. The drawn extent is in `FramePicture::scene` | Froxel size does not depend on it. Look up by drawn extent |
| **FSR 1 and 3.1** | On the other branch | Settings, never switched on automatically. Both run after the scene and before bloom | As planned |
| **Lights** | 16 point and 16 spot, 32×18 screen tiles, perspective only | World-space light grid ([LightGrid.h](../../engine/Gfx/LightGrid.h)), bindings 11 and 12, same for every view | **Simpler and better.** A froxel looks up its cell by position. No screen mask and no depth-range test. [4.2](#42-the-froxel-pass) and [13.1](#131-techniques) read "light grid" for "tile mask". The lookup functions must move from `triangle.frag` to an include |
| **More light kinds** | Point and spot | Also area lights, glowing objects and dynamic lights over baked ones (`GridLight::shadow.z`) | V2 decides which scatter. Proposal: point and spot. Area as a spot. Glow no |
| **Render Scene** | Reads `Scene` itself | In the Foundation library without ECS. Filled by `SceneSync` (games, editor) or `SyncFrameScene` ([FrameSync.h](../../engine/Render/FrameSync.h)), with change lists for objects and materials. Lights, environments, probes and particles are copied each frame | The fog record goes beside `RenderProbeVolumeRecord` and is filled in `SceneSync.cpp`, not in `RenderScene.cpp`. One or 64 records copied each frame are cheap |
| **Foundation boundary** | Open question | Settled. `HephaestusFoundation` has no ECS, editor or game code; Modeler links it alone | `VolumetricFog` belongs to Foundation, `FogComponent` to Runtime. `FrameScene` gets no fog until an application asks. Without a record nothing may be allocated, and Modeler checks that |
| **Surface shader variants** | One program | `triangle.frag` with constants 0 `FAST_SHADOWS`, 1 `EXTENDED_LIGHTING`, 2 `COMMON_SURFACE`, with and without ray tracing, plus graph programs | Fog is one call at each exit of `main`, so all variants get it. **V1 measures the common variant on its own:** it exists to be small, and fog must not undo that. No fog constant without a measurement, since each constant doubles pipelines |
| **Surface kinds** | Unlit and additive exit early | Also layered, lightmapped, multiply and multiply 2x | New rule: **multiply** surfaces fade towards their neutral colour (white, or grey for 2x) by transmittance and add no in-scatter. Layered and lightmapped surfaces are fogged like opaque ones |
| **Screen-space reflections** | Not considered | Read last frame's HDR picture, which will contain fog | The reflection is already fogged up to the hit, then again by the surface's own fog. Slight error; V1 checks it. HDRI and ray traced reflections see no fog |
| **Extra views** | Up to 4, on the other branch | Camera views and picture-in-picture, plus UI render targets | As planned: extra views use analytic fog. UI targets none |
| **Free bindings** | Set 0 from 10 | Set 0 is used up to 12 | Fog starts at 13. The sky has its own set |
| **Memory on demand** | Fidelity allocates everything | `neededTargets` for shadows, probe sun map, bloom, history, motion, post and FSR | The model for froxels. **It still allocates the full sun atlas when the sun is ray traced** (67 MB at High, 268 MB at Ultra), as [4.9](#49-sun-shadows-for-fog) noted |
| **Shader time** | Wall clock, never paused | Sum of the frame times the host passes | Fog time may use it if hosts pass 0 while paused. V1 checks |
| **Parented lights** | Wrong position | Unchanged, now in `SceneSync.cpp` (`out.position = transform->position`) | **Still open.** Fix before V2, one place |
| **Animation** | Clips for characters only | Sequencer with `AnimatablePropertyRegistry` | Fog fields are registered in `AnimatableProperties.cpp` |
| **Prefabs** | Environment and probe volume missing | Still missing in `PrefabComponentIO.cpp` | Fog must be added there on purpose |
| **Moving-camera capture** | Missing | A packaged game records it: `--benchmark` with `--benchmark-fixed-step` and `--capture`, with a scripted camera. The `TemporalMotion` test compares moving frames with a reference | **Prerequisite met** for packages. V0 only adds scenes |
| **Other hardware** | None | None. A package for testing elsewhere is in [tools/gpu_validation](../../tools/gpu_validation/README.md) | V2's "one AMD or Intel run" can use it |

**What each milestone still needs**

| Milestone | Genuine prerequisites left |
|---|---|
| **V0** | Acceptance of the consolidation. No code. Baselines come from that build |
| **V1** | V0. The surface cost test must cover both surface variants, layered and multiply surfaces. Nothing in the engine blocks it |
| **V2** | 3D images with format and limit checks. A compute stage in the dependencies of the sun, local and probe shadow passes. A shadow lookup without a normal, in an include. The light grid lookup in an include. Sun shadows for fog under a ray traced sun. The parented light fix. **A result from a non-NVIDIA GPU** |
| **V3** | V2. A decision on the Performance fallback after its benchmark. Nothing else from the engine |

**Memory.** At High, froxels add 74.6 MB, and 99.5 MB at Ultra ([8.1](#81-froxel-volumes)). The consolidated renderer needs about 300 MB for a small scene at 1080p, so this is a large relative step on an 8 GB card, though not a large part of it. Releasing the unused sun atlas under a ray traced sun would pay for it.

---

## 3. Research and references

### 3.1 Findings that shape the design

| Source | What it establishes | Use here |
|---|---|---|
| Wronski, *Volumetric Fog*, SIGGRAPH 2014 [R1] | Frustum-aligned volumes of 160×90×64 or 160×90×128 with exponential depth. About 1.1 ms in total. Cost is mostly independent of screen resolution. One result applies to opaque and multiple transparent layers. Suggests temporal reprojection as the next step | The core structure, and the case for applying fog in the surface shader |
| Hillaire, *Physically Based and Unified Volumetric Rendering in Frostbite*, SIGGRAPH 2015 [R2] | Scattering plus extinction, and emission plus phase, in RGBA16F. Integration that conserves energy by integrating over each slice. Halton jitter with 5% blending of the current frame. History skipped outside the frustum. On PS4 at 900p with 64 slices: 2.95 ms with 8×8 tiles, 0.83 ms with 16×16. **Lists trails from moving lights and animated media as unsolved** | Formats, integration and jitter. The unsolved part gets an explicit mechanism in [14.2](#142-history-and-rejection) |
| Epic, *Volumetric Fog* documentation [R3] | 1 ms on PS4 at High and 3 ms on a GTX 970 at Epic. Shadowed local lights cost about three times unshadowed ones. Off at Low and Medium. Fast lights leave trails; the advice is to turn their scattering off | A cost sanity check. The same authoring control on lights |
| Epic, *Local Fog Volumes* documentation [R4] | Analytic volumes culled in screen tiles, 32 per view by default, no volumetric shadows | A model for local volumes in Standard Performance |
| Unity HDRP, fog reference [R5] and local fog reference [R6] | Overwrite, Additive, Multiply, Min and Max blending with a priority. Density expressed as a visibility distance in metres. Reprojection can ghost severely with dynamic lighting | Artist-facing density in metres. A priority, but only two blend modes |
| Hillaire, *A Scalable and Production Ready Sky and Atmosphere*, EGSR 2020 [R7] | Four small tables with no high-dimensional ones. On a GTX 1080: transmittance 256×64 in 0.01 ms, sky view 200×100 in 0.05 ms, aerial perspective 32³ in 0.04 ms, multiple scattering 32² in 0.07 ms. 0.31 ms in total at 1280×720. Works from the ground to space | The V5 design. Cheap enough to update every frame |
| Hillaire, *Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite*, 2016 [R8] | Clouds at half resolution: 0.91 ms at 720p and 1.60 ms at 1080p on Xbox One, worst case, 16 samples. Method for generating Perlin-Worley noise | The V6 layer. Noise generation to be written from the description |
| Schneider, *Nubis Evolved*, SIGGRAPH 2022 [R9] | At most 960×540 on PS4 and 1920×1080 on PS5. In-engine renders of 4 ms or less on PS4 and 2 to 3 ms or less on PS5 | Shows that good clouds cost milliseconds, on dedicated hardware and with expert tuning |
| Schneider, *Nubis Cubed*, SIGGRAPH 2023 [R10] | Voxel clouds with compressed distance fields: 2.2 to 4 ms. Rendering nearer than 200 m at 480×270 saves about half | Evidence that true 3D clouds are a separate system. Not V6 |
| Bauer, *Creating the Atmospheric World of Red Dead Redemption 2*, SIGGRAPH 2019 [R11] | One voxel and ray-march solution for the view, reflections and the sky irradiance probes | Fog, sky and ambient light should share one model. The abstract was read, not the slides |
| NVIDIA, spatiotemporal blue noise [R12] | 128×128×64 textures that converge better over time at low sample counts | Technique only. The page states no licence, so textures would be generated in-house |
| OpenVDB and NanoVDB [R13] | Both Apache 2.0 now. The project website still says MPL 2.0; the repository's licence file and README say Apache | Acceptable as an *import* dependency after review. Not a runtime need |

### 3.2 What the research does not settle

- None of these figures is for an RTX 4070 or for this engine. They range over a decade of hardware and different scenes.
- No cited source solves fast-changing lighting and smoke within a heavily reprojected volume. That is the main technical risk ([17](#17-risks-and-unresolved-decisions)).
- Guerrilla's pages state no reuse licence. Published papers are used for ideas and equations only. No code from any of these sources, including shader fragments printed in slides, will be copied.

### 3.3 References

- [R1] [Bart Wronski, Volumetric Fog, SIGGRAPH 2014](https://www.advances.realtimerendering.com/s2014/wronski/bwronski_volumetric_fog_siggraph2014.pdf)
- [R2] [Sébastien Hillaire, Physically Based and Unified Volumetric Rendering in Frostbite, SIGGRAPH 2015](https://www.slideshare.net/DICEStudio/physically-based-and-unified-volumetric-rendering-in-frostbite)
- [R3] [Epic Games, Volumetric Fog in Unreal Engine](https://dev.epicgames.com/documentation/en-us/unreal-engine/volumetric-fog-in-unreal-engine)
- [R4] [Epic Games, Local Fog Volumes in Unreal Engine](https://dev.epicgames.com/documentation/en-us/unreal-engine/local-fog-volumes-in-unreal-engine), and [Volumetric Cloud Component](https://dev.epicgames.com/documentation/en-us/unreal-engine/volumetric-cloud-component-in-unreal-engine)
- [R5] [Unity, HDRP Fog Volume Override reference](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.0/manual/fog-volume-override-reference.html)
- [R6] [Unity, HDRP Local Volumetric Fog Volume reference](https://docs.unity3d.com/Packages/com.unity.render-pipelines.high-definition@17.0/manual/local-volumetric-fog-volume-reference.html)
- [R7] [Sébastien Hillaire, A Scalable and Production Ready Sky and Atmosphere Rendering Technique, EGSR 2020](https://sebh.github.io/publications/egsr2020.pdf)
- [R8] [Sébastien Hillaire, Physically Based Sky, Atmosphere and Cloud Rendering in Frostbite, SIGGRAPH 2016](https://media.contentapi.ea.com/content/dam/eacom/frostbite/files/s2016_pbs_frostbite_sky_clouds.pdf)
- [R9] [Andrew Schneider, Nubis Evolved, SIGGRAPH 2022](https://advances.realtimerendering.com/s2022/SIGGRAPH2022-Advances-NubisEvolved-NoVideos.pdf)
- [R10] [Andrew Schneider, Nubis Cubed, SIGGRAPH 2023](https://advances.realtimerendering.com/s2023/Nubis%20Cubed%20(Advances%202023).pdf)
- [R11] [Fabian Bauer, Creating the Atmospheric World of Red Dead Redemption 2, SIGGRAPH 2019 course page](https://advances.realtimerendering.com/s2019/index.htm)
- [R12] [NVIDIA, Rendering in Real Time with Spatiotemporal Blue Noise Textures](https://developer.nvidia.com/blog/rendering-in-real-time-with-spatiotemporal-blue-noise-textures-part-1/)
- [R13] [OpenVDB repository](https://github.com/AcademySoftwareFoundation/openvdb)

---

## 4. Recommended architecture

### 4.1 Three layers

| Layer | Covers | Cost shape | Renderers |
|---|---|---|---|
| **Analytic fog** | Whole view, to the horizon. Exponential height fog in closed form | A few instructions per fragment, no memory | Both |
| **Froxel volume** | Camera to an authored distance, 100 m by default. Shadowed lights, local volumes, noise, smoke | Fixed compute cost plus one 3D fetch per fragment | Fidelity from Medium. Optional in Performance |
| **Sky and clouds** (V5, V6) | Beyond the fog | Small tables, then a separate cloud pass | Both sky; clouds scaled |

All three read the same medium: scattering and extinction per metre, emission and phase anisotropy. The analytic fog continues where the froxels stop, with the same coefficients. The remaining seam at the froxel far plane is the loss of shadows, not of density. Shadowing fades out over the last slices to hide it.

### 4.2 The froxel pass

Two dispatches, not the usual three or four:

1. **Inject and light.** For each froxel: take one jittered sample point, evaluate global fog and the local volumes that touch it, evaluate lighting, blend with reprojected history. Writes scattered light per metre (RGB) and extinction (A).
2. **Integrate.** Accumulates front to back. Writes light scattered to the camera (RGB) and transmittance (A).

Merging density and lighting removes the separate material volumes for V2 and the first part of V3. A media volume is added only when graph volumes or particle splatting need to write before lighting ([15](#15-milestones), V3.3 and V4).

**Integration.** Over a slice of length `d` with scattered light `S` and extinction `σ` held constant, the contribution is `S · (1 − e^(−σd)) / σ`. This conserves energy for any slice length [R2]. For `σ` near zero the limit `S · d` is used.

**Depth distribution.** Logarithmic, with a linear start: slices begin at 0.5 m by default rather than at the 0.1 m near plane, which would waste about a quarter of them. Fragments nearer than that interpolate towards no fog. At 60° vertical field of view and 10 m, a 160×90 froxel is about 13 cm tall. With 64 slices from 0.5 to 100 m it is about 0.85 m deep. **That depth is the scale at which thin walls leak** ([14.1](#141-correctness-by-case)).

**Lighting terms.** Sun with cascades. Point and spot lights through the light grid with atlas shadows. Sky ambient from the existing spherical harmonics. Emission. Probe volume irradiance is evaluated on High and above, only if V2 measurements allow it. Phase is Henyey-Greenstein with anisotropy from −0.9 to 0.9.

**Shadow lookups.** One comparison per froxel per light, no filtering. Jitter and history do the smoothing. This is the main saving over surface shading.

### 4.3 Applying fog

The surface shader ends with one function from a shared include. It converts the fragment position to view distance, applies analytic fog beyond the froxel range, then the froxel result:

```
colour = colour * analyticT + analyticS      // from froxel far plane to the fragment
colour = colour * froxelT   + froxelS        // from the camera to the froxel far plane or the fragment
```

| Drawn thing | Treatment | Why it is right |
|---|---|---|
| Opaque, masked, skinned | Both terms | One application per fragment |
| Alpha blended, particles | Both terms, before blending | The background behind is already fogged over its full distance. Blending `a·(C·T + S)` over it gives the correct result for a thin layer |
| Additive | Transmittance only | Adding in-scatter would count it once per layer |
| Multiply, multiply 2x | Fade towards the neutral colour by transmittance | They darken what is behind them, which is already fogged |
| Layered, lightmapped | Both terms | Opaque surfaces with their own lighting |
| Sky | Froxel result at the far slice, plus analytic fog to infinity, scaled by a "sky amount" control | Sky and distant geometry converge on the same colour |
| Editor overlays, gizmos, runtime UI | None | Drawn after tone mapping |
| Unlit and wireframe views, thumbnails, orthographic views | None | They exist to show geometry |

Screen position comes from `gl_FragCoord` over the scene extent. Distance comes from the interpolated world position, so the separate depth ranges for view models do not matter.

**Why not a composition pass?** See [5.1](#51-where-fog-is-applied). The known cost is one 3D fetch per shaded fragment, including overdraw, since there is no depth prepass. V1 and V2 measure it. The fallback is to composite opaque geometry in a full-screen pass and keep the in-shader path for transparents only.

**Disabled cost.** Two bindings (a 3D texture and a small uniform block) always exist. With no enabled fog they hold a 1×1×1 placeholder and a flag, and the shader takes a coherent branch. No dispatch runs and nothing else is allocated. A specialization constant is the alternative if V1 measures the branch as more than noise.

### 4.4 Combining media

Overlapping media add. Scattering and extinction coefficients sum, and phase anisotropy is averaged by scattering. This is physically right and independent of order.

Artists also need to *remove* fog, mostly from interiors. Each local volume has a mode and a priority:

- **Add** (default): adds its medium.
- **Replace**: fades out everything of lower priority inside its shape and puts its own medium there. With density 0 it is a "no fog here" volume.

Volumes are evaluated in priority order, with entity id as the tie-break, so results are deterministic. Unity's Multiply, Min and Max [R6] are left out until someone needs them.

### 4.5 Atmosphere (V5)

Use Hillaire's 2020 method [R7]. Rayleigh, Mie and ozone, with parameters for planet radius and atmosphere height.

| Table | Size | Regenerate when |
|---|---|---|
| Transmittance | 256×64 | Atmosphere parameters change |
| Multiple scattering | 32×32 | Atmosphere parameters change |
| Sky view | 200×100 | Sun or camera height changes. In practice every frame |
| Aerial perspective | 32×32×32 | Every frame |

Aerial perspective joins the analytic term, so distant geometry is hazed once and not twice. Rule: aerial perspective supplies the *atmosphere*, Fog supplies *weather*. Both add as separate media.

The hard part is not the sky image. The engine's ambient light and reflections come from an HDRI file. A dynamic sky needs those inputs rebuilt on the GPU at a controlled rate, spread over frames. That is the reason V5 is rated large.

The sun light gets a transmittance tint, so sunset colours the scene. This is opt-in per atmosphere component. HDRI and solid colour backgrounds stay, and remain the default.

### 4.6 Clouds (V6)

| Approach | For | Against | Decision |
|---|---|---|---|
| Layer in a planetary shell, noise and weather map [R8, R9] | Proven, authorable, bounded memory, ground and aerial views | Weak silhouettes for hero clouds, limited fly-through | **V6** |
| Local cloud volumes | Reuses local fog volumes | Froxels are too coarse and too short-ranged | Fog banks only |
| Voxel clouds with distance fields [R10] | Real fly-through | New data, streaming, an authoring tool, 2.2 to 4 ms published | Future |

The V6 layer has: weather map (coverage, type, density), Perlin-Worley base and erosion noise generated at startup, wind, evolution, self-shadowing with a short light march, a two-octave multiple scattering approximation, silver lining from a dual-lobe phase, and a cloud shadow map that the sun reads on surfaces and in froxels. Rendering is at quarter or half resolution with jitter and reprojection.

Views from below and above are in scope. Flying *through* the layer must not break, but close-up quality inside it is not a V6 goal.

V6 needs sampled scene depth. It is the first feature that does.

### 4.7 Smoke and simulation (V4)

Rendering and simulation stay separate. Anything that produces density implements the same simple contract: a bounded region and extinction at a point.

| Source | Milestone |
|---|---|
| Analytic shapes (V3 local volumes, scripted) | V3 |
| Existing particle emitters splatted into the froxels as soft spheres | V4.1 |
| CPU voxel smoke: a grid of about 32³ that expands through open space around walls | V4.2 |
| Baked sequences, NanoVDB import | Future |
| GPU fluid | Future |

**Gameplay queries.** Gameplay must never depend on the GPU. AI and line-of-sight ask one CPU function for optical depth between two points. It evaluates the same shapes and grids that the renderer consumes. The renderer's noise is cosmetic and excluded, so quality settings cannot change who sees whom. This is also what makes it usable for multiplayer later: a server without a renderer can answer it.

### 4.8 Ownership

- `engine/Gfx/VolumetricFog.{h,cpp}`: resources, pipelines, history and recording, modelled on `ProbeGI`. `EngineFrameRenderer` gains calls, not logic.
- `shaders/fog_common.glsl`: medium functions, analytic fog and the apply function. Included by surfaces, sky and compute.
- `shaders/shadow_common.glsl`: shadow lookups shared by surfaces and compute.
- `engine/Render/RenderScene`: renderer-independent fog records. No Vulkan types and no froxel terms.

No render graph is introduced. One feature with two passes and a fixed position does not justify one.

### 4.9 Sun shadows for fog

| Surface shadows from the sun | Fog uses |
|---|---|
| Cascaded shadow maps | The same maps. Nothing extra is rendered |
| Ray traced | A small sun map only fog reads, or one shadow ray per froxel. V2 measures both |
| None (the light does not cast) | Unshadowed |

**Small map.** The sun atlas is one target, and its passes read its size at run time. When only fog needs it, it is created at 1024² with two cascades that cover the froxel distance instead of 500 m. It uses the same pipelines, culling and code, so there is no second shadow system. It is not drawn when no fog is active.

This can *reduce* memory. On this branch Fidelity allocates its sun atlas even when a ray traced sun leaves it unused. At four bytes per texel that is 67 MB at High and 268 MB at Ultra, against 4.2 MB at 1024².

**Shadow rays.** No raster pass, but one ray per lit froxel (0.9 to 4.1 million per frame at the planned grids) and a second shader variant. On this branch animated characters are missing from the ray traced scene. Foundations includes them, which makes this option viable after I0.

Ray traced point and spot lights follow the same rule, with small tiles in the existing local atlas. Fog's own shadow strength defaults to 1 in every case.

### 4.10 Local volumes without froxels

Authored volumes are never dropped silently. When the grid is off, each fragment evaluates the volumes in its screen tile.

1. **Culling.** The CPU rejects volumes outside the view or past their fade distance, then marks tiles in a 32×18 mask, as local lights do today.
2. **Bounds.** Intersect the view ray with the shape in its local space. Clip the segment to the camera and the fragment.
3. **Density.** Integrate optical depth along the segment. Ellipsoids with a quadratic edge have a closed form. Boxes and cylinders use the chord length times an edge factor, which is approximate.
4. **Overlap.** Transmittance is a product over volumes, so order does not matter. Scattered light is added front to back by segment midpoint, sorted on the CPU, for up to 8 volumes per tile. Extra volumes still darken the view and lose only their own scattered light.
5. **Light.** Ambient, plus the sun with one shadow lookup at the segment midpoint, so a dark corridor stays dark. Local lights are summed once per volume on the CPU, unshadowed.
6. **Replace volumes.** Global fog inside the segment is reduced by the same coverage factor.

| Must match Standard Fidelity | May differ |
|---|---|
| Position, size, rotation and shape | Noise detail. Average density is used |
| Density. Target: optical depth through the middle within 10% | Light shafts and shadow detail inside the volume |
| Whether something behind it can be seen | Scattered light where volumes overlap |

The same code also draws volumes at Low quality in Fidelity, in extra camera views and beyond the froxel distance.

V3 benchmarks it against the 128×72×48 grid with 1, 8, 32 and 64 volumes, with and without heavy overdraw, before either becomes the default. The grid has a mostly fixed cost. The fallback costs more with every overlapping layer, so scenes with many volumes may favour the grid.

---

## 5. Alternatives and trade-offs

### 5.1 Where fog is applied

**Approved provisionally.** V1 measures it against the limits in [15](#15-milestones). Integration makes the second row cheaper to build, since the pass split and sampled depth exist there. The recommendation holds because opaque and transparent surfaces still share one pass, so transparents need the in-shader path either way.

| Option | For | Against |
|---|---|---|
| **In the surface shader (recommended)** | Handles transparency; no depth resolve or pass split; no double application; works with view-model depth ranges | Fetch per fragment including overdraw; surface shader changes, so graph programs recompile once; every surface shader must include it |
| Full-screen pass after opaque | One fetch per pixel; surface shader untouched for opaque | Transparents still need the in-shader path, so both exist; depth must become sampled; pass must split; depth ranges must be undone |
| Subpass with depth as input attachment | No pass split | Same double path; needs a new subpass between opaque and transparent in three render passes |

### 5.2 Volumetric method

| Option | Decision |
|---|---|
| Froxels | **Chosen.** Bounded cost, many lights, transparents |
| Screen-space ray march per pixel | Rejected. Cost grows with resolution, and transparents need another solution |
| Screen-space god rays | Rejected. Fails when the sun is off screen, and does not support local lights |
| Shadow volume or epipolar methods | Rejected. Homogeneous media or a single light only |
| Hardware ray traced media | Reserved for Spectra |

### 5.3 Other choices

| Question | Chosen | Alternative | Why |
|---|---|---|---|
| Grid size | Fixed height per quality level, width from aspect | Pixels per tile | Cost and memory do not jump with resolution or window size |
| Fog when the sun is ray traced | A small fog-only sun map in the existing atlas, or shadow rays, by measurement ([4.9](#49-sun-shadows-for-fog)) | Full-size cascades | A second full shadow pass gives back what ray tracing saved |
| Global fog home | Its own component | Fields on Environment | It can be absent, animated and placed in a prefab. Environment already holds two concerns |
| Froxel memory policy | On demand in both renderers | Fidelity's up-front allocation | Up to 100 MB is not "no substantial memory" when unused |
| Async compute | No | Second queue | Adds ownership transfers and driver variance for an unmeasured gain |
| Noise | One tiling 3D texture generated at startup | Math in the shader | Many octaves per froxel are cheaper as a fetch. No asset or licence needed |
| Local volumes in Performance without froxels | Analytic fallback, benchmarked against a small grid ([4.10](#410-local-volumes-without-froxels)) | Hiding them | Hiding them changes gameplay. Rejected in review |

### 5.4 Component alternatives

One "Volume" component with a type dropdown was considered and rejected. Fog, sky and clouds share almost no fields, and only fog has a shape.

---

## 6. Architecture and data flow

```mermaid
flowchart TD
    subgraph Authoring
        C[Scene components: Fog, Fog Volume, lights, emitters]
        M[Volume materials]
        L[Lua and prefabs]
    end
    subgraph Shared["Renderer-independent"]
        RS[RenderScene: fog, volume and light records]
        Q[Quality settings]
        D[CPU density query]
    end
    subgraph Standard["Standard Fidelity and Performance"]
        VF[VolumetricFog]
        SF[Surface and sky shaders]
        PR[GPU timers and debug views]
    end
    SP[Spectra, future]
    G[Gameplay and AI]

    C --> RS
    L --> C
    M --> RS
    RS --> VF
    Q --> VF
    VF --> SF
    RS --> SF
    VF --> PR
    RS -. same records .-> SP
    C --> D --> G
```

```mermaid
flowchart LR
    H0[(History from last frame)] --> I
    SM[(Cascades and local atlas)] --> I
    LU[(Lighting block and light tiles)] --> I
    FV[(Fog and volume buffer)] --> I
    N[(Noise texture)] --> I
    I[Inject and light] --> H1[(Current volume)]
    H1 --> A[Integrate] --> R[(Integrated volume)]
    R --> MP[Main pass: surfaces, particles, sky]
    H1 -. swapped next frame .-> H0
```

**Shared and renderer-specific information**

| Shared (scene, files, all renderers) | Renderer-specific (settings, code) |
|---|---|
| Medium: extinction, albedo, emission, anisotropy | Grid size, slice count, sample counts |
| Shape, falloff, noise description, mode, priority | How shapes are culled and evaluated |
| Light scattering intensity | Which lights are shadowed in fog |
| Wind, time | History weight, jitter, rejection |
| Authored fog distance | Actual froxel range (clamped by quality) |

A future path tracer needs exactly the left column: a point-wise medium with bounds. It needs a maximum extinction per volume as well, which can be derived from the shared data. Nothing is added for it now.

---

## 7. Render pass ordering

| # | Pass | Status | Milestone |
|---|---|---|---|
| 1 | ID picking | Existing | |
| 2 | Sun cascades. With a ray traced sun, the small fog-only map if V2 chooses it | Existing, size and condition changed | V2 |
| 3 | Probe scene | Existing | |
| 4 | Local shadow atlas. Small tiles for ray traced lights under the same rule | Existing, condition changed | V2 |
| 5 | Probe GI | Existing | |
| 6 | Atmosphere tables | New | V5 |
| 7 | Cloud shadow map | New | V6 |
| 8 | Particle and graph media injection | New | V3.3, V4 |
| 9 | **Volumetric inject and light** | New | V2 |
| 10 | **Volumetric integrate** | New | V2 |
| 11 | Main pass: sky, opaque, transparent | Existing, shader extended | V1 |
| 12 | Cloud trace and reconstruct. Placement relative to transparents is decided in V6 | New | V6 |
| 13 | Temporal resolve or FSR, depth of field and motion blur (after I0), then bloom and tone map | Existing on the two branches | |
| 14 | Overlays, UI | Existing | |

**Synchronization for V2**

| Edge | Barrier |
|---|---|
| Shadow maps → inject | Extend the render pass dependency to the compute stage |
| Previous frame's volume → inject | Shader write to shader read. Both frames in flight use one queue, so submission order plus a barrier suffices |
| Inject → integrate | Compute write to compute read |
| Integrate → main pass | Compute write to fragment read |

Volumes stay in the general layout, which avoids transitions. History is swapped only when a frame was recorded and submitted, so a failed swapchain acquire cannot corrupt it.

---

## 8. GPU resources and memory

Calculated, not measured. RGBA16F is 8 bytes per froxel. MB means 10⁶ bytes. Widths are for 16:9.

### 8.1 Froxel volumes

| Grid | Froxels | One volume | Current + history + integrated (V2) | With one media volume (V3.3, V4) | With emission and phase volume too |
|---|---|---|---|---|---|
| 128×72×48 (Performance option) | 442,368 | 3.5 MB | 10.6 MB | 14.2 MB | 17.7 MB |
| 160×90×64 (Medium) | 921,600 | 7.4 MB | 22.1 MB | 29.5 MB | 36.9 MB |
| 160×90×128 | 1,843,200 | 14.7 MB | 44.2 MB | 59.0 MB | 73.7 MB |
| 240×135×96 (High) | 3,110,400 | 24.9 MB | 74.6 MB | 99.5 MB | 124.4 MB |
| 240×135×128 (Ultra) | 4,147,200 | 33.2 MB | 99.5 MB | 132.7 MB | 165.9 MB |
| 320×180×128 (Custom only) | 7,372,800 | 59.0 MB | 176.9 MB | 235.9 MB | 294.9 MB |

- No per-frame-in-flight copies are needed, because the volumes are only touched on the GPU timeline.
- R11G11B10F plus a separate R16F would save a quarter of each volume. It needs an optional device feature and loses precision in dark fog. Not planned unless memory becomes a problem.
- Turning history off (a debugging option) saves one volume.

### 8.2 Other resources

| Resource | Format and size | Memory | Milestone |
|---|---|---|---|
| Placeholder 3D texture and uniform block | 1×1×1 | Under 1 KB plus allocation granularity | V1 |
| Volume records, 64 per frame | About 160 bytes each | About 10 KB per frame | V3 |
| Tiling noise | 64³ RGBA8, or 128³ R8 | 1.0 or 2.1 MB | V3 |
| Smoke grid | 32³ R8 each | 33 KB each | V4 |
| Atmosphere tables | See [4.5](#45-atmosphere-v5), RGBA16F | About 0.6 MB | V5 |
| Sky capture for ambient and reflections | 256² cube with mips, RGBA16F | About 4.2 MB | V5 |
| Cloud base noise | 128³ RGBA8 with mips | About 9.6 MB | V6 |
| Cloud detail noise | 32³ RGBA8 with mips | About 0.15 MB | V6 |
| Weather map | 512² RGBA8 | 1.0 MB | V6 |
| Cloud shadow map | 512² RGBA16F | 2.1 MB | V6 |
| Cloud trace, quarter resolution at 1440p | 640×360 RGBA16F and R16F depth | 2.3 MB | V6 |
| Cloud history, two at half resolution | 1280×720 RGBA16F and R16F depth | 18.4 MB | V6 |

**Shadow maps** for fog under a ray traced sun are covered in [4.9](#49-sun-shadows-for-fog). Any time they take is reported as fog cost.

### 8.3 Ultra allocation review

The first version proposed 320×180×128 for Ultra, 176.9 MB. **That is withdrawn as a default.** What it consisted of:

| Part | Copies | Memory |
|---|---|---|
| Current lit volume | 1 | 59.0 MB |
| History | 1, swapped with the current one | 59.0 MB |
| Integrated volume | 1 | 59.0 MB |
| Frames in flight | None. Only the GPU touches the volumes, in order, on one queue | 0 |
| Per-frame buffers (constants, volume records) | One per swapchain image | Under 0.1 MB |
| Transient resources | None in V2. Media volumes in V3.3 and V4 are extra ([8.1](#81-froxel-volumes)) | 0 |
| Resize and quality changes | Old volumes are freed before new ones are made, with the device idle | No double peak |
| Editor viewport and Play window | One renderer draws both, so one set | 0 |
| Extra camera views (Foundations, up to 4) | Analytic fog only. A full set for each would add 707.8 MB | 0 |

**Ways to reduce it**

| Change | Ultra memory | Cost to quality |
|---|---|---|
| As first proposed | 176.9 MB | |
| 240×135×128 | 99.5 MB | Coarser across the screen, same depth detail |
| 320×180×96 | 132.7 MB | More leaking through walls |
| Light in R11G11B10F, extinction in a separate R16F without history | 25% less at any size (18 instead of 24 bytes per froxel) | Banding in dark fog must be checked. Needs optional format support |
| No history | One third less | Not acceptable. Flicker returns |

**Decision:** Ultra starts at **240×135×128, 99.5 MB**, or 74.6 MB if the smaller formats pass a banding test in V2. 320×180 stays selectable in Custom and becomes the default only if V2 captures show a visible benefit. After I0, a temporal resolve allows the lookup itself to be jittered, which should hide a coarser grid.

---

## 9. Renderer compatibility

| Feature | Standard Fidelity | Standard Performance | Spectra (future, not built) |
|---|---|---|---|
| Analytic height fog | Yes | Yes | From the same record |
| Froxel lighting | Medium and up | Off by default. Small grid available as a setting | Not used |
| Sun shafts | Shadowed | With the optional grid | Traced |
| Local lights in fog | Shadowed where a tile exists | With the optional grid, unshadowed | Traced |
| Local fog volumes | Yes | Yes, simplified ([4.10](#410-local-volumes-without-froxels)) or on a small grid, by measurement | Same shapes |
| Volume materials, parameters | Yes | Yes. Noise is averaged without the grid | Same parameters |
| Volume materials, graph | Yes | On the grid. Otherwise the material's average parameters | Would need its own compiler backend |
| Smoke | Froxel injection and sprites | Sprites, plus the smoke's bounds as analytic volumes | Same density |
| Atmosphere | All tables | All tables, sky view at reduced size | Same parameters |
| Clouds | Half or quarter resolution | Quarter resolution at Ultra, otherwise a flat layer | Same weather data |
| Gameplay density query | Identical | Identical | Identical |

Content never names a renderer. When a renderer cannot draw something, it says so once in the log and in the inspector, through the existing compatibility reporting style.

---

## 10. Quality profiles

New rows in the quality settings table. They stay separate from renderer selection.

| Setting | Meaning |
|---|---|
| `volumetricFog` | Froxel grid level: analytic only, 72 rows, 90, 135 (96 slices), 135 (128 slices) or 180. The light budget follows from it |
| `volumetricShadows` | Whether local lights are shadowed in fog. The sun always is when the grid is on |
| `clouds` (V6) | 0 flat, 1 quarter resolution, 2 half resolution |

One grid setting instead of separate width, height, slices and sample counts keeps the options page usable. The current setting kinds (toggle, count, power of two, scale) do not fit a list of heights, so the stored value is a level from 0 to 5 with the `Count` kind.

| Profile | Fidelity: fog | Fidelity: local shadows in fog | Fidelity: clouds (V6) | Performance: fog | Performance: clouds (V6) |
|---|---|---|---|---|---|
| Low | Analytic | No | Flat | Analytic | Flat |
| Medium | 160×90×64 | No | Flat or quarter, decided in V6 | Analytic | Flat |
| High | 240×135×96 | Yes | Quarter | Analytic | Flat |
| Ultra | 240×135×128 | Yes | Half | 128×72×48 | Quarter |

These are starting values. V2 sets the final ones from measurements. New settings are absent from old project files, so those projects take the profile default. That changes nothing visually, because fog appears only when a scene has a fog component.

---

## 11. Components and volume materials

### 11.1 Components

| Brief | Recommendation | Why |
|---|---|---|
| VolumetricFogComponent | **`FogComponent`** ("Fog"), V1 | Named for what it is, not how it is drawn. Performance draws it analytically |
| LocalVolumeComponent | **`FogVolumeComponent`** ("Fog Volume"), V3 | As proposed, with a clearer name |
| SkyAtmosphereComponent | **`SkyAtmosphereComponent`**, V5 | As proposed |
| VolumetricCloudComponent | **`CloudLayerComponent`**, V6 | It is a layer. Local clouds may come later |
| VolumeEmitterComponent | **Not added.** `ParticleEmitterComponent` gains a "Volumetric" section, V4 | It would duplicate emission, lifetime, size and materials |
| WindComponent | **Deferred.** Fog has a wind vector in V3. A shared wind source arrives with clouds in V6 | Nothing else in the engine reads wind yet |

Existing components change as follows:

- `LightComponent`: `volumetricIntensity` (default 1) in V2. No effect without fog. Setting 0 is the escape hatch for flickering or fast lights.
- `EnvironmentComponent`: nothing in V1 to V4.

**Fog fields**

| Simple mode | Advanced mode |
|---|---|
| Enabled | Base height |
| Colour (scattering albedo) | Height falloff |
| Visibility, in metres | Anisotropy |
| Ground hugging (falloff preset) | Sun and ambient contribution |
| Light shafts on or off | Emission colour and strength |
| | Froxel distance, start distance |
| | Sky amount, maximum opacity |
| | Wind and noise (V3) |

Density is authored as **visibility distance**, following HDRP [R6]. "You can see about 80 m" is meaningful to an artist; an extinction coefficient is not. Internally `extinction = 1 / distance`, the distance at which 63% is lost.

Only one Fog is active: the first enabled one, as with Environment. The inspector warns when others exist. Blending between several is part of V7.

**Fog Volume fields:** shape (box, sphere, ellipsoid, cylinder), size, edge softness, visibility, colour, anisotropy, emission, noise amount, scale and speed, vertical falloff, mode, priority, distance fade, optional material. The volume follows the entity's full world transform, including rotation and parents. Its bounds are the size multiplied by the entity's scale, so the existing scale gizmo works. Cones and meshes are left out; spot lights already draw beams.

### 11.2 Where each property lives

| Property | Material | Component | Emitter | Global |
|---|---|---|---|---|
| Density | Base value | Multiplier | Per particle, over life | Fog |
| Albedo | Yes | Tint | Colour over life | Fog |
| Scattering, absorption | Derived from density and albedo | | | |
| Extinction | Derived | | | |
| Emission | Yes | Multiplier | Over life | Fog |
| Anisotropy | Yes | No | No | Fog |
| Noise and detail erosion | Pattern | Scale offset, speed | Strength | Shared texture |
| Velocity | No | No | Moves particles | Wind |
| Temperature | No, future with simulation | | | |
| Density mask texture | Yes (3D texture, V3.3) | | | |
| Shape and edges | No | Yes | Sphere | |

Scattering and absorption are derived so artists cannot author a medium that creates energy. Albedo is clamped to 0–1.

### 11.3 Volume materials

**Step 1 (V3.1): no material.** Component fields only. This covers most fog.

**Step 2 (V3.2): parameter materials.** A `domain` field on the existing universal material, `surface` when absent, `volume` otherwise. Same files, same material store and same assignment UI. The record carries density, albedo, emission, anisotropy and noise parameters in a separate `UniversalVolume` structure, so surface code is untouched. Edits update a buffer; nothing compiles.

*Room for graphs later.* `domain`, a schema version and the parameter block are stored from the first release. A graph is an optional addition to the same file: the parameters become its inputs and its fallback. A V3.2 material can therefore gain a graph without being recreated, and scenes that reference it do not change. V3.2 tests this with a file that carries an unknown graph section. It must load, draw from its parameters, and be saved without losing that section.

**Step 3 (V3.3, separately approved): graph materials.** A Volume output in the material graph, plus noise, 3D texture and volume-position operations.

| Concern | Design |
|---|---|
| Portability | Graph operations stay renderer-independent. The Standard compiler emits a compute function `evaluateVolume` |
| Permutations | One pipeline per graph, dispatched over the froxels its bounds cover. Instances of a graph share it |
| Compilation | At save, load or cook, through the existing background preparation. Never at first use |
| Persistence | Parameters use the existing parameter blocks in the material registry |
| 3D textures | New import type. Slices in a 2D image first. BC4 for single-channel masks. No streaming in the first version |
| Surface-only nodes | Rejected with an error in a Volume graph, as the graph validator does today |

Step 3 makes media arrive before lighting, so it introduces the media volume in [8.1](#81-froxel-volumes). Steps 1 and 2 do not pay for it.

---

## 12. Editor and artist workflows

**Common behaviour.** Add from the Create menu or Add Component. Everything is undoable, multi-selectable, saved in scenes and prefabs, and changes live in the viewport. Selected volumes show their shape and an inner outline where the soft edge begins. A View option hides fog. The inspector reuses the established simple and advanced grouping.

**Presets** are ordinary JSON files that set component fields: Morning Mist, Dust, Steam, Smog, Underwater. No new asset system.

| Workflow | How it is done | Available after |
|---|---|---|
| 1. Foggy forest at sunrise | Add Fog, choose Morning Mist. Lower the sun and warm its colour. Tree shadows cut shafts. Add a low, wide Fog Volume with noise for ground mist | V3. The sky itself reddens after V5 |
| 2. Dusty building | Add Fog with long visibility. Sun through windows gives shafts. Add a Fog Volume with Dust per room | V3. Quality depends on froxel depth, see leaking |
| 3. Sci-fi corridor | Fog Volumes for haze. Spot lights with volumetric intensity. Steam from particle emitters with Volumetric on | Haze and lights V3, steam V4 |
| 4. Smoke grenade | Script spawns a smoke prefab. The grid expands around walls. AI calls the density query | V4 |
| 5. Outdoor weather | Sky Atmosphere, Cloud Layer, Fog, and a weather preset that blends them | V7 |
| 6. Cinematic | Fog, light and cloud fields keyed in the Sequencer. Lua also works | V3 for fog, after I0. Fields are registered as animatable properties |

**Scripting.** A small `Fog` table in Lua: read and set the main fields on an entity, and `Fog.opticalDepth(a, b)` from V4. Materials cannot be changed from scripts today, and this plan does not alter that.

**Automation.** Every component appears in component metadata so tools and tests can create scenes.

**Debug views** ([16.4](#164-diagnostics)) are in the viewport's existing view-mode menu.

---

## 13. Performance strategy

### 13.1 Techniques

| Technique | Decision |
|---|---|
| Reduced resolution | Inherent in froxels |
| Temporal accumulation, jitter | V2 |
| Blue noise | Per-froxel offset from a small texture generated in-house |
| Light culling | Reuse the world-space light grid, V2 |
| Volume culling | CPU frustum and distance test, then the same tile scheme with a depth range, V3 |
| Early termination in integration | No. The pass is a cheap linear scan |
| Skipping empty froxels | Lighting is skipped where extinction is zero, V3. Matters when only local volumes exist |
| Cached shadow downsampling | Only if V2 shows shadow fetches dominating. Wronski needed it [R1] |
| Reduced precision, async compute, transient aliasing | Not without a measurement |
| Dynamic resolution | Exists. Froxels do not depend on it ([2.9](#29-after-the-consolidation)) |
| No per-frame allocation or waiting | Required. Fixed buffers per frame in flight |
| Memory released when unused | On scene change, as today. Not on every toggle, which would stall |

`vkDeviceWaitIdle` on target changes is acceptable at scene load and settings changes. It is not acceptable when a script enables fog mid-game. Rule: if a loaded scene *contains* a fog component, enabled or not, its volumes are allocated at load.

### 13.2 The proposed budgets

Targets from the brief: 0.5, 1.5, 3.0 and 5.0 ms combined, at native 1440p on an RTX 4070-class card.

Published figures give a rough sense of scale. Sky tables are under 0.2 ms on a GTX 1080, and 0.31 ms in total at 720p [R7]. Froxel fog cost 3 ms on a GTX 970 at Unreal's Epic setting [R3]. Good clouds cost 2 to 4 ms on current consoles at 540p [R9, R10]. An RTX 4070 is faster than all of these, by factors this plan has not measured.

| Profile | Target | Assessment |
|---|---|---|
| Low | 0.5 ms | Realistic. Analytic fog, sky tables, flat clouds. The per-fragment work must be cheap |
| Medium | 1.5 ms | Realistic for fog and sky. **Not with volumetric clouds.** Recommend 1.5 ms without, 2.5 ms with |
| High | 3.0 ms | Plausible but tight with everything on. Clouds alone may take half |
| Ultra | 5.0 ms | Plausible. Reserve it for the combined worst case |

**Two problems with these targets:**

1. **They cannot be verified today.** Only an RTX 4090 is available. Scaling its results down is guesswork, so no result will be described as meeting a 4070 target until one is measured.
2. **"Combined" hides who overspent.** Each feature needs its own limit.

**No ratio between the cards is assumed.** The first version derived its gates from "a 4070 is about half a 4090". That is withdrawn. The ratio differs per pass, because compute, memory bandwidth and shadow rasterization scale differently.

**Recommended gates**, on the RTX 4090 at 2560×1440 with clocks logged. **They are engineering limits for the 4090 alone and say nothing about a 4070.** They are estimates until V2 has data:

| Feature | Medium | High | Ultra |
|---|---|---|---|
| Fog compute, no local lights | 0.3 ms | 0.6 ms | 1.0 ms |
| Fog compute, full local lights | 0.4 ms | 0.9 ms | 1.6 ms |
| Applying fog in the main pass (measured as a difference) | 0.15 ms | 0.15 ms | 0.15 ms |
| Sky | 0.15 ms | 0.15 ms | 0.2 ms |
| Clouds and cloud shadows | Flat, or 0.4 ms | 0.7 ms | 1.2 ms |
| Sum, worst case | 0.7 to 1.1 ms | 1.9 ms | 3.15 ms |

Whether the brief's targets are met stays unknown until a 4070-class card is measured. Any figure for other hardware in later reports is labelled as an estimate. If a gate is missed, the profiles in [10](#10-quality-profiles) are reduced.

**Fog off:** GPU time within the noise of interleaved runs, no fog memory beyond the placeholder, identical captures.

**CPU:** under 0.05 ms for one fog and 64 volumes on the development machine, and no allocation per frame.

### 13.3 Other hardware

- **AMD and Intel:** this branch was never tested on them. Foundations records FSR checks on an AMD integrated GPU, and `HEPHAESTUS_GPU` there selects a device for testing. Froxel compute is conventional, but large 3D storage images should be checked early. Validate at V2, not V8.
- **Integrated GPUs:** analytic only. The target is Low.
- **Limits:** a compute pass that reads textures through set 0's layout has the same texture limits as the surface shader, so froxel passes get a small set of their own. The maximum 3D image size, workgroup limits and RGBA16F storage support are checked at startup. Failure falls back to analytic fog with a log message.

---

## 14. Correctness and temporal stability

### 14.1 Correctness by case

| Case | Design |
|---|---|
| Transparent surfaces, particles | Fogged at their own depth in the shader ([4.3](#43-applying-fog)) |
| Double application | One function, one call site per shader. A test scene with constant fog checks the result against the analytic value |
| Sky and geometry boundary | Both use the same functions. A distant wall and the sky behind it must converge |
| Indoor leaking | Three causes, three answers. *Shadow strength:* fog ignores the 0.7 default. *Froxel size across walls:* more slices, jittered lookups, and Replace volumes. *Cascade limits:* documented |
| Lights through walls | A light that asks for shadows but got no tile does not scatter. A light with shadows switched off does. The log says when the first happens |
| Hard light edges | A smooth window to zero at the light's range, in fog only. Surfaces are unchanged |
| Overlapping volumes | [4.4](#44-combining-media) |
| Fast lights, muzzle flashes, moving smoke | [14.2](#142-history-and-rejection) |
| Camera cut, teleport | The engine's one cut decision ([2.6](#26-systems-on-this-branch-on-foundations-and-on-neither)), extended with a rotation threshold. History discarded |
| Field of view changes | Handled by reprojection. Scope zooms beyond a threshold count as a cut |
| Resize, render scale | Grid depends on aspect only. A change of width recreates volumes and drops history |
| Renderer change | Needs a restart today. No history survives |
| Quality change | Volumes recreated through the existing target path |
| HDR, exposure, bloom, tone mapping | Fog is scene-linear and lands before all of them. Bright shafts bloom, which is intended |
| Editor overlays, gizmos, picking, runtime UI | Not fogged. Unchanged |
| Several cameras | The main view has froxels and history. Extra views use analytic fog and volumes. Scopes that replace the view count as a cut |
| Orthographic views | No fog |
| Scene change, Play start and stop | History dropped. Fog time restarts |
| Pause | Fog time stops, history stays valid |
| Large worlds | Noise uses positions wrapped to its tile on the CPU in double precision, sent as an offset from the camera. World positions elsewhere keep the engine's existing limits |
| Resource lifetime | Released with the device idle, like existing targets |
| Not a number, infinity | Clamped before writing history. One bad froxel would otherwise persist |

### 14.2 History and rejection

**Basis.** Each froxel centre is projected with the previous frame's camera and grid. Inside the old frustum, history is sampled with trilinear filtering and blended with about 5% to 10% of the current frame. Outside, the current value is used.

This handles camera motion over static scenes. It does not handle lighting or density that changes, which the Frostbite, Unreal and HDRP sources all report as a problem [R2, R3, R5].

**Disturbance list.** The CPU already knows what changed. Each frame it compares lights and volumes with the previous frame by entity id. Anything that appeared, vanished, moved, or changed intensity beyond a threshold contributes bounding spheres: the old position and the new. Froxels inside a sphere lower their history weight, to zero for large changes. Up to 32 spheres; beyond that the largest are merged.

| Event | Result |
|---|---|
| Muzzle flash | Appears at full strength on its frame, and is gone on the next |
| Moving flashlight | Its old and new cones refresh. The rest of the scene keeps its history |
| Moving smoke | Its bounds refresh faster than the background |
| Moving sun | A small rotation lowers the global weight slightly. A jump resets |
| Moving occluder in a static beam | **Not caught.** Shadows lag by several frames. Accepted for V2, measured, and listed as a risk |

**Noise after rejection.** A froxel without history shows one raw sample. Rejected froxels average their neighbours in the same slice. That blurs a little where things change, which is less visible than noise or trails.

**Ordering of jitter.** The offset changes each frame from a low-discrepancy sequence, plus a fixed per-column blue-noise offset. Lookup in the main pass is jittered only when a temporal resolve that uses jitter runs afterwards. On Foundations that is Play and games with temporal anti-aliasing or temporal upscaling. It is never jittered with FSR 1 or in the editor view. Froxel history and image history can both lag, so V2 tests ghosting with each alone and both together.

**Freeze for tests.** Captures must be repeatable. Automation can fix the jitter sequence and fog time, and wait for convergence. The existing profile tool already has warm-up frames.

---

## 15. Milestones

Changes from the brief: V1 delivers visible fog, V3 has three parts, wind moves to V6, and V8 is reduced. V4 and V5 do not depend on each other and can be swapped. **I recommend V4 first** only because the first-phase workflows lean on interiors. If outdoor scenes matter more, take V5 first.

```mermaid
flowchart LR
    PL[Parented lights] --> V2
    I0[I0 integration] --> V0 --> V1 --> V2 --> V31[V3.1 volumes] --> V32[V3.2 parameter materials]
    V32 --> V33[V3.3 graph materials]
    V31 --> V4[V4 smoke]
    V1 --> V5[V5 atmosphere] --> V6[V6 clouds and wind] --> V7[V7 weather]
    V4 --> V8[V8 production check]
    V7 --> V8
    V33 --> V8
```

**Gates common to every milestone**

- Existing scenes produce identical captures in both renderers, or each difference is explained and approved.
- All existing tests pass. New logic has tests.
- Vulkan validation layers report nothing in editor, Play, resize and scene change.
- Interleaved A/B measurement against the previous milestone's snapshot, reporting median, p95, p99 and maximum.
- Zero pipelines created at draw time and zero per-frame allocations.
- Editor, packaged Development and packaged Release are each checked and reported separately.
- A report in this directory, a user guide update and a changelog entry where users see a change.

### I0: branch integration

**Done as milestones C0 to C9 of the [consolidation plan](RENDERER_CONSOLIDATION_PLAN.md).** The table below is the original outline.

| | |
|---|---|
| **Scope** | `feature/universal-rendering` and `feature/rendering-foundations` become one branch. No volumetrics |
| **Depends on** | The choice in [2.0](#20-repository-state-and-correction), and confirmation that 158129b is the latest Foundations work |
| **Tasks** | Design note on the renderer's input and the quality systems. Then a new branch in its own worktree, with both originals untouched. Merge by subsystem. Bring both test suites and Foundations' regression images across |
| **Accept** | Tests from both branches pass, or a removal is approved. Temporal, FSR and Sequencer features work, and each Standard renderer states which it supports. Captures match the parent branch wherever only one branch changed the picture. Frame time at native resolution is no worse than Universal's |
| **Risks** | The largest single risk in this plan. A wrong merge of `EngineFrameRenderer.cpp` can build and still lose behaviour |

### V0: baselines and validation scenes

| | |
|---|---|
| **Scope** | Benchmark scenes, moving-camera capture, baseline numbers. No engine behaviour change |
| **Depends on** | I0, which is done, and its acceptance |
| **Likely files** | `tools/rendering_baseline.py`, `engine/Automation/ViewportAutomation.cpp` if the camera path must run in-process |
| **Decisions** | Snapshot of the accepted consolidation as the comparison build. Camera path stepped per frame, not per second, so captures repeat |
| **Tasks** | Generate the ten scenes in [16.2](#162-benchmark-scenes), with fog-ready lighting and geometry and a scripted camera path, captured with the game's `--capture` ([2.9](#29-after-the-consolidation)). Record both renderers at all profiles, 2560×1440 native. Record shadow pass costs with a ray traced and a shadow-mapped sun |
| **Surface cost scenes** | One view each for opaque, alpha-tested, transparent, particles and extreme overdraw, sized so the main pass dominates |
| **Cost and memory** | None in the engine |
| **Accept** | Two runs of each scene agree within normal noise. A moving capture repeats exactly |
| **Risks** | Automation overhead distorts timing. Then the path runs inside the engine |

### V1: shared fog foundations and analytic height fog

| | |
|---|---|
| **Scope** | `FogComponent`, its render record, `fog_common.glsl`, analytic height fog on surfaces, transparents and sky in both renderers |
| **Depends on** | V0 |
| **Likely files** | Every touch point in [2.5](#25-particles-authoring-profiling-and-validation) for one component. `RenderScene.{h,cpp}`, `triangle.frag`, `skybox.frag`, `VulkanPipeline.cpp`, `EngineFrameRenderer.cpp`, `CMakeLists.txt`, a new `FogInspector`, a new `fog_common.glsl` |
| **Decisions** | Binding numbers. Uniform branch or specialization constant, by measurement. Component and field names (D1) |
| **Tasks** | Fog bindings for the sky pipeline, which has its own descriptor set. Component, serializer, **prefab support**, metadata, inspector, undo, Lua. Fog record and verification. Height fog integral, stable when the view ray is level. Sun and sky in-scatter terms. Additive, unlit and orthographic rules. View option |
| **Surface cost test** | The five V0 surface scenes in three states: a build without fog code, fog code with fog off, fog on. Both renderers, 2560×1440 native, interleaved. GPU time of the main pass. A test-only switch adds one 3D texture fetch, because analytic fog alone would not show V2's cost |
| **Keep or change** | Keep the surface shader if fog off is within noise, and fog on adds at most 0.15 ms in ordinary scenes and 0.5 ms in extreme overdraw. Otherwise build the full-screen pass for opaque surfaces and measure again. Limits are for the RTX 4090 |
| **Expected cost** | A few instructions per fragment. To be measured |
| **Memory** | Placeholder only |
| **Tests** | Height integral against numerical integration, including level rays, cameras inside and above fog, and long distances. Round trip through scene, prefab and override. Sequencer keys on fog fields (after I0). Old scenes load without the component. Record comparison |
| **Visual** | Constant fog matches the formula. Wall and sky converge. Each of these is checked against a value computed on the CPU: sky, additive particles, a stack of transparent layers, an emissive surface (dimmed by transmittance, then bloom), and an object behind glass in fog |
| **Benchmarks** | Scenes 1 and 2, and the existing suite with fog off |
| **Accept** | Common gates. Same scene looks alike in both renderers. Fog off is within noise |
| **Risks** | Surface shader change alters pixels through compiler reordering. All graph programs recompile once |

### V2: froxel fog and volumetric lighting

Two parts. V2.1 is reviewed before V2.2 starts.

| | |
|---|---|
| **Scope** | V2.1: volumes, both dispatches, shadowed sun, ambient, no history. V2.2: point and spot lights, history, rejection, debug views, quality settings |
| **Depends on** | V1 reviewed, the parented light fix, and the prerequisites in [2.9](#29-after-the-consolidation) |
| **Likely files** | New `VolumetricFog.{h,cpp}`, two compute shaders, `shadow_common.glsl`. Changes to `triangle.frag` (functions move), `EngineFrameRenderer` (targets, pass conditions, calls), `GraphicsSettings`, `RenderProfiling`, `RendererDiagnostics`, `LightComponent` and its editors, `RuntimeLocator`, `CMakeLists.txt` |
| **Decisions** | Final grid sizes. Small sun map or shadow rays under a ray traced sun. Whether probe light is affordable |
| **Tasks** | 3D images with format and limit checks. Shadow lookup without normals. Compute stage in shadow dependencies. Light grid lookup in an include. Fog-only sun map and shadow rays, both measured ([4.9](#49-sun-shadows-for-fog)). Light windowing. Disturbance list. GPU timers and counters. Allocation at load |
| **Expected cost** | Gates in [13.2](#132-the-proposed-budgets), plus shadow maps when the sun is ray traced |
| **Memory** | 22.1, 74.6 and 99.5 MB by profile. Zero without a fog component |
| **Tests** | Slice mapping there and back. Reprojection of a still camera returns the same froxel. Integration of a constant medium equals Beer-Lambert for any slice count. Disturbance list for each event in [14.2](#142-history-and-rejection). Settings and fallback |
| **Visual** | Sealed room stays dark. Shafts through windows. Muzzle flash on consecutive frames. Camera cut. Fast pan. Pause |
| **Benchmarks** | Scenes 1 to 4, 7 and 10 |
| **Accept** | Common gates. Budget gates or an agreed change. No light in the sealed room above an agreed threshold. No trail one frame after a flash. **One AMD or Intel run**, or an explicit waiver |
| **Risks** | Leaking and ghosting, see [17](#17-risks-and-unresolved-decisions) |

### V3: local volumes and volume materials

| | |
|---|---|
| **Scope** | V3.1: `FogVolumeComponent`, shapes, softness, noise, modes, culling. V3.2: parameter materials. V3.3: graph materials and 3D textures, with separate approval |
| **Depends on** | V2 |
| **Likely files** | V3.1: component touch points, `RenderScene`, `VolumetricFog`, inject shader, viewport drawing. V3.2: `UniversalMaterial`, material store, cooking, material editor (domain choice). V3.3: `MaterialGraphIR`, the Standard compiler, `VulkanTexture`, importer, packager |
| **Decisions** | Volume limit (start at 64 visible). Analytic fallback or small grid as Performance's default, by benchmark. Approval of V3.3 |
| **Tasks** | Shapes in local space from the inverse world matrix. Sorting by priority. CPU culling and tile masks. Noise generated at startup. Handles and outlines. Presets. Lua. Analytic fallback ([4.10](#410-local-volumes-without-froxels)) and its benchmark |
| **Expected cost** | Proportional to covered froxels times overlapping volumes. Target: 16 typical volumes add at most 0.2 ms at High on the 4090 |
| **Memory** | About 1 to 2 MB of noise. V3.3 adds one or two volumes |
| **Tests** | Shape distance functions, rotated and scaled. Order independence of Add. Replace by priority. Culling never drops a visible volume. Material without a domain loads as surface. Cooked output identical for existing materials. Fallback optical depth against Fidelity's for every shape |
| **Visual** | Overlaps, soft edges, camera inside a volume, moving volume, volume at the froxel limit |
| **Benchmarks** | Scenes 4, 5 and 10 |
| **Accept** | Common gates. Workflows 1 and 2 built in the editor by hand. Workflow 3 without steam. Package opens with the same result |
| **Risks** | V3.3 touches a compiler that every material depends on |

### V4: volumetric particles and smoke

| | |
|---|---|
| **Scope** | V4.1: particle density injection, soft particles. V4.2: CPU voxel smoke around walls, density query, Lua |
| **Depends on** | V3.1 |
| **Likely files** | `ParticleSimulation`, `RenderScene`, `VolumetricFog`, a splat shader, physics queries, Lua, `ParticleEmitterInspector` |
| **Decisions** | Splat with integer atomics [R2] or evaluate particles as volumes. Volumetric particles bypass the 768 quad limit |
| **Expected cost** | Target 0.4 ms at High on the 4090 for eight smoke clouds. Assumption |
| **Memory** | One or two media volumes, and 33 KB per smoke grid |
| **Tests** | Total density is preserved for particles smaller than a froxel. Same seed gives same grid. Query matches a reference integral. Query works without a renderer |
| **Benchmarks** | Scenes 6, 7 and 9 |
| **Accept** | Common gates. Workflows 3 and 4. A grenade does not leak through a wall. Query result is the same at every quality level |
| **Risks** | Froxels are coarse for small, near smoke. Sprites stay for fine detail |

### V5: sky atmosphere

| | |
|---|---|
| **Scope** | `SkyAtmosphereComponent`, tables, sky, aerial perspective, sun tint, dynamic ambient and reflections, time of day as a sun angle |
| **Depends on** | V1. Benefits from V2 |
| **Likely files** | New `SkyAtmosphere.{h,cpp}`, table shaders, `skybox.frag`, `SkyIrradiance`, `fog_common.glsl`, `EnvironmentComponent` (new background type), probe GI sky input |
| **Decisions** | How often ambient and reflections refresh. Planet scale with 32-bit positions |
| **Expected cost** | 0.15 to 0.2 ms, plus a time-sliced ambient update |
| **Memory** | About 5 MB |
| **Tests** | Transmittance against reference values. No energy gain. HDRI and solid colour scenes unchanged |
| **Accept** | Common gates. Sun swept from noon to night without steps or flashes. Ground to space without artefacts |
| **Risks** | Unitless lights against a physical sky. Ambient lag at sunset |

### V6: clouds and wind

| | |
|---|---|
| **Scope** | `CloudLayerComponent`, noise and weather maps, ray march, reconstruction, cloud shadows on surfaces and fog, shared wind |
| **Depends on** | V5, and I0 for sampled scene depth and the pass split |
| **Likely files** | New `CloudLayer.{h,cpp}`, shaders, `VulkanSwapchain.cpp`, `recordMainPass`, sun shadow lookup |
| **Decisions** | Clouds in Medium. Flat layer for low profiles |
| **Expected cost** | Gates in [13.2](#132-the-proposed-budgets) |
| **Memory** | About 34 MB at 1440p |
| **Tests** | Weather map round trip. Reprojection. Transparents in front of and behind clouds |
| **Benchmarks** | Scenes 8 and 9 |
| **Accept** | Common gates. No smearing in a fast pan or at terrain edges. Correct below and above the layer |
| **Risks** | The largest art and tuning effort in the plan. The pass split affects bloom and tile-based GPUs |

### V7: weather and environments

Named environment states that hold fog, sky, cloud, wind and light values, with blending over time and by region. Blending happens on the CPU over existing components; there is no rendering work. Indoor and outdoor transitions use the regions. Accept: workflow 5, and a state change without a visible step. Depends on V6. Rain and snow particles, wetness and foliage wind are separate initiatives.

### V8: production check

Combined worst case across every profile. A soak test with scene changes for memory growth. The hardware matrix. Documentation and an example project. No feature work. If a problem that belongs to an earlier milestone appears here, that milestone's gates were too weak.

---

## 16. Testing and acceptance

### 16.1 Kinds of evidence

| Kind | Used for | Limits |
|---|---|---|
| Unit tests, no GPU | Maths, sorting, culling, history rules, serialization | Do not show that shaders agree. Constants shared between C++ and GLSL get a check |
| Capture comparison | Fog off is identical. Fog on is stable between builds | Needs frozen time and jitter |
| Analytic comparison | Constant media against Beer-Lambert | Simple scenes only |
| Motion sequences | Ghosting and flicker, frame by frame | Judged by eye. A per-frame difference metric supports it |
| Profiling | Every cost claim | RTX 4090 only until other hardware exists |

### 16.2 Benchmark scenes

| # | Scene | Checks |
|---|---|---|
| 1 | Empty, no fog | Zero cost when off |
| 2 | Large environment, global fog | Analytic cost, horizon |
| 3 | Dense forest, shadowed sun | Shafts, overdraw cost of applying fog |
| 4 | Interior, eight shadowed spot lights | Local light cost, leaking |
| 5 | Sixty-four overlapping volumes | Culling, ordering |
| 6 | Eight smoke emitters | Injection cost |
| 7 | Moving lights and muzzle flashes | Rejection |
| 8 | Moving cloudscape | Reconstruction |
| 9 | Everything together | Combined budget |
| 10 | 25,000 entities with fog | Interaction with visibility and CPU cost |

Scenes 1 to 5, 7 and 10 are needed for the first phase. V0 creates all of them as geometry and lights; fog content is added by the milestone that introduces it.

### 16.3 Host acceptance

| Host | Every milestone |
|---|---|
| Editor | Live editing, undo, multi-select, scene change, resize, Play and stop, both renderers |
| Packaged Development | Same result as the editor from the same camera. New shaders are present. Automation reads the counters |
| Packaged Release | Starts, renders the same, logs no errors. Checked by capture, not assumed from Development |

### 16.4 Diagnostics

| View or counter | Milestone |
|---|---|
| Views: density or extinction, scattered light, transmittance, one slice of the grid | V2 |
| Views: light count, shadow term, history weight and rejection | V2 |
| Views: volume bounds and overlap count | V3 |
| Views: cloud density, march step heat map | V6 |
| GPU passes: `VolumetricLight`, `VolumetricIntegrate`, later `VolumetricInject`, `Atmosphere`, `Clouds` | With each pass |
| Counters: grid size, froxels, volumes submitted and culled, lights used, lights without shadows, history resets and reasons, memory | V2, V3 |

Views read existing volumes and cost nothing when off. "Forced shadow maps" is reported beside the shadow passes, so their time is attributed to fog.

---

## 17. Risks and unresolved decisions

### 17.1 Risks

| Risk | Likelihood | Effect | Answer |
|---|---|---|---|
| Ghosting from changing light and media | High | Visible | Disturbance list, per-light control, V2 motion tests. Shadows of moving objects stay a known limit |
| Light leaking through thin walls | High | Visible indoors | Shadow strength, slices, Replace volumes. Cannot be fully solved with froxels |
| Applying fog per fragment costs too much with heavy overdraw | Medium | Budget | Measured in V1. Fallback in [4.3](#43-applying-fog) |
| Fog brings back shadow work under a ray traced sun | Certain | Performance | Small fog-only map or shadow rays ([4.9](#49-sun-shadows-for-fog)). Reported as fog cost |
| Changing `triangle.frag` affects every material | Medium | Regression | Capture comparison for all material scenes |
| Integration loses behaviour from either branch | Medium | Regression | I0 has its own acceptance, with both test suites and both sets of images |
| Budgets missed on real mid-range hardware | Unknown | Budget | Obtain a 4070-class and an AMD card. No claim about them until then |
| Clouds need far more tuning than planned | High | Schedule | V6 has its own approval and a bounded feature list |
| Two renderers look different | Medium | Artists' trust | Shared functions, comparison scene in every milestone |
| `EngineFrameRenderer` grows further | High | Maintenance | New classes, calls only |

### 17.2 Decisions

**Decided in review, 2026-12-27**

| # | Decision |
|---|---|
| D1 | Names are `FogComponent` and `FogVolumeComponent` |
| D2 | Fog in the surface shader, provisionally. V1 measures five surface types, on and off. The full-screen alternative stays available |
| D3 | A ray traced sun must be handled without a second full shadow pipeline ([4.9](#49-sun-shadows-for-fog)) |
| D4 | Local volumes are never dropped silently. Analytic fallback in V3, benchmarked against a small grid |
| D5 | Parameter volume materials first, stored so that graphs can be added without recreating assets |
| D6 | Parented lights are fixed as a separate change before V2. Survey in [2.8](#28-parented-lights) |
| D8 | Extrapolated hardware figures are estimates only |
| D10 | Integrate the branches first: option A |
| D11 | The latest Foundations work is 971d813 |
| D12 | `RenderScene` is the renderer's scene. FrameScene's role is proposed in the [consolidation plan](RENDERER_CONSOLIDATION_PLAN.md#6-renderscene-and-framescene) |

**Open**

| # | Question | Recommendation |
|---|---|---|
| D7 | Test hardware: a 4070-class and an AMD card by the end of V2? | Yes |
| D9 | V4 or V5 after the first phase? | V4. Swap if outdoor scenes matter more |

---

## 18. Recommended initial scope

**Included:** V0, V1, V2, V3.1 and V3.2, after I0.

**Delivers:** height fog in both renderers. Shadowed sun shafts and local light beams in Standard Fidelity. Placeable, rotatable, soft fog volumes in both renderers, animated where the grid is on. Reusable volume materials with parameters. Prefabs, Lua, undo and packaging. Workflows 1 and 2 in full, 3 without steam.

**Left out of the first phase, on purpose:** graph volume materials, 3D texture import, smoke, sky, clouds, wind beyond a vector, weather, tracing in fog, async compute, a render graph, and anything for Spectra.

**Order:**

1. Acceptance of the consolidation.
2. V0 and V1 together.
3. Review of V1. Its measurement confirms or changes D2.
4. The parented light fix, then V2.1 and V2.2.
5. V3.1, V3.2, then the decision on V3.3.

---

## 19. Future expansion

Nothing here is prepared for beyond keeping scene data renderer-independent.

| Future item | What the plan already provides | What it would need |
|---|---|---|
| Spectra path traced media | Medium records with bounds and coefficients | Free-flight sampling, a maximum extinction per volume, its own graph backend |
| GPU fluid | The density contract and media volume | Simulation, and a CPU stand-in for gameplay |
| VDB import | Smoke grids and 3D textures | NanoVDB conversion at import, after licence review |
| Voxel clouds | Cloud lighting and reconstruction | Data, streaming, authoring |
| Reflections and GI that see fog | Shared fog functions | Fog in the ray traced and screen-space reflection paths |
| Vector motion for fog in FSR | Fog drawn before the resolve | A reactive mask for fast smoke, if V4 shows smearing |
| Volumetric shadows cast by fog and smoke | None | An extra transmittance map per light [R2] |
| Photometric lights | None | An engine-wide change |
| Multiplayer smoke | Deterministic CPU grids | Networking |

---

## 20. Complexity assessment

Relative sizes compared with work already done in this repository. These are estimates. No calendar is given, because there is no comparable history for this kind of tuning.

| Milestone | Size | Main effort | Confidence |
|---|---|---|---|
| I0 | Very large | Two rendering architectures into one | Low |
| V0 | Small | Scenes, camera path | High |
| V1 | Medium | A full component across about a dozen files | High |
| V2.1 | Large | New resource type, new pass, shadow plumbing | Medium |
| V2.2 | Large | Stability in motion. Open-ended tuning | **Low** |
| V3.1 | Medium to large | Editor work and culling | Medium |
| V3.2 | Medium | Material model and cooking | Medium |
| V3.3 | Large | Graph compiler, 3D import | Low |
| V4 | Large | Smoke that behaves well, physics queries | Low |
| V5 | Large | Dynamic ambient and reflections, not the sky | Medium |
| V6 | Very large | Quality and performance tuning | Low |
| V7 | Medium | Blending and tools | Medium |
| V8 | Medium | Hardware and soak testing | Medium |

**An honest summary.** The froxel algorithm is well documented and small. Three things decide whether the result is production quality: stability in motion, leaking indoors, and artist-facing polish. They take most of the effort in V2 and V3, and the published literature does not fully solve the first two. "Competitive with AAA" is realistic for fog and light shafts after V3. For clouds it means matching teams who refined one system over several games. V6 should be judged against a stated reference and a bounded budget, not that phrase.

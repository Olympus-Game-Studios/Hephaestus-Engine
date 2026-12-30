# Pipeline preparation architecture (A5.1)

Status: implemented in A5.1 (2026-12-24), awaiting review. Applies the [performance charter](HEPHAESTUS_PERFORMANCE_CHARTER.md) rules "no avoidable synchronous work during gameplay" and "no avoidable shader compilation during gameplay" to Standard's graphics pipelines. Measurements are in the [A5.1 report](RENDERING_A5_1_REPORT.md).

## 1. Audit: where Standard creates pipelines

Every graphics and compute pipeline goes through `Hephaestus::CreateGraphicsPipelinesCounted` / `CreateComputePipelinesCounted` (`engine/Gfx/RenderProfiling`) with the persistent `VkPipelineCache` (A4.8). Shader modules now go through `CreateShaderModuleCounted`.

| Pipelines | Created | Recreated | Lazy before A5.1 |
|---|---|---|---|
| Standard surface (opaque, two-sided, alpha test, blend, additive, ray-traced variants), skinned | `VulkanPipeline` init | swapchain recreation (render pass and layout are recreated) | no |
| Directional and local shadow, masked shadow | init | swapchain recreation | no |
| Tone map, bloom, ID / outline (editor), gizmos, light gizmos, skybox, HephaestusUI | init of their owner | swapchain recreation | no |
| Probe GI / probe ray tracer compute | init of their owner | no | no |
| **Material graph programs** (`GraphProgram`: opaque, opaque back-face, alpha blend, additive; ray-traced fragment variant when hardware ray query is available) | **first visible draw** (`materialShaderPipelines`) | swapchain recreation destroys them all (`destroyMaterialShaderPipelines`) | **yes** |

So the only pipelines created during gameplay were graph programs: once per program on its first visible draw, and again for every program after any swapchain recreation (window resize, minimise and restore). The A4.8 graph package built 30 sets in its first frames (23 ms in total); the editor built 44 sets in one frame (35.3 ms) when the camera first turned to the A4.5 graph scene's materials.

What a graph set depends on (its key): the program identity `MaterialProgramKey` = `sourceHash`, `surfaceHash`, `interfaceVersion` (A4.7: parameter values and textures are not part of it), plus the ray-traced variant flag. Vertex layout is the fixed `Vertex`; viewport and scissor are dynamic; render pass and pipeline layout are the renderer's current ones. Nothing else varies per draw, so a set built before the frame is exactly the set the draw would have built.

## 2. Strategy

Prepare at the points where the scene's requirements become known, before recording, instead of at the draw that first needs them. Do not merely move the stall: build in parallel and keep it out of gameplay frames where the host has a load point.

| Point | Who | What is prepared |
|---|---|---|
| Scene load (packaged game) | `GameMain` startup and `reloadSceneAtSafePoint`: after meshes load, synchronize the render scene and call `EngineFrameRenderer::PrepareScene` inside the scene lifecycle stage `renderPrepare` | every record's material assets, compiled programs and graph pipeline sets, before the first frame |
| Scene open (editor) | the first `RenderFrame` after the render scene was rebuilt (`Stats().fullRebuild`) | the whole scene, before that frame records |
| New requirements | every `RenderFrame`, after `beginMaterialFrame`: records whose `contentSync` stamp is newer than the last preparation (spawned, material or mesh changed, shown again) | only those records |
| Hot reload, editor override | `bindMaterialProgram` (reload keeps the old program's "needed" mark), `SetMaterialShaderOverride` | the new program, next frame, before recording |
| Swapchain recreation | `destroyMaterialShaderPipelines` marks every program pending | every needed program, in the next frame's preparation |

`RenderPreparationTracker` (`engine/Render/RenderPreparation`, renderer-independent) decides the scope from the render scene's monotonic content stamp: `None` (nothing changed), `Scene` (another scene, a rebuilt scene, or a stamp that went backwards) or `Incremental` (records stamped since the last collection). A frame with no changes does no preparation work beyond one comparison.

A record marks its programs needed when it would draw with graph pipelines: visible, a mesh, not hidden in game while playing, and at least one rigid mesh part (skinned parts and particles draw with the standard surface shader). Material resolution is exactly the draw path's (`resolveMaterialForSlot`: slot path, mesh default, own component), so preparation never guesses a different material. Neighbouring records with identical flags, mesh, material paths and parts are resolved once.

Pending programs (needed, no pipelines, not failed) are built by `buildProgramPipelines` on worker threads plus the calling thread, sharing an atomic index. `CreateSurfacePipelines` is thread-safe for different outputs (it only reads the shared `VulkanPipeline` state and the pipeline cache, which Vulkan synchronizes internally); a throw inside it becomes a failed build. `HEPHAESTUS_PIPELINE_PREPARE` selects the threads: unset = automatic (half the hardware threads, 1–8), `n` = n threads, `0` = off (the A4.8 behaviour: build at first draw).

Material loading (asset parse, compiled program read) during preparation stays on the calling thread: it touches the material library, registry and caches that are not thread-safe, and measured 17–57 ms on the graph package (the dominant preparation cost; see the report). Parallel material loading is a follow-up, not A5.1.

## 3. Late requirements

A requirement that preparation did not see still draws correctly:

- `materialShaderPipelines` builds the set at draw time, exactly as A4.8 did, and logs it as unexpected: `Built material pipelines at draw time for <material> (program <key>, <pass> pass) in X ms (frame N): not prepared before recording`. It counts in `pipelinesDrawTimeTotal`. Validation expects zero.
- A requirement found by an incremental preparation (spawned record, edited material) is built before the frame that first draws it, counts in `pipelinesLateTotal` (gameplay-time creation, prepared but not at load) and is logged with up to four material names.
- A set that fails to build is logged once (`failed to build its pipelines; drawing it with the standard surface shader`) and drawn with the standard surface, as before.

Rendering is never skipped and a material is never drawn with another material's pipelines.

## 4. Pipeline cache

Unchanged from A4.8: one persistent `VkPipelineCache` per GPU and executable in user data (`engine/Gfx/PipelineCacheFile.h`: 64 MB budget, `HEPHAESTUS_PIPELINE_CACHE_MB`; unused files go after 90 days), validated by `pipelineCacheUUID`, never packaged, `HEPHAESTUS_PIPELINE_CACHE=0` to disable. Parallel creation uses the same cache handle. With Vulkan 1.3 the renderer chains `VkPipelineCreationFeedbackCreateInfo` into each creation and counts application cache hits and misses (`costs.pipelineCacheFeedback`); a hit means the cache supplied the pipeline without compilation. The driver's own shader cache is outside the engine and was warm in every measurement.

## 5. Instrumentation

| Where | What |
|---|---|
| Log | `Prepared N material pipeline sets (scene load / new requirements / swapchain recreation) in X ms on T threads (materials A ms, pipelines B ms), longest set L ms (before frame F / frame F), application cache H hit / M miss`; draw-time builds; `[RenderStats] first frames ...` (frames 1–10 summary, once) |
| `renderer.get_stats` (MCP, editor diagnostics JSON) | `pipelinePreparation` {enabled, threads, passes, totalMs, buildMs, longestSetMs, longestSetFrame}; `costs.graphicsPipelines`, `costs.shaderModules`, `costs.pipelineCacheFeedback`; per-frame `pipelinesPreparedTotal`, `pipelinesLateTotal`, `pipelinesDrawTimeTotal`, `pipelinePrepareMs`, `pipelinePrepareRecords` |
| `renderer.profile` | `materials.pipelinePrepareMs` percentiles; `changes.pipelinesPrepared / Late / DrawTime`; `spikes` (five slowest frames); `pipelineFrames` (frames that created pipelines) |
| Editor overlay | "Late pipelines N" beside draw calls when any were late or built at draw time |
| Scene lifecycle trace | `renderPrepare` stage in the packaged game's open and reload traces |

## 6. Material file rechecks (frame pacing)

Found while measuring A5.1: the editor rechecked every material path and model default it had ever resolved, all in the same frame every 500 ms, and never forgot paths from earlier scenes. After visiting MaterialAssets_5000, ShadowLights_10000 had 10–15 ms spikes (p99 10.2 ms, max 14.8 ms, against 1.8 / 1.9 ms when opened alone). A5.1:

- forgets the file checks when preparation sees a new scene (`Scope::Scene`) and re-resolves the scene's own paths;
- spends at most 0.25 ms per frame on rechecks (at least one file per frame), material files and model defaults taking turns going first, so thousands of files spread over frames;
- turns rechecks off in the packaged game (`SetAssetChangeChecks(false)`): packaged assets do not change while the game runs. Failed material loads are still retried.

Polling files remains an editor cost (about 0.25 ms per frame while thousands of material files are being rechecked); replacing it with file change notifications is a follow-up.

## 7. Not in A5.1

Parallel material loading; preparing skinned graph programs (skinned parts draw with the standard surface today); pipeline libraries or `VK_EXT_graphics_pipeline_library`; background preparation across frames with a placeholder (rejected: it would draw the wrong material or skip draws); a cooked, portable pipeline cache (driver caches are not portable); keeping graph pipelines across swapchain recreation (needs render-pass and layout compatibility work from render-pass extraction).

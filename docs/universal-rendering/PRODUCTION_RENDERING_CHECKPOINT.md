# Production rendering checkpoint

State of the renderer after Multi-Renderer 1.0, for deciding whether to build games on it. Evidence is in [the 1.0 report](MULTI_RENDERER_1_0_REPORT.md).

## Verdict

**Ready to resume game production on NVIDIA hardware.** Both Standard renderers draw existing projects unchanged, are selectable per project, and passed the editor, Play and packaged checks without a Vulkan validation message.

**Not yet ready to ship to the public.** AMD and Intel GPUs have not been tested, on this milestone or any earlier one. Everything was measured on one RTX 4090. This gate has been open since A4 and now blocks a release, not production.

## What a game can rely on

| Area | State |
|---|---|
| Renderer choice | `standard.fidelity` (default) or `standard.performance` per project, per quality profile, per player, or for one run |
| Quality | Low, Medium, High, Ultra, Custom. Live except turning ray tracing on |
| Assets | One set of scenes, materials, Material Graphs, characters and scripts for both renderers |
| Failure behaviour | A renderer that cannot run gives an error that says why, or a fallback the project named, always logged |
| Packages | Contain the shaders of the renderers they support; no shader compilation in the game |
| Frame consistency | No pipelines built at draw time in any validated package or scene |
| Scale | 50,000 objects are drawn in 4 to 6 ms of CPU time; draw count depends on distinct meshes and materials |

## Before a public release

1. **AMD and Intel validation**, both renderers, Development and Release packages, with validation layers. Watch the R11G11B10F scene colour (with its RGBA16F alternative), `textureGather` on depth formats, specialization constants, ray query availability, and memory heap sizes.
2. **A mid-range and an integrated GPU.** Every quality default was chosen on an RTX 4090. The Low and Medium values are reasoned, not measured on the hardware they are for.
3. **A long session** (hours, many scene changes) of a real game. The longest validation session here was about ten minutes.

## Known limits that affect production

| Limit | Effect | Where it is tracked |
|---|---|---|
| Changing renderer needs a restart | Menus must say so; the Lua functions return what is waiting | by design |
| Render scale is bilinear | Below about 0.75 the picture is visibly soft. No temporal or vendor upscaler | future milestone |
| Render scale does not reduce target memory | Use texture and shadow sizes to save memory | documented |
| 16 point and 16 spot lights, one shadowed sun | Fidelity keeps the first 16, Performance the nearest | SF2 and a light limit milestone |
| Tall shadow casters beyond a cascade's depth range | Missing shadows from very tall objects | SF1 |
| Skinned meshes draw Material Graphs with the standard surface | Logged once per material | skinned graph permutations |
| Probe volumes that only use ray tracing | Dark on Performance and on GPUs without ray tracing until baked. A warning is logged | bake them |
| Meshes stay in memory across scene changes | Matters for games with many large levels | L1, L2 |
| First Play frame with tens of thousands of physics bodies | About half a second | L6 |
| Debug editor hangs when trashing a material in a 25,000 object scene | Debug builds only, since A4.6 | diagnostics milestone |

## Remaining independent milestones

None of these blocks production. Order them by what the next project needs.

- **Production-driven, planned for the next project:** video textures, animated material parameters, material masks, deferred decals, emissive mesh lighting, improved dynamic GI, reflections, high-fidelity interiors.
- **Performance:** cached draw items and front-to-back order (I4), skinned instancing (I2), static shadow caching (S4 B), indirect submission (S3 B).
- **Correctness:** SF1, SF2, skinned Material Graphs, mesh attribute validation.
- **Resources and loading:** L1 to L6, parallel material loading.
- **Workflow:** performance panel, file change notifications, faster incremental packaging, undo (L7).
- **Renderers:** a temporal upscaler, Spectra Reference and Real-Time, Canvas. Each needs its own approval.

## Recommendations

1. Resume game production now. Start projects on Standard Fidelity and allow both renderers in **Packages support** if weaker PCs matter: a package for both is no larger than one for Fidelity.
2. Get one AMD and one Intel GPU on the test bench early, while changes are cheap.
3. Let the first real project pick the next rendering milestone. For the interior-heavy project already planned, the largest cost is the main pass with many lights, where both renderers just gained the most, and the largest visual gap is dynamic GI.
4. Tune the Low and Medium defaults from the first mid-range measurement. They are data in one function (`BuiltInQuality`), and projects can override every value.

# Standard Performance architecture

`standard.performance` draws the same scenes, materials, Material Graphs, scripts and animation as Standard Fidelity with less GPU work, bandwidth and memory. It is the second registration over the shared Standard core ([Multi-Renderer 1.0](MULTI_RENDERER_ARCHITECTURE.md#shared-core)). Measurements are in [the report](MULTI_RENDERER_1_0_REPORT.md).

It is not a quality profile. Everything in the first table below holds at every profile, including Ultra, and cannot be turned on in Standard Fidelity by lowering settings.

## Structural differences

| Area | Standard Fidelity | Standard Performance | Saves |
|---|---|---|---|
| Scene colour | RGBA16F, 8 bytes per pixel | R11G11B10F, 4 bytes per pixel (RGBA16F where the device cannot blend or filter it) | half the scene colour memory and bandwidth in every pass that shades, blends or tone maps |
| Shadow maps, probe sun map, bloom chain | allocated at start for the quality settings | allocated when the loaded scene needs them, released when a scene is opened that does not | memory, clears and passes of unused features |
| Sun shadow filter | blocker search, penumbra estimate, 16 rotated taps, next cascade blended in at each boundary | one 4×4 tent from four `textureGather` fetches, one cascade per pixel | texture fetches in the main pass |
| Local shadow filter | 9 filtered taps in linear depth | the same four gathers, compared in stored depth | texture fetches in the main pass |
| Cascade fitting | room for the blend band and the wide filter | no band, a 6 texel margin instead of 34 | shadow casters per cascade, and resolution: more of the map covers the view |
| Ray tracing | when the device has ray queries | never: the tracer, its pipelines, acceleration structures and ray traced shaders are not created | start-up work, memory, package size |
| Lights over the limit | the first 16 of each type in scene order | the nearest ones, up to the `localLights` setting; one takes over from another by fading (`NearestLights`) | keeps a low light budget usable |

Pass selection is the consequence of the target rule. A pass whose target does not exist is not recorded.

The shadow filter is Vulkan specialization constant 0 (`FAST_SHADOWS`) of the surface shader. The driver removes the other branch when it builds the pipeline, so both renderers read the same compiled programs, engine and Material Graph alike.

## Shared with Fidelity

Two changes made for Performance do not change the picture, so the shared core has them for both renderers:

- **Light tiles.** The CPU assigns each point and spot light to a 32×18 grid over the view as one bit per light. A pixel loops over its tile's lights instead of all of them. This costs one 2.3 KB table in the lighting uniform buffer and no pass.
- **No shadow lookups for surfaces facing away from a light.** They receive nothing from it.

Culling, instancing, shadow caster culling, material registry, parameter blocks, pipeline preparation and incremental scene sync (S2 to A5.2) are the same code in both.

## Render targets on demand

Both Standard renderers do this. `EngineFrameRenderer::neededTargets` looks at the render scene's lights, probe volumes and environment and at the quality settings:

| Target | Needed when |
|---|---|
| Sun shadow atlas | an enabled directional light casts shadows, and cascades are not 0 |
| Local shadow atlas | an enabled point or spot light casts shadows, and its shadowed light count is not 0 |
| Probe sun map | the sun atlas is needed, an enabled volume has a bake, and probe lighting is on |
| Bloom chain | the scene's environment uses bloom, and bloom is on |

Targets are made to fit exactly when a scene is prepared and when quality changes. During play they only grow, so a light that blinks does not reallocate. Growing waits for the GPU once; the usual case, a light present when the scene loads, happens during loading. When a scene starts without a shadowed light and spawns the first one during play, that frame pays for the allocation.

`renderer.get_stats` reports what exists under `renderTargets`.

## Default quality

Medium and Low are smaller still; High is the default. Ultra uses Fidelity's High values without ray tracing, which is also how the two renderers are compared at equal settings.

| Setting | Fidelity High | Performance High |
|---|---|---|
| Sun shadow map, cascades | 4096, 4 | 2048, 3 |
| Local shadow tile | 512 | 256 |
| Shadowed point, spot lights | 4, 8 | 2, 4 |
| Lights per type | 16 | 16 |
| Probe lighting, reflections, bloom, film effects | on | on |
| Render scale | 1 | 1 |

Render scale stays 1 in every built-in profile. Lower resolution is a choice the project or the player makes, never a hidden part of the renderer.

## Visual differences

Intended, and the reason this is a separate renderer:

- Shadow edges have one fixed softness. They do not widen with distance, and a light's Sun Size has no effect.
- Cascade boundaries are not blended. A slight change in shadow sharpness can be visible on flat ground.
- Ray traced shadows become shadow maps.
- A probe volume that only uses hardware ray tracing contributes nothing until it is baked.
- R11G11B10F has 6 bits of mantissa for red and green and 5 for blue, and no sign or alpha. Very smooth dark gradients can band slightly before tone mapping.

Everything else, including materials, transparency, particles, reflections, fog, sky and post processing, is the same code and shaders.

## Compatibility

`StandardPerformanceRendererProfile` declares the same graph operations, material features and extensions as Fidelity, except ray traced shadows. Material compatibility results for a Performance-only project therefore differ only there. No device feature beyond the engine's Vulkan baseline is required.

## What was considered and left out

- **A separate renderer class.** It would copy materials, pipelines, culling and editor overlays to change about a dozen decisions.
- **A depth prepass and front-to-back order.** Independent of the renderer (roadmap I4), and it would change both.
- **Half resolution or temporal upscaling as a default.** It would hide shading cost behind a lower resolution. Render scale is available as an explicit setting.
- **Per-vertex or unshadowed lighting.** It would break material parity.
- **Compute clustered lighting.** Lights are limited to 16 of each type by the lighting buffer, so CPU tiles are enough. Reconsider when that limit is raised.

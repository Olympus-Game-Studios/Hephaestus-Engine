# FrameScene: what the renderer draws

`EngineFrameRenderer` draws a `FrameScene` (`engine/Gfx/FrameScene.h`), not a `Scene`. The renderer, `ProbeGI`,
`ProbeBake`, `BuiltinMeshes` and `DetailBake` are in `HephaestusFoundation`, which cannot reach `Scene`, entt,
physics, scripting, HephaestusUI or Qt (the `FoundationBoundaryIncludes` and `FoundationBoundaryLink` tests).
Runtime turns a `Scene` into a `FrameScene` (`engine/Scene/FrameSceneAdapter.{h,cpp}`). The editor, Play, the
packaged game and the tests all render through that adapter, with the same renderer.

This is the M0.5B step of the Hephaestus Modeler plan. The audit and the proposal behind it are in the Modeler
repository (`docs/modeler/renderer-architecture.md`).

## Shape

`FrameScene` is an immediate-mode snapshot. The host fills it before each call, and the renderer reads it only
during that call:

| Field | Contents |
|---|---|
| `key` | The scene's identity and runtime generation. Temporal history, probe cascades and the hidden-mesh texture warm-up reset when it changes. |
| `name` | For logs only. |
| `meshes` | `FrameMesh`: an id, the `RenderMesh` and the owner's `RenderMaterial` (the last fallback for every slot), the world matrix, the drawn matrix (`model`), the bone palette, a name, and the `outlined` and `probeStatic` flags. |
| `lights` | `FrameLight`: the `RenderLight`, its position, direction and right vector, and its world matrix (for the editor's light gizmo). |
| `environment`, `lightingEnvironment` | The environment drawn as the sky, bloom and tone map, and the one that lights the scene (see "Behaviour kept"). |
| `probeVolumes` | Every probe volume with its world matrix. `ProbeGI` picks the first usable one, as before. |
| `particleEmitters` | The material path, colours, sizes and live particles of each emitter. |
| `viewCamera` | The active gameplay camera's id, position, world matrix, fields of view and lens. |
| `cinematicView` | True while a cinematic holds the view. |
| `editorIcons`, `editorCameraMeshes` | Editor-only: billboard icons and camera preview meshes. Filled only in editor mode, not playing, with billboards on. |

The `RenderMesh`, `RenderMaterial`, `RenderLight`, `RenderEnvironment` and `RenderProbeVolume` types are in
`engine/Gfx/RenderTypes.h`. The Runtime components are aliases of them (`MeshRendererComponent = RenderMesh` and
so on), so scenes, serialisation and editor code did not change.

## GPU ownership

- `FrameMesh` refers to GPU meshes by the handles in `RenderMesh` (`meshHandle`, `meshPartHandles`), which the
  host gets from the renderer's mesh library (`AddStaticMesh`, `RequestStaticMesh`, `UploadDynamicMesh`). Nothing
  is uploaded or copied per frame.
- Materials are passed as pointers. The renderer keys its material slots, shader programs, warmed-texture sets and
  the Material Editor's overrides on those pointers, exactly as before.
- The renderer's own per-object state is keyed by `RenderId`: LOD hysteresis, previous model matrices, bone
  palette buffers, shadow-light hysteresis, the last view camera and the warmed hidden meshes. Runtime passes the
  entt id, so picking (`PickEntityAt`) still returns entity ids.
- Everything a `FrameScene` points at (components, palettes, particles, names) must stay alive and unchanged
  until the renderer call returns.

## Entry points

| Renderer (Foundation) | Runtime wrapper (`FrameSceneAdapter.h`) |
|---|---|
| `RenderFrame(const FrameScene*, camera, config, dt)` | `RenderSceneFrame(renderer, Scene*, camera, config, dt)` |
| `PrepareSceneResources(const FrameScene&, config, from, budgetMs)` | `PrepareSceneResources(renderer, Scene&, config, from, budgetMs)` |
| `PumpResources(const FrameScene*, config)` | `PumpSceneResources(renderer, Scene*, config)` |
| `CollectProbeBakeGeometry(const FrameScene&)` | `CollectProbeBakeGeometry(renderer, Scene&)` |

- `BuildFrameScene` fills everything.
- `BuildFrameSceneResources` fills only what preparing resources needs: the meshes (without matrices) and the
  sky environment. This keeps the budgeted, resumable `PrepareSceneResources` cheap.
- `RenderSceneFrame` reuses one `thread_local` `FrameScene`, so its vectors are not reallocated every frame.

## Behaviour kept

The adapter reproduces what the renderer used to read from the registry. Each of these is kept on purpose and is
covered by the regression references:

- **Order:**
  - Meshes are in `view<Transform, MeshRenderer>` order and lights in `view<Transform, Light>` order.
  - Passes that used to walk `view<MeshRenderer>` or `view<Light>` alone now use the same list. The orders are
    identical, because a multi-component view iterates its smallest pool and every entity has a Transform. They
    differ only when every entity in the scene has a mesh (or every entity is a light).
- **Lights use their local transform.** Position, direction and right come from the entity's own
  `TransformComponent`, not its world matrix. A parented light lights from its local position, as before. The
  light gizmo uses the world matrix, as before.
- **Two suns:**
  - The shadow sun is the first enabled, shadow-casting directional light in list order.
  - The shading sun is the last directional light after sorting by importance.
- **Two environments:**
  - The sky, bloom and tone map use the environment tagged "Environment", or the first.
  - Image-based lighting uses the first environment.
- **Drawn matrix:** `model` lifts runtime-generated character meshes so their feet sit on the entity origin
  (`CharacterAwareModelMatrix`). The probe sun pass and probe baking use the plain `world` matrix, as before.
- **`hideInGame`** is still applied by the renderer, separately for the main view (in Play) and for camera
  views (always). Camera views also get no editor camera meshes.
- **Hidden meshes still warm their textures** once per scene. The flag that recorded this moved out of the
  component (`texturesWarmed`) into the renderer (`m_warmedHiddenMeshes`), so the renderer no longer writes to
  the scene.
- **Editor visibility, picking and locking:** the hide, isolate and lock lists stay in `FrameRenderConfig` and
  are applied by the renderer. Selection is resolved by the adapter into `outlined`, including the walk up the
  parent chain.

## Overlays

- **Gizmo:** stays out of `FrameScene`. The host feeds it each frame with `UpdateGizmoState`, as before.
- **Runtime UI:** the HephaestusUI overlay is behind `IOverlayRenderer` (`engine/Gfx/OverlayRenderer.h`).
  - The renderer owns one overlay. It starts the overlay on its swapchain, keeps it in step with swapchain
    changes, prepares it, records its uploads and its draw in the overlay subpass, and clears its commands after
    the frame.
  - `VulkanHUIRenderer` implements the interface. Runtime attaches it with `HephaestusUI::AttachHUIOverlay(renderer)`
    and feeds it with `HephaestusUI::SubmitHUICommands(renderer, commands)`.
  - The packaged game and the editor attach it before `Init`. A renderer without an overlay (the regression and
    resource tests, the Modeler) draws none.
- **Other editor overlays** (grid, outline, ID buffer, billboards, light gizmos, debug lines) stay in the
  renderer. Their data now comes from `FrameScene` and `FrameRenderConfig`.
- **Not done:** a general overlay submission interface for the editor overlays was looked at and not built. M0.5C
  (the Modeler's viewport) needs only what exists: the grid, outlines, picking and the gizmo.

## Verification

- `RenderRegression` passed bit-identically after each migration step: 16 of 16 entries, PSNR 99 dB, no
  differing pixels, and frame counters unchanged. The steps were:
  1. the lighting UBO;
  2. shadows, the sun and light gizmos;
  3. probes, the environment and resource preparation;
  4. the main pass, outlines, the ID pass, billboards and camera views;
  5. flipping the signatures;
  6. the overlay interface;
  7. the move into Foundation.
- The full ctest suite passed after the flip and after the overlay change.
- The boundary tests check that the renderer's includes and link graph stay inside Foundation.

## Limitations

- The adapter rebuilds the whole snapshot every frame. This matches what the renderer used to do (it walked the
  registry about 15 times a frame). A retained render world with change tracking is a later optimisation.
- The two-sun and two-environment inconsistencies and the local-transform lights are kept, not fixed. Fixing them
  changes pictures and needs new references.
- `FrameRenderConfig` still carries editor id lists (hidden, isolated, locked, selected). They are plain ids, not
  Scene data.

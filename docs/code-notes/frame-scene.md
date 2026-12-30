# How a scene reaches the renderer

Renderers draw a `RenderScene` (`engine/Render/RenderScene.h`) and nothing else. It is retained: records have stable
ids and are written only where something changed, and motion history, GPU state and resolved materials follow the
records. It lives in `HephaestusFoundation` and knows neither the ECS nor the application that fills it.

| Who fills it | With | Where |
|---|---|---|
| The editor, Play and packaged games | `SceneSync` (reads the ECS `Scene`) | `engine/Scene/SceneSync.h`, Runtime |
| Standalone applications without an ECS (the Modeler) | `SyncFrameScene` (reads a `FrameScene`) | `engine/Render/FrameSync.h`, Foundation |
| An application with its own change tracking | `Begin`, `Upsert`, `Remove`, `Details`, `End` | `RenderScene.h` |

Both fillers use the same writer, so equal scenes give equal records, whoever filled them (the `FrameSync` test).
The engine and games never build a `FrameScene`.

## FrameScene

`FrameScene` (`engine/Gfx/FrameScene.h`) is a lightweight description of a whole frame. The application fills it, and
`SyncFrameScene` reads it, and everything it points at, during that call only. It owns nothing.

| Field | Contents |
|---|---|
| `key` | The document's identity and generation. Records, temporal history and probe cascades start over when it changes. |
| `meshes` | `FrameMesh`: an id, the `RenderMesh`, the object's own `RenderMaterial`, the world matrix, the drawn matrix (`model`), the bone palette and the `outlined` and `probeStatic` flags. |
| `lights` | `FrameLight`: the `RenderLight`, its position, direction and right vector, and its world matrix (for the light gizmo). |
| `environment`, `lightingEnvironment` | The environment drawn as the sky, bloom and tone map, and the one that lights the scene. |
| `probeVolumes`, `particleEmitters`, `viewCamera`, `cinematicView` | As in the engine. |
| `editorIcons`, `editorCameraMeshes` | Editor-only: billboard icons and camera preview meshes. |

Rules for the application:

- **Ids are identities.** A `FrameMesh::id` must be unique among the meshes and stay with its object. A new id is a new
  object: no motion history, everything resolved again.
- **Meshes are handles.** Upload through `Renderer::Meshes()` (`UploadDynamicMesh` for geometry that is edited) only
  when geometry changed, and release what is no longer used. Describing a frame uploads nothing.
- **Order does not matter.** Records keep the order in which they were created.
- Setting `probeStatic` puts a mesh into the traced scene that probes are baked from.

## Types

`RenderMesh`, `RenderMaterial`, `RenderLight`, `RenderEnvironment` and `RenderProbeVolume` are in
`engine/Gfx/RenderTypes.h`. The Runtime components are aliases of them (`MeshRendererComponent = RenderMesh` and so on).
The records of lights and environments are `RenderLightRecord` and `RenderEnvironmentRecord`.

## Behaviour of the ECS filler

- **Lights use their local transform.** A parented light lights from its local position. The light gizmo uses the
  world matrix.
- **Two environments:** the sky, bloom and tone map use the environment tagged "Environment", or the first. Lighting
  uses the first.
- **Drawn matrix:** `model` lifts runtime-generated character meshes so their feet sit on the entity origin. Probes
  use the plain `world` matrix.
- **Editor visibility, picking and locking** lists stay in `FrameRenderConfig` and are applied by the renderer.

## Overlays

- **Gizmo:** the host feeds it each frame with `RendererEditorFeatures::UpdateGizmoState`.
- **Runtime UI:** behind `IOverlayRenderer` (`engine/Gfx/OverlayRenderer.h`), which the renderer owns. Runtime attaches
  `VulkanHUIRenderer` with `HephaestusUI::AttachHUIOverlay(renderer)` before `Init` and feeds it with
  `HephaestusUI::SubmitHUICommands(renderer, commands)`. A renderer without an overlay draws none.
- The grid, outlines, the ID buffer, billboards, light gizmos and debug lines are drawn by the renderer.

## Boundary

`FoundationBoundaryIncludes` and `FoundationBoundaryLink` keep `Scene`, entt, physics, scripting, HephaestusUI and Qt out
of Foundation. Both renderers, materials (`HephaestusMaterialCore`) and the mesh library are inside it.

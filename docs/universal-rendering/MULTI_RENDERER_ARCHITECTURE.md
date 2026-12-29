# Multi-Renderer 1.0 architecture

How renderers are registered, chosen, configured, validated and cooked. Implemented by the combined A6 and A7 milestone on A5.3 (`a806afa`). What Standard Performance does differently is in [STANDARD_PERFORMANCE_ARCHITECTURE.md](STANDARD_PERFORMANCE_ARCHITECTURE.md), measurements and validation in [MULTI_RENDERER_1_0_REPORT.md](MULTI_RENDERER_1_0_REPORT.md), and the interface both renderers implement in [RENDERER_INTERFACE_ARCHITECTURE.md](RENDERER_INTERFACE_ARCHITECTURE.md).

## Renderers

| Id | State | Notes |
|---|---|---|
| `standard.fidelity` | Available, the default | `standard`, its id up to A5.3, is an alias everywhere an id is read |
| `standard.performance` | Available | |
| `spectra.reference`, `spectra.realtime`, `canvas` | Reserved | Known by name, never offered, never created (`CreateRenderer` returns null) |

A renderer is described by one `RendererProfile` (`engine/Material/MaterialCompatibility.h`), which needs no device, and made by one `RendererRegistration` (`engine/Render/Renderer.h`).

| The registry declares | Where |
|---|---|
| Stable id, aliases, display name | `RendererProfile::id`, `aliases`, `name` |
| Availability | `implemented` |
| Capabilities, compatible material features | `capabilities`, `graphOps`, `extensions`, `maxGraphTextures` |
| Hardware requirements | `requiredDevice` (ray tracing is optional for Fidelity, so it is not listed there) |
| Graphics settings it does not provide | `unsupportedSettings` (keys of the settings table) |
| Editor features | `editorFeatures`, and at run time `Renderer::EditorFeatures()`, null when there are none |
| Material cooking target | `materialPrograms`: raster, ray traced or both |
| Factory and target preparation | `RendererRegistration::create`, `prepareTarget` |

This is an engine-internal table. It is not a plugin interface, and no binary compatibility is promised.

## Shared core

`EngineFrameRenderer` is the shared Standard implementation. `StandardFeatures` is what differs between its two registrations, and it is fixed for the life of a renderer:

| | Fidelity | Performance |
|---|---|---|
| `rayTracing` | yes | no |
| `fastShadows` | no | yes |
| `onDemandTargets` | no | yes |
| `nearestLights` | no | yes |
| scene colour (`prepareTarget`) | RGBA16F | R11G11B10F where the device can blend and filter it |

Everything else is one implementation: device services, mesh library, textures, material compilation and allocation, graph programs, instance data, visibility, shadow culling, batching, pipeline cache and preparation, editor overlays, diagnostics. A future renderer with a different design (Spectra, Canvas) implements `Renderer` and does not touch this core.

## Project configuration

`<project>/.hephaestus/graphics.json`, edited in **Project Settings > Graphics**. A project without the file gets the defaults, which are exactly what A5.3 did. Unknown keys survive a save. A file that is malformed is reported and never guessed at.

```json
{
  "version": 1,
  "defaultRenderer": "standard.fidelity",
  "allowedRenderers": ["standard.fidelity", "standard.performance"],
  "fallbackRenderers": ["standard.performance"],
  "defaultProfile": "high",
  "requiredCapabilities": [],
  "profiles": { "low": { "renderer": "standard.performance", "settings": { "renderScale": 0.75 } } },
  "rendererSettings": { "standard.performance": { "localLights": 12 } }
}
```

- `allowedRenderers` is what packages support. Without the key it is the default renderer alone.
- `fallbackRenderers` is empty by default: a renderer that cannot run is then an error, not a silent substitute.
- `ValidateGraphicsConfig` rejects unknown and reserved ids, a default or fallback that is not allowed, unknown profiles, and unknown or out-of-range settings. The editor refuses to save them, Validate Project reports `GRAPHICS_SETTINGS_INVALID`, and packaging stops with `PACKAGE_GRAPHICS_INVALID`.

## Quality profiles

`low`, `medium`, `high`, `ultra` and `custom` choose values for `RendererQualitySettings` (`engine/Render/GraphicsSettings.h`). One table (`QualitySettings()`) describes every setting: key, label, range, accessor. The file format, the editor page, Lua and the resolver all read that table.

A profile is separate from the renderer. Nothing maps a profile to a renderer unless the project does (`profiles.<name>.renderer`). Each renderer has its own built-in values per profile (`BuiltInQuality`).

Settings are resolved in this order, later wins:

1. The renderer's built-in values for the profile
2. The project's `rendererSettings` for that renderer
3. The project's `profiles.<name>.settings`
4. The player's own settings, in the `custom` profile only

A setting the renderer does not provide is turned off with a message.

| Setting | Brief's category | Applies |
|---|---|---|
| `sunShadowResolution`, `sunShadowCascades`, `localShadowResolution`, `shadowedPointLights`, `shadowedSpotLights` | shadow quality | live, waits for the GPU once |
| `localLights`, `globalIllumination` | lighting quality | live |
| `reflections` | reflection quality | live |
| `rayTracing` | lighting quality | off live, **on after a restart** (shaders and device structures are chosen at start) |
| `softSunShadows` | shadow quality | live |
| `temporal` | temporal accumulation (history images exist only while on) | live |
| `dynamicGi`, `rayTracedReflections` | lighting and reflection quality, Standard Fidelity with ray tracing | live |
| `screenSpaceReflections` | reflection quality | live |
| `bloom`, `filmEffects` | post processing | live |
| `renderScale` | resolution policy and upscaling | live |
| `maxTextureSize` | resource budget | live, reloads textures |
| `skySize`, `reflectionSize` | resource budget | live, derives the sky again |

`QualityChangesNeedingRestart` names what waits. The editor, Lua and the documentation all report it.

**Render scale and upscaling.** Below 1 the scene is drawn in the top left part of the full-size targets, and the tone map stretches it with bilinear filtering. UI is drawn at full resolution. The engine had no upscaler before this milestone, and no temporal or vendor upscaler was added. (Temporal accumulation, added since, blends frames at the scaled resolution; it does not upscale.) Render scale lowers shading cost, not target memory. The editor always draws at 1, because its overlays test against the scene's depth.

## Selection at startup

`ResolveGraphics` (pure, unit tested) runs after the Vulkan device exists and before the swapchain and any renderer resource.

| | First that is set |
|---|---|
| Profile | `--quality`, `HEPHAESTUS_QUALITY`, the player's saved profile, the project's default |
| Renderer | `--renderer`, `HEPHAESTUS_RENDERER`, the player's saved renderer, the active profile's renderer, the project's default |

The renderer is then checked: known, implemented, allowed by the project, its `requiredDevice` and the project's `requiredCapabilities` present. If a check fails:

1. The project's `fallbackRenderers` are tried in order.
2. A choice that came from the player or a profile is a preference, so the project default is tried last.
3. A command-line or environment override, or the project default itself, is a demand: without a usable fallback the game stops with a message naming the reason, the device and what to do.

Every substitution is logged with the requested renderer, where the request came from and the reason. Packages accept only allowed renderers, because nothing else was cooked. In an unpackaged project an override may name a renderer that is not allowed, with a warning.

The player's choices are in `<user data>/<game>/Saved/Config/graphics.json`, written by Lua's `Graphics` functions.

## Editor

- The first viewport of a session decides the renderer, from the project given with `--project`. Without one, the editor starts on the defaults, and opening a project that uses another renderer asks for a restart. Every later viewport (material, character, prefab, Play window) uses the same one, so previews match the level.
- Opening a project or applying its settings re-resolves them. Quality is applied live. A different renderer is reported with a message that a restart is needed; there is no renderer switching at run time.
- If a project's own choice cannot run on this machine, the editor opens it with Standard Fidelity and says why, so the project can be corrected.
- Play uses a copy of the project's session. Options a game changes during Play end with Play and are not saved.
- Both renderers provide `RendererEditorFeatures`. Hosts already handle a renderer without it (A5.3).

## Cooking and packages

The package's renderer targets are `allowedRenderers`. `MaterialProgramsFor` turns them into the program kinds to cook:

| Package supports | Graph programs | Engine shaders |
|---|---|---|
| Fidelity | raster and ray traced | all |
| Performance | raster | without `triangle_rt.frag.spv` and `probe_trace.comp.spv` |
| Both | raster and ray traced, each stored once | all |

Both renderers read the same `.hemprogram` files. Standard Performance's shadow filter is a specialization constant of the same surface shader, not another program, so supporting both renderers costs exactly what Fidelity alone costs. Materials, textures, meshes and dynamically referenced assets are packaged as before. Material validation evaluates every allowed renderer and names the ones a problem affects. `graphics.json` ships with the package. Nothing is produced for reserved renderers.

## Source map

| Concern | Files |
|---|---|
| Profiles, compatibility | `engine/Material/MaterialCompatibility.{h,cpp}` |
| Settings, profiles, configuration, resolver | `engine/Render/GraphicsSettings.{h,cpp}` |
| Interface, registry | `engine/Render/Renderer.h`, `engine/Gfx/RendererRegistry.cpp` |
| Shared core | `engine/Gfx/EngineFrameRenderer.{h,cpp}` |
| Player host | `engine/Game/GameMain.cpp` (`SelectGraphics`) |
| Editor host | `engine/UI/QtEditor/QtEditorEngine.cpp` (`resolveProjectGraphics`, `ReloadGraphicsSettings`) |
| Settings page | `engine/UI/Shared/GraphicsSettingsWidget.{h,cpp}` |
| Scripts | `engine/Scripting/LuaScriptEngine.cpp` (`Lua_Graphics_*`) |
| Cooking, packaging, validation | `engine/Build/MaterialCooker.cpp`, `PackageStager.cpp`, `ProjectValidator.cpp` |
| Tests | `GraphicsSettingsTests`, `RenderSceneTests`, `RendererCompatibilityTests`, `MaterialCookTests`, `PackageLayoutTests`, `ProjectValidationTests`, `CharacterLuaTests` |

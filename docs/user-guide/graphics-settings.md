---
title: Renderers and graphics quality
description: Choosing between Standard Fidelity and Standard Performance, setting up quality profiles and giving players a graphics menu.
order: 19
---

# Renderers and graphics quality

Hephaestus has two renderers. They draw the same scenes, materials, Material Graphs, scripts and animation, so you can change your mind at any point without touching an asset.

| Renderer | Id | Pick it for |
| --- | --- | --- |
| **Standard Fidelity** | `standard.fidelity` | The best image. Soft shadows that widen with distance, blended shadow cascades and hardware ray tracing where the GPU has it. This is what every project uses unless you change it. |
| **Standard Performance** | `standard.performance` | Frame rate and memory. Simpler shadow filtering, smaller shadow maps by default, no ray tracing, and memory only for the effects a scene uses. |

What looks different in Standard Performance: shadow edges have one fixed softness (a light's **Sun Size** has no effect), ray traced shadows become shadow maps, and probe volumes always use their **bake**. A volume that only uses hardware ray tracing gives no bounce light there, so bake it.

## Choosing for your project

Open **Edit > Settings > Project Settings > Graphics**.

- **Default renderer** is what your game starts with, and what the editor uses for this project.
- **Packages support** ticks the renderers your packaged game can use. A renderer that isn't ticked isn't in the package.
- **If it cannot run** is what happens on a PC that can't run the chosen renderer: show an error, or use another one. The game's log always says when that happened and why.
- **Hardware** makes ray tracing a requirement, for a game that makes no sense without it.
- **Default quality** is the profile players start on.

The page shows which renderer the editor is running and whether each one works on your GPU. Quality changes apply as soon as you press Apply. A different renderer needs an editor restart, and the editor tells you so.

These settings are saved in `.hephaestus/graphics.json`, which belongs in source control.

## Quality profiles

There are five profiles: **Low**, **Medium**, **High**, **Ultra** and **Custom**. Each renderer has its own sensible values for them. To change one, pick it under **Settings of**, tick **Override** on a row and set the value. You can also set something for one renderer in every profile, and give a profile its own renderer, for example Low on Standard Performance and the rest on Standard Fidelity.

| Setting | Name in scripts |
| --- | --- |
| Sun shadow map size and cascades (0 turns the sun's shadow maps off) | `sunShadowResolution`, `sunShadowCascades` |
| Spot and point light shadow size | `localShadowResolution` |
| How many point and spot lights cast shadows | `shadowedPointLights`, `shadowedSpotLights` |
| How many point lights, and as many spot lights, light the scene | `localLights` |
| Probe lighting, reflections, ray tracing | `globalIllumination`, `reflections`, `rayTracing` |
| Bloom; vignette, grain and scanlines | `bloom`, `filmEffects` |
| Sun shadow edges that widen with distance | `softSunShadows` |
| Temporal accumulation: blends frames to steady noisy shadows and reflections | `temporal` |
| Ray-traced bounce light around the camera, no probe volume needed (0 off, 1 standard, 2 denser) | `dynamicGi` |
| Ray-traced reflections (0 off, 1 mirror-like surfaces, 2 glossy ones too) | `rayTracedReflections` |
| Reflections of what is on screen, where they are not ray traced | `screenSpaceReflections` |
| Render scale: 0.5 draws at half the width and height and stretches the picture | `renderScale` |
| What enlarges a scene drawn smaller (0 the engine's own, 1 AMD FSR 1, 2 AMD FSR 3.1) | `upscaler` |
| Dynamic resolution: draws smaller while the graphics card misses the target frame rate; the smallest scale it uses, and the target | `dynamicResolution`, `minimumRenderScale`, `targetFps` |
| [Simpler versions of big models](content-browser.md#simpler-versions-of-big-models): how many pixels they may be off (0 always draws the original) | `meshDetailError` |
| Largest material texture (0 is full size) | `maxTextureSize` |
| Width of the sky picture made from an HDRI (compressed skies are twice as wide, up to 8192) | `skySize` |
| Width of the sky's reflections | `reflectionSize` |

The last four lighting features are off in every built-in profile, apart from `dynamicGi` in High and Ultra of projects made with this version. `dynamicGi` and `rayTracedReflections` need Standard Fidelity and a GPU with ray tracing, and do nothing elsewhere. Temporal accumulation is never turned on for you: without it the game draws every frame from scratch at the resolution you chose. With it, fast-moving objects can leave faint trails.

A project made when there was one **Default Visual Quality** opens with profiles that look the way it did. The editor saves them to `graphics.json` and tells you.

Everything changes live except turning **ray tracing** on, which waits for a restart. The editor always draws at full size, so check render scale in a packaged game. Material Graph nodes that read the screen position see the smaller picture when the render scale is below 1.

## A graphics menu for players

Scripts can offer all of this. Choices are saved for the player and used the next time the game starts.

```lua
Graphics.setQualityProfile("medium")
Graphics.setQualitySetting("renderScale", 0.75)  -- switches to the custom profile
local wait = Graphics.setRenderer("standard.performance")
if #wait > 0 then print("Restart the game to finish: " .. table.concat(wait, ", ")) end
```

See [Graphics in the Lua API](lua-api.md#graphics) for every function.

## Which one wins

The renderer comes from the first of these that is set: `--renderer` on the command line, the player's saved choice, the renderer of the active quality profile, the project's default. The quality profile comes from `--quality`, then the player's saved choice, then the project's default.

If the renderer you ask for with `--renderer` can't run and the project has no fallback, the game stops with a message that says why. A player's saved choice that no longer works goes back to the project's default instead.

---
title: What's not there yet
description: The honest list of features that are missing, unfinished or only partly hooked up.
order: 21
---

# What's not there yet

Hephaestus is young, and I'd rather you know its gaps up front than discover them halfway through a project. Everything below is something that doesn't exist yet, or exists in the editor but doesn't fully do its job. This list will shrink.

## Rendering and materials

- **Material graphs aren't per pixel yet.** The graph is worked out once into PBR values, so nodes like Noise, Fresnel, Time, World Position and UV distortion don't affect what you see. The Material Editor marks them **(no effect yet)** and warns when a graph uses one. [Details](materials.md#what-the-graph-cant-do-yet).
- **Transparent and glowing materials are set in the material file only**, not yet in the Material Editor, and transparent surfaces are sorted per object, so two large overlapping ones can draw in the wrong order.
- **Particles are camera-facing squares only** (no mesh particles, trails, collisions or lighting from the particles), up to about 750 on screen.
- **No changing materials from scripts.**
- **No post processing** like bloom, ambient occlusion, fog or depth of field, and no anti aliasing.
- **No LODs, instancing or streaming** for very large worlds.
- **No dynamic GI without Probe Volumes**, and no ray traced reflections. [Details](lighting.md#quality-profiles-and-renderers).
- **Switching renderer needs a restart** of the game or the editor. [Details](graphics-settings.md).
- **Ray traced shadows skip animated characters.**

## Physics

- No joints or vehicles. Ragdolls work for humanoid characters only, with a built-in body shape you can't edit yet.
- Raycasts are the only physics query (no overlap or shape casts).
- There's no way to draw a Rigid Body's collision shape in the viewport yet. A Mesh Collider's **Debug Draw Bounds** does draw its box.
- No coyote time or jump buffering in the Character Controller; script them if you want them.

## Animation

- Clip playback and crossfades only. No animation graph, blend spaces, root motion or inverse kinematics.

## Audio

- No effects such as reverb or filters.
- 3D sound has distance falloff and left/right panning only, with no Doppler or muffling behind you.

## Game UI

- No text fields, sliders, checkboxes or scrolling lists.
- No keyboard or gamepad navigation between buttons.
- Filled shapes (paths) are made from scripts only; the UI Editor and `.hui` files don't have them. Paths have no outline stroke, holes or gradients, and clicks hit the widget's rectangle, not its shape.
- A screen drawn into an image (for a material or an Image widget) takes no mouse input, is set up from scripts only, and has no mip levels, so it shimmers when seen small and far away. Reading its pixels back or saving it as a PNG briefly waits for the GPU, so it isn't for every frame; Lua can't do either yet.

## Input

- On macOS, gamepads work in packaged games but not while playing in the editor. On Windows they work in both.
- One gamepad only, and no in game rebinding or input contexts.

## Scripting

- C++ is the only other scripting language that ships, and it's Windows only. It can do everything Lua can, but the Code panel's debugger is Lua only (C++ scripts debug in Visual Studio). See [Scripting with C++](scripting-cpp.md).
- Lua scripts aren't sandboxed. Only run scripts you trust.

## World and gameplay systems

- No save game system. `Scene.reload()` restarts a scene but doesn't keep progress.
- No loading more than one scene at once, or streaming parts of a level in and out.
- No terrain tools, particles or visual effects.
- No navigation meshes or built in AI.
- No networking or multiplayer.
- No localisation.

## Editor

- **Nested prefabs and prefab variants** aren't supported.
- The Character Editor can't show bone names in its viewport.
- No light theme, HDR output, exposure control or shadow quality setting yet.
- **Plugins need C++** and the source headers from GitHub. Content only plugins aren't supported.

## Platforms

- Windows is the main platform. macOS works but is newer and less tested.
- No Linux, console or mobile support, for the editor or for games.

Found something that isn't on this list? Let us know, it probably should be.

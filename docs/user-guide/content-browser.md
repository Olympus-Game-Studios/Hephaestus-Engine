---
title: Content Browser and assets
description: Importing models, textures and sound, creating new assets and moving things around without breaking references.
order: 4
---

# Content Browser and assets

The Content Browser is a window onto your project's `assets` folder. Anything you see there is a real file on disk, so you can also manage things in Explorer if you prefer. The Content Browser is just smarter about it, because it knows which scenes and materials use which files.

## Finding your way around

- **Breadcrumbs** at the top show where you are. Click any part of the path to jump back up.
- **Filter chips** narrow the view to one type: meshes, textures, materials, scripts, prefabs, UI layouts, audio, characters and so on.
- **Search assets...** searches the whole project, not just the folder you're in.
- Switch between **Grid** and **List** views. Artist mode uses big cards, Programmer mode uses a list.

Cards show a preview of the asset. Textures show the image, materials are rendered on a sphere and meshes and prefabs are rendered from a three quarter view with their materials on. Previews are made in the background so the browser never stalls, and they refresh when the asset (or anything it uses) changes. Animated characters, DDS and EXR files keep a plain type icon for now.

## Models and textures

A model or image in your project becomes a Hephaestus asset: `Crate.hemesh` beside `Crate.fbx`, or `Hull.hetexture` beside `Hull.png`. The asset keeps its own copy of the imported geometry or pixels, in a `.hedata` file beside it, along with its settings (default materials, Optimise, texture use and size). So it keeps working even if the original file is moved away or deleted. Keep the original if you might change it: reimporting it updates the asset and keeps its settings, and everything that uses the asset still points at it.

Move or rename assets in the Content Browser, so the `.hedata` file and the original travel with them.

You don't have to import anything by hand. Put a model or image anywhere in your project's `assets` folder, whether you drag it in, use **Import**, or save it there from another program, and it becomes an asset by itself within a second or two. A model also gets a material for each of its materials, in a `Materials` folder beside it, using its textures. If you change the original later, the asset updates and keeps its settings, and so does everything that uses it. A file that can't be imported shows a message in the status bar and isn't tried again until it changes. Plugins that add file formats work the same way.

Click a mesh or texture asset to see its card in the Inspector. Its settings belong to the asset, so they apply everywhere it's used:

- **Meshes** show their size and materials, plus whether to make simpler versions for distance and keep surface detail.
- **Textures** show what they're used for, their largest size and what they'll cost in the game.

Automatic is right almost every time. **Advanced** has the finer controls. The browser shows the asset rather than the file it came from; turn on **Show Sources** to see the originals too.

## Bringing files in

Click **Import Assets...** (or right click a folder and pick **Import**). The files are copied into the folder you're looking at, so the originals stay where they were.

| Kind | Formats |
| --- | --- |
| Meshes | `.obj`, `.gltf`, `.glb`, `.fbx`, `.usd`, `.usda`, `.usdc`, `.usdz` |
| Textures | `.png`, `.jpg`, `.tga`, `.bmp` |
| Skies (HDRI) | `.hdr` |
| Sound | `.wav`, `.mp3` |
| Characters | `.glb` and `.fbx` with a skeleton, through **Import Character...** |

A few tips:

- **FBX from Blender, Maya, Mixamo or 3ds Max** is converted to Hephaestus's axes automatically.
- **USD files** are converted as they come in: each mesh becomes its own model (`.glb`), and a prefab in a folder named after the file puts them back together, with parts like a wheel's tyre, bolts and mount grouped under one node you can move. Repeated parts (four identical wheels) share one model. Import the asset's main `.usd` file (the one named after the asset), not the `geo` or `mtl` files beside it; it brings in everything they reference. If its textures sit in a `Textures` folder further up, as in KitBash3D Cargo kits, they're matched to the materials by name.
- If you import a **rigged FBX** through Import Assets, you'll be asked whether to import it as a character. Say yes if you want it to animate; otherwise it comes in as a static mesh. [Characters and animation](characters-and-animation.md) has the details.
- Meshes bring their **material slots** across, but not the materials themselves. You assign Hephaestus materials in the editor, which takes a minute and gives you proper PBR control.

When you change a source file outside the editor (say you tweak a texture in your paint app), Hephaestus notices. Imported meshes, textures and sounds reimport on their own about half a second after you save, and the Content Browser refreshes when files are added, removed or edited in the folder you're looking at. If something was changed while the editor was closed, right click it and choose **Reimport**, or right click empty space and use **Reimport All Changed** to catch everything at once.

## Making new assets

Right click empty space in a folder:

- **New Folder**
- **New Material** opens in the [Material Editor](materials.md)
- **New Lua Script** gives you a script with `onAwake`, `onUpdate` and `onDestroy` ready to fill in ([Scripting with Lua](scripting-lua.md))
- **New C++ Script** (and the same for any other language plugin you've enabled) gives you a script class ready to fill in ([Scripting with C++](scripting-cpp.md))
- **New Prefab** ([prefabs](scenes-and-entities.md#prefabs))
- **New UI File** opens in the [UI Editor](game-ui.md)
- **New Character** ([Characters and animation](characters-and-animation.md))

Double click an asset to open it in the right editor. Scripts open in the built in code editor in Programmer mode, and in your system's default app for `.lua` files in the other modes.

## Rename, move and delete without breaking things

This is the bit that saves you real headaches. When you **Rename** or move an asset from the Content Browser, Hephaestus updates every scene, prefab, material, UI layout and setting that points at it. Before anything changes you'll see what's affected.

- **Find References...** shows what an asset depends on and everything that uses it. Check it before deleting anything you're unsure about.
- **Delete** moves the asset into the project's `.hephaestus/trash` folder rather than wiping it. Changed your mind? Right click empty space in the Content Browser, choose **Restore Deleted Asset...** and pick it from the list. It goes back where it was, as long as nothing new has taken its place.
- **Copy Asset Path** gives you the path to paste into a script, like `assets/prefabs/Enemy.heprefab`.
- **Show in Explorer** opens the folder on disk.

If you rename or move files in Explorer instead, Hephaestus can't follow along, so anything that referenced them will show up as missing. Do your reorganising in the Content Browser.

## Putting assets in the scene

Drag a mesh, prefab or sound from the Content Browser into the viewport. You'll get a preview that sits on whatever surface is under your mouse:

- **Click** to place it.
- **Shift+click** to place another copy and keep going.
- **Esc** to cancel.

To give an object a material, select it and drag the material onto one of the material slots in its Mesh Renderer card in the Inspector. With something selected you can also right click an asset and use **Replace Selected Mesh** or **Replace Selected With Prefab**.

## Simpler versions of big models

Detailed models can get simpler versions with fewer triangles, which the engine draws where the difference is too small to see. Set **Project Settings > Graphics > Mesh detail error** above 0 (0.5 is a good start: nothing moves by more than half a pixel) and the rest is automatic: they are made the first time the editor loads a model and kept in the project (in `.hephaestus/ddc`, which you don't commit), and **Build** makes any that are missing and puts them in the package, so players never wait for them.

To change them for one model, select something that uses it and open the **Optimise** section of its Mesh Renderer card. The settings belong to the model file, so they apply everywhere it is used, and are saved beside it in its `.hpmesh`:

- **Simpler versions far away** turns them off for a model that must always look exactly as made.
- **Each version keeps** is how much of the one before each version keeps, and **Versions** how many there may be.
- **Shape** is how far a version may move from the original surface. Strict keeps silhouettes and thin parts; Loose saves the most triangles.
- **Surface detail** bakes the original's shading (its normals) into a map that the simpler versions draw with, so they keep its look with fewer triangles. **Automatic** (the default) measures each model and bakes only where shading is what holds its simpler versions back and the map adds less than half the model's memory; the card says what it decided and why. **Always** and **Never** override it, and **Detail maps** sets the size (Automatic picks 512 to 2048 from the model's density). Your materials are not changed.
- **Show** draws one version everywhere in the viewport so you can compare it with the original (Wireframe shading shows the triangles). It isn't saved.

**Keep full detail** lists the model's material slots: a ticked slot keeps every triangle in every version (a face, a logo, a cockpit) and the rest simplifies around it.

While versions or surface detail are being prepared the editor keeps working; the viewport shows the original until they are ready and the status bar counts the models still in progress. To see which version each model draws, pick **Simpler Versions** in the viewport's shading menu (grey is the original, green to red the simpler ones, a blue tint means surface detail). To compare, turn on **Compare With Original** in the quality menu, or press **\\**: every model shows its original geometry and Play shows native resolution until you press it again.

Under them the card lists each version's triangles and how far it moves, the memory the model and its versions use, and what surface detail decided and why. Small models (under 512 triangles) keep their full geometry.

**Mesh detail error** is a setting of each quality profile, in pixels: 0 (the default) always draws the original, 0.5 is hard to see, 1 and 2 save more. The editor's viewport and Play use the same setting.

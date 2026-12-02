---
title: Packaging and shipping
description: Turning your project into a game other people can play, what goes in the package and the licence basics.
order: 19
---

# Packaging and shipping

At some point you'll want someone else to play your game, which means turning your project into a folder with an `.exe` they can just run. Hephaestus calls that **packaging**. The people playing don't need Hephaestus, Lua or anything else installed.

## Before you package

1. **Set your Startup Scene** in **Edit > Settings > Project Settings > Project Info**. That's the scene the game opens in.
2. **Validate**. **Build > Validate Project** checks every scene, prefab, material, script reference and setting for problems (a missing texture, a broken path) and lists them in the **Output** panel. Fix anything it flags before you go further.

## Packaging

Open **Build > Package Project** (`Ctrl+Shift+B`). The Build Project window has:

- **Configuration**: **Development** or **Release**. Development is for testing: it keeps extra logging and the testing hooks the editor and AI tools use. **Release** is what you give to players.
- **Platform**: Windows x64.
- **Title**, **Resolution**, **Fullscreen** and **VSync** for the game window. These are saved with the project.
- **Output**: where the package goes. This is remembered on your machine only, so teammates can each use their own folder.
- **Create ZIP** to get a ready to upload archive as well as the folder.
- **Validate project first**, which is worth keeping ticked.

Then click **Package**, or **Package & Run** to launch the game as soon as it's done. The Output panel shows progress file by file. You can cancel at any time, and your previous successful package isn't touched until the new one has finished, so a failed package never leaves you with nothing.

**Build > Run Last Package** launches the most recent package again, and **Build > Clean Package** deletes it (after asking). The arrow on the **Build & Run** button in the tool row has the same options.

For a quick test, **Play > Build and Run** (`Ctrl+B`, or a click on the **Build & Run** button) skips this window: it packages the scene you have open with your project's settings into `Saved/BuildAndRun/Development` (or `Release`, whichever is ticked in the Play menu) and starts the game. It doesn't change the settings above or your usual output folder. If the scene has unsaved changes, you choose between saving first and building the last saved version.

**Report possibly unused assets** lists files nothing seems to reference. It's only advice: Hephaestus packages everything in your `assets` folder anyway, because scripts can load files by name and there's no way to know for sure what they'll ask for. Two kinds of file are left out: Blender and Maya scenes, and anything inside a folder named `EditorOnly`. Put content only the editor needs there, such as a preview mesh an entity draws with **Hide in Game**.

## What's in the package

```
MyGame/
├── MyGame.exe               The game player, renamed after your game
├── lua54.dll                Lua
├── game.ini                 Window and startup settings
├── assets/                  Your scenes, scripts, materials, textures and so on
├── shaders/                 Compiled shaders
├── Plugins/                 Content from your enabled plugins
├── .hephaestus/ddc/         Prepared simpler versions of your models
├── *.hctex, *.hcenv         Your textures and skies prepared for the GPU (rebuilt by every build)
├── build_manifest.json      What went into this build
└── ThirdPartyNotices.txt    Licences for the libraries the game uses
```

Ship the whole folder. Players run `MyGame.exe`. While packaging, the build prepares the simpler versions of every model (see [Simpler versions of big models](content-browser.md#simpler-versions-of-big-models)) by running the packaged game once; it reuses the ones the editor already made, and its report is `MyGame_mesh_levels.log` beside the package. You can set a custom icon with **Application Icon** under **Edit > Settings > Project Settings > Build**.

Your game writes its log and crash dumps to `%LOCALAPPDATA%\MyGame\` rather than its own folder, so it works fine from read only places like a Steam install. If players report a crash, that's where to ask them to look.

Prefer the command line? `tools\HephaestusBuild.exe` in the Hephaestus install folder does the same packaging without opening the editor, which is useful for automated builds. Run it with `--help` to see its options.

### Textures

Packages carry your textures compressed for the GPU, so they use a quarter or less of the graphics memory. In the Elite Force remaster's opening, material textures went from about 2 GB to 450 MB. Your original files are never changed.

You don't need to do anything. The format follows how each material uses the texture:

- colour textures keep their transparency;
- normal maps keep their two directions, and the third is rebuilt when drawn;
- roughness, metallic and occlusion masks use a single channel when they are grey;
- HDR files stay HDR.

The editor compresses each texture in the background the first time it's used and keeps the result with the project's other prepared data. That means packaging reuses it, and what you see in the viewport is what players get. Until a texture is ready, the viewport shows the uncompressed version.

To change how one texture is handled, put a text file named after it with `.hptex` added (for example `hull.png.hptex`) next to it:

```
usage = Mask           # Automatic, Colour, TangentNormal, ObjectNormal, Mask or Hdr
quality = High         # Automatic, Fast, High or Uncompressed
maxSize = 2048         # the largest side in the package; 0 keeps the source size
```

**Leaving out the originals.** Your models and images are packaged as Hephaestus assets. By default the original files ship too, because a game module or plugin might open them directly. If yours don't, turn on **Leave Out Imported Sources** under **Project Settings > Build**: the originals stay in your project but not in the game, and the package gets much smaller. List anything that must still ship under **Runtime Files**, either files or folders ending in `/`. Then test the package once on a computer, or in a folder, that doesn't have your project.

Only builds from the editor compress textures. The command-line tool warns that it can't, and those packages load the source textures the old way.

## Loading

A packaged game loads models, textures and skies on background threads and uploads them a little each frame, so loading never freezes the picture. When a scene starts it waits behind a black screen (or, on a scene change, the last picture) until what it shows is loaded and its scripts have started; then its game time, timelines and music begin. A cinematic's next scene is prepared while the cinematic plays.

## Platforms

Packaging from the Windows editor makes **Windows 64 bit** games. The macOS editor packages a Mac `.app`, but as mentioned in [Installing Hephaestus](installing.md), macOS is newer, less tested and has no sound yet. Linux, consoles and mobile aren't supported.

## The licence in plain English

Hephaestus is **source available**, not open source. This is just a friendly summary. `LICENSE.md` in the install folder is what actually counts, so please read it before you sell anything.

- **You can make and sell games with it**, including commercial ones, and you own what you make.
- **It's royalty free until a game earns US$1,000,000** in lifetime gross revenue. Past that it's 5% of gross revenue above the first million. You need to let us know within 30 days of the end of the quarter you cross that line.
- **Your game can include the engine runtime** that packaging puts in it. It can't include the engine's source code, or the editor and tools.
- **Mod tools are allowed.** You can give players the editor, for free, so they can make mods for *your* game. The licence lists the conditions.
- **You can't use Hephaestus to make a competing engine or editor**, or redistribute or sell the engine itself without permission.

Packaging copies `ThirdPartyNotices.txt` into your game automatically, which covers the open source libraries Hephaestus uses. Keep it with your game.


## Upscaling

**Project defaults.** Project Settings → Rendering sets what a new player starts with: Upscaling (resolution mode), Upscaler, Target Frame Rate and Dynamic Resolution Minimum and Maximum. Builds write them to the package's game.ini `[Graphics]` section. In the editor, the viewport's quality menu has **Resolution in Play** and **Upscaler in Play** to preview any combination in Play; an upscaler this machine cannot run is greyed out with the reason.

**Players.** Every packaged game has a graphics screen: bind an input action named `GraphicsSettings` (or call Lua `Graphics.openSettings()` from a menu button) and players can change visual quality, resolution, upscaler and the dynamic resolution target and minimum with keyboard, mouse or gamepad. Only upscalers the machine can run are offered. Each change takes effect at once and is saved to the player's graphics.ini, which then overrides the project defaults.

The player's graphics.ini (next to the quality tier) can also say `upscaling = <mode>` and `target_fps = <n>`. Modes: `Native` (full size, as before), `NativeAA` (full size with temporal anti-aliasing), `Quality`, `Balanced` and `Performance` (the scene drawn at 67%, 58% or 50% of each side and upscaled over frames), and `Dynamic` (between `dynamic_min` and `dynamic_max` percent of each side, 50 and 100 by default, holding the target frame rate). While the scene is drawn smaller, textures are sampled at the sharpness of the full-size picture. `upscaler = <name>` picks what makes the full-size picture: `Engine` (the engine's own temporal upscaler, the default), `FSR1` (AMD FSR 1: spatial, sharp and cheap, without temporal anti-aliasing; only when the scene is drawn smaller) or `FSR3` (AMD FSR 3.1: temporal, also as native anti-aliasing with `NativeAA`). FSR 3.1 needs AMD's `amd_fidelityfx_vk.dll`, which Windows packages ship beside the game; where it cannot run the engine's upscaler is used and the log says so. Game menus set it with Lua `Graphics.setUpscaling(mode, targetFps, upscaler)`, which saves it; `Graphics.getUpscaling()` returns the mode, the target, the current scale, the drawn size, the upscaler in use and whether FSR 3.1 is available (hide it when not). `--upscaling <mode>` and `--upscaler <name>` override them for one run (benchmarks). For measurements and offline renders the player also takes `--lod-error <pixels>` (automatic decimation's threshold; 0 draws original geometry), `--no-batching`, `--capture <seconds> <png>` and `--export <dir>` with `--export-fps` and `--export-supersample` (every frame as a PNG; run `--help` for the list). Upscaling applies in Play and in packaged games, not in the editor's own viewport. A camera with a physical lens can turn on **Depth of Field** and **Motion Blur** in the Inspector.

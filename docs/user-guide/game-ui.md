---
title: Game UI
description: Building menus and HUDs in the UI Editor, showing them from Lua and wiring up buttons.
order: 14
---

# Game UI

Menus, HUDs, health bars, pause screens: all of that is built with **HephaestusUI**. You lay a screen out visually in the **UI Editor**, it's saved as a `.hui` file and a Lua script shows it and makes the buttons do things. Layout in one place, logic in another, which keeps both easier to change.

## The UI Editor

Create a layout with **New UI File** in the Content Browser (they live in `assets/ui/`), then double click it.

- **Palette** on the left has the widgets: **Panel**, **Label**, **Button**, **Image**, **Vertical Stack**, **Horizontal Stack** and **Grid**. Double click one to add it to the selected container.
- **Hierarchy** shows the widget tree. Stacks and grids lay out their children for you, so you don't have to position every button by hand.
- **The canvas** in the middle, with snapping to a grid and to guides, plus zoom and a preview resolution so you can check how it looks on different screens.
- **Details** on the right edits the selected widget: its **ID**, position and size, **Anchor** (which corner or edge it sticks to when the screen size changes), alignment, colours, text, font size, corner radius, opacity and a separate look for **Hovered** and **Pressed** buttons.
- **Arrange** has z order and grouping (`Ctrl+G` to group). `Ctrl+D` duplicates, arrow keys nudge.
- **Preview** lets you interact with the UI as it'll run.
- The **Controller** field under the canvas links a Lua script to this layout.

**Give every widget your script needs to touch a clear ID**, like `HealthText` or `StartButton`. That's how your script finds it.

## Showing UI from a script

Use `display.ui` with the path to the layout. You get back a handle, or `nil` and an error message:

```lua
local hud

function onAwake()
    local err
    hud, err = display.ui("assets/ui/Hud.hui")
    if not hud then
        print("Couldn't show the HUD: " .. tostring(err))
    end
end

function onDestroy()
    destroy.ui(hud)
end
```

If the layout has a controller script, it loads automatically. Showing the same layout twice replaces the first one rather than stacking two copies. `destroy.ui("current")` removes the most recently shown UI and `destroy.ui("all")` clears everything. Any UI still on screen is cleaned up when you stop playing.

## Talking to widgets

Look widgets up by their ID with `UI.getWidget`, then change them or react to them:

```lua
local hud = display.ui("assets/ui/Hud.hui")
local healthText = UI.getWidget(hud, "HealthText")
local startButton = UI.getWidget(hud, "StartButton")

UI.setText(healthText, "Health: 100")

UI.setOnClick(startButton, function()
    destroy.ui(hud)
    UI.setCursorMode(CursorMode.Game)
end)

UI.setOnHover(startButton, function(isHovered)
    UI.setFontBold(startButton, isHovered)
end)
```

There's a whole set of `UI.set...` functions for visibility, colours, fonts, sizes and layout, and you can even build screens entirely from code with `UI.createScreen`, `UI.createPanel`, `UI.createButton` and friends. They're all in the [Lua API reference](lua-api.md#ui).

### Shapes

A **Path** widget fills any outline with a colour: elbows, bars with rounded or angled ends, brackets and other shapes a rounded rectangle can't make. Give it one or more closed outlines as lists of points in the widget's own units (0, 0 is its top-left corner); each can be concave and wound either way, but shouldn't cross itself. Curves are drawn as many short straight sides, so flatten arcs into points first. Edges are smoothed like panel corners.

```lua
local shape = UI.createPath(UI.getRoot(screen))
UI.setPosition(shape, 100, 100)
UI.setSize(shape, 100, 100)
UI.setBackgroundColor(shape, 1.0, 0.6, 0.2)
-- An L: one outline as x1, y1, x2, y2, ...
UI.setPathContours(shape, {{0, 0, 100, 0, 100, 30, 30, 30, 30, 100, 0, 100}})
```

Several outlines in one path are separate filled shapes; where they overlap they don't cut holes in each other. For holes (a ring, a dial, a letter O), set the fill rule as SVG does: `UI.setPathFillRule(shape, "evenodd")` makes an outline inside another a hole and one inside that hole filled again; `"nonzero"` cuts a hole only where the inner outline winds the other way. With either rule outlines may nest but shouldn't cross; `"union"` puts the default back. The outlines are triangulated once when you set them, so changing colour, opacity or position every frame costs nothing extra. Paths are made from scripts; the UI Editor doesn't have them yet.

### Fonts

Each text can use its own font file from your project: `UI.setFontFamily(label, "fonts/Panel.ttf")` finds `assets/fonts/Panel.ttf` (or give a path from the project root, or a family name such as `"Roboto"`). `UI.setLetterSpacing(label, 2)` spreads the letters by 2 units each, and a negative number tightens them, which suits wide, all-capitals labels. Style tables take `fontFamily` and `letterSpacing` too, and `UI.measureText` takes the spacing as its fifth argument so you can size panels around spaced labels.

### UI on surfaces

A screen can be drawn off-screen into an image instead of onto the view: a control panel on a console, a sign, a monitor in the scene. `UI.setScreenRenderTarget(screen, imageId, width, height, everyFrame)` draws the screen into a `width` x `height` pixel image (up to 4096) named `imageId`, laying it out one unit per pixel. Use that name as a material's base colour or emissive texture path to put the picture on a mesh, or as an Image widget's image to show it in other UI.

```lua
local panel = UI.createScreen("ConsolePanel")
-- ... build it on UI.getRoot(panel) as usual, in a 512 x 256 layout ...
UI.setScreenRenderTarget(panel, "ui:console", 512, 256, false)
-- a material with emissiveTexturePath = "ui:console" now glows with the panel
```

With `everyFrame` true the image follows the screen every frame (animated readouts). With false it's drawn once, and again each time you call `UI.setScreenRenderTarget` with the same arguments, which costs nothing between changes. Calling it with an empty name puts the screen back on the view. A screen drawn into an image takes no mouse input, and its transparent parts are black on a material (the colours are premultiplied by their transparency). Game modules can also save the image as a PNG or read its pixels back (see [C++ scripting](cpp-api.md)).

Remember to free the mouse with `UI.setCursorMode(CursorMode.UI)` when a menu opens, and capture it again with `CursorMode.Game` when it closes.

## What's not there yet

An Image widget's image can be an image file (under `assets`, under the project, or an absolute path). The game keeps up to 256 image files loaded at once; past that the ones drawn longest ago are dropped and read from disk again when they are next shown, so a long list of pictures works but scrolling back to one costs a load.

HephaestusUI covers panels, text, buttons, images, filled shapes, stacks and grids. Shapes and screens drawn into images are set up from scripts only: the UI Editor and `.hui` files don't have them yet, and a screen drawn into an image can't be clicked. It doesn't have text input fields, sliders, checkboxes, scrolling lists or keyboard and gamepad navigation between buttons yet, so menus are mouse driven for now.

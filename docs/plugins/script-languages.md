# Scripting language plugins

Lua is built into the engine and stays the default. Any other language (C, C++, C#, Python, JavaScript, ...) can be added by a plugin that implements the plain C interface in [ScriptLanguageAPI.h](../../engine/PluginAPI/ScriptLanguageAPI.h). Because the interface is C, the plugin can be written in anything that can export a C function, and it can embed whatever runtime the language needs.

## How a script picks its language

Scripts are attached with the same Script component Lua uses (`LuaScriptComponent`, saved as `"LuaScript"` in scenes and prefabs), or as a Character component's controller script. The file extension decides who runs it:

- a file whose extension a plugin language registered (for example `.py`) runs in that language;
- every other file, and embedded source, stays with Lua.

Per-entity variables set in the inspector are passed to the script when it loads. If the language implements `describeFields`, the inspector lists that script's fields the same way it lists a Lua script's `Expose` fields.

## Shipping a language

A language is a Qt-free shared library named by the manifest's `runtimeEntry` (see [plugin-manifest.md](plugin-manifest.md)). It exports one function:

```c
#include "PluginAPI/ScriptLanguageAPI.h"

static const HPScriptLanguage g_python = {
    sizeof(HPScriptLanguage), HP_SCRIPT_LANGUAGE_API_VERSION,
    "python", "Python", ".py",
    CreateRuntime, DestroyRuntime, CreateInstance, DestroyInstance,
    Awake, Update, LateUpdate, Contact, Call, DescribeFields
};
static const HPScriptLanguage* const g_languages[] = { &g_python };

HP_SCRIPT_LANGUAGE_EXPORT const HPScriptLanguage* const*
HP_GetScriptLanguages(uint32_t hostApiVersion, uint32_t* count) {
    if (hostApiVersion != HP_SCRIPT_LANGUAGE_API_VERSION) return NULL;
    *count = 1;
    return g_languages;
}
```

The editor loads the module when the plugin is enabled. Packaged games copy the module's folder into `Plugins/<id>/` and load it at startup, so `HEPHAESTUS_GAME_SCRIPTING` covers plugin languages as well as Lua. A plugin can have only a `runtimeEntry`, or both an editor `entry` and a `runtimeEntry`.

A language cannot use the id `lua`, claim `.lua`, or claim an extension another language already registered. Registration errors mark the plugin as failed in the Plugin Manager.

## Syntax highlighting

The editor's Code panel (Programmer mode) highlights a file with the syntax table of the language that claims its extension. Set `syntax` on your `HPScriptLanguage` to an `HPSyntax`, or leave it `NULL` for plain text. Built-in Lua supplies its table the same way.

```c
static const HPSyntaxRule g_rules[] = {
    { HP_SYNTAX_KEYWORD, "\\b(?:def|class|return|if|else|for|while|import)\\b" },
    { HP_SYNTAX_FUNCTION, "\\b[A-Za-z_]\\w*(?=\\s*\\()" },
    { HP_SYNTAX_NUMBER, "\\b\\d+(?:\\.\\d*)?\\b" },
    { HP_SYNTAX_STRING, "\"(?:[^\"\\\\]|\\\\.)*\"" },
    { HP_SYNTAX_COMMENT, "#.*" }
};
static const HPSyntaxBlock g_blocks[] = {
    { HP_SYNTAX_STRING, "\"\"\"", "\"\"\"" }
};
static const HPSyntax g_syntax = { g_rules, 5, g_blocks, 1, "#" };
```

- Patterns are Perl-compatible regular expressions (PCRE2), matched within one line.
- Each line is scanned left to right. The earliest match wins, a tie goes to the rule listed first, and scanning resumes after the match, so `#` inside a string stays part of the string.
- A block (`HPSyntaxBlock`) starts at `startPattern` and runs, across lines if needed, to the next `endPattern`.
- Styles are roles (`HP_SYNTAX_KEYWORD`, `TYPE`, `FUNCTION`, `STRING`, `NUMBER`, `COMMENT`); the editor theme picks the colours.
- An invalid pattern is skipped and reported in the Output log.
- `lineComment` is what Toggle Comment (Ctrl+/) adds and removes; `NULL` turns it off.
- Script errors that name a file as `path:line:` in the Console underline that line in the editor, and double-clicking the Console entry opens it. Write your runtime's errors in that form to get the same.

### Completion and hover

Two optional callbacks give your language autocomplete and hover documentation in the Code panel:

```c
static int32_t Complete(const char* path, const char* source, uint32_t line, uint32_t column,
                        HPCompletionCallback callback, void* user) {
    callback(user, "spawn", HP_COMPLETION_FUNCTION, "Scene");
    return 1;
}
static size_t Hover(const char* path, const char* source, uint32_t line, uint32_t column,
                    char* buffer, size_t bufferSize) {
    const char* text = "spawn(prefab) creates an entity";
    const size_t size = strlen(text) + 1;
    if (bufferSize >= size) memcpy(buffer, text, size);
    return size;
}
```

- Both receive the whole file as the editor has it, including unsaved edits. `line` and `column` are 1-based; the column counts bytes of that line's UTF-8 text.
- `complete` lists every candidate for the position. The editor filters them by the word being typed. Typing two letters, `.` or `:` opens the list, and so does Ctrl+Space.
- `hover` follows the same buffer convention as `getEntityName`: return the length including the terminator, and the editor calls again with a buffer that size.
- Without `complete`, the editor offers the words already in the file. Lua's completion lists keywords, the engine API (read from the functions the engine registers, so it stays current), and the file's own locals and functions.

The debugger (breakpoints, stepping, call stack, locals and watches) works with Lua only.

`syntax`, `complete` and `hover` were added after the first release. Modules built before them still load, with their files shown as plain text and no language services.

### New script template

Set `newScriptTemplate` to the contents of a new file and the Content Browser's create menu gets **New `<displayName>` Script**, which writes a file with your first extension. Every `$NAME` in the template becomes the name the user typed; the editor only accepts names that are identifiers (letters, digits and `_`, not starting with a digit), so the name can be used as a class name.

## Packaging

When a game is packaged, the packager loads each enabled plugin's `runtimeEntry` module (the copy built beside the player, or the plugin's own, never the staged one). Once everything is staged, it calls `packageScript` once for every file whose extension the language claims under the package's `assets` and `scripts` folders and every enabled plugin's staged content folder:

```c
static int32_t PackageScript(const char* projectRoot, const char* scriptPath, const char* packageRoot,
                             char* error, size_t errorSize);
```

`scriptPath` is the staged copy of the script inside `packageRoot`, so what you prepare always matches the source that ships, and `projectRoot` is the project being packaged, for caches. `packageRoot` is the staged game's root, which the packaged game sees as its project root (`getProjectRoot`). Write anything the script needs at runtime under `packageRoot`, such as compiled code. Return 0 with a message in `error` to fail the package; the message appears in the build's problems. A module that exists but cannot be loaded fails the package with `PACKAGE_PLUGIN_RUNTIME_LOAD_FAILED`. Leave `packageScript` `NULL` when the source file is all a script needs. The packager runs in the editor and in `HephaestusBuild`, so the callback must not rely on a play session.

## Lifecycle

All calls happen on the gameplay thread, after Lua each frame:

| Callback | When |
| --- | --- |
| `createRuntime` / `destroyRuntime` | First script of the language in a play session / when play stops or the scene reloads |
| `createInstance` / `destroyInstance` | A script is attached, re-enabled, or its file changes on disk / it is removed, disabled, reloaded, or play stops. Run the script's own teardown in `destroyInstance`. |
| `awake` | Once, before the instance's first update |
| `update`, `lateUpdate` | Every frame, around physics, in the same order as Lua |
| `contact` | Trigger and collision events for the entity |
| `animationFinished` | A non-looping clip of the entity's character finished (Lua's `onAnimationFinished`) |
| `call` | Another script called a function on this entity |
| `describeFields` | The editor inspects the script file; no runtime exists |

A script that fails to load is reported once in the Output log and retried when its file changes.

## Engine services

`createRuntime` receives an `HPScriptHostAPI` table. The first release had logging, finding entities, entity names, transform get/set (radians for rotation), named input actions and axes and `callEntityFunction`. The table now also has `getProjectRoot` (the project folder in the editor, the game's root when packaged) and a member for every Lua engine function: time and quit, entity names and components, prefab spawning (`instantiatePrefab`, with Inspector overrides), deferred `destroyEntity`, `reloadScene`, mesh visibility, raw keys, mouse, gamepad and cursor mode, the script view camera, camera components and lenses, the engine's graphics settings screen (`graphicsOpenSettings`), physics bodies and `raycast`, character controllers, animation and sockets, audio, and game UI. UI screens and widgets are the same handles Lua's `UI` table uses; `uiSet` takes an `HPUIProperty` and an `HPValue` for every `UI.set*` function, and `uiSetOnClick` / `uiSetOnHover` name a script function on an entity, which the host calls through `callEntityFunction`, so a button reaches a script in any language. Each is commented in `ScriptLanguageAPI.h` with how it differs from Lua, if at all. The Lua and plugin paths share one implementation for anything with logic in it (spawning, deferred destroy, active cameras, sockets, cursor mode), so they behave the same.

Members take the entity they act on, where Lua's global tables act on the calling script's entity. Functions that return a list (`findEntitiesWithPrefix`, `findCameras`) write up to `capacity` ids and return how many exist; functions that return a string use the `getEntityName` buffer convention. Destroys requested during `update` happen after every plugin script's update, as Lua's do after `onUpdate`. `callEntityFunction` reaches the script on any entity, Lua included, and Lua's `entity:Call(name, ...)` reaches plugin scripts, so languages can be mixed in one game. Values crossing languages are nil, bool, number, string, and 2–4 component vectors.

New services are only appended to the table. Check `structSize` before using a member newer than the version you built against.

## Not covered yet

- There are no separate enable and disable callbacks. As in Lua, switching a script off destroys it, so run `onEnable` after `awake` and `onDisable` in `destroyInstance`, the way the C++ plugin does.
- Languages stay registered until the editor restarts, even if their plugin is disabled.

`engine/Tests/ScriptLanguageTestPlugin.c` is a complete minimal language written in C, used by `ScriptLanguagePluginTests` and `PackageLayoutTests`. `Plugins/CppScripting` is a full first-party language: it compiles each `.cpp` script into a DLL with the user's Visual Studio and implements every optional callback.

## Game modules

A runtime module can also export native game modules: gameplay code that runs for the whole play session rather than per entity. See [GameModuleAPI.h](../../engine/PluginAPI/GameModuleAPI.h).

```c
static const HPGameModule g_game = {
    sizeof(HPGameModule), HP_GAME_MODULE_API_VERSION,
    "com.example.mygame", "My Game", BeginPlay, Update, EndPlay
};
static const HPGameModule* const g_games[] = { &g_game };

HP_SCRIPT_LANGUAGE_EXPORT const HPGameModule* const*
HP_GetGameModules(uint32_t hostApiVersion, uint32_t* count) {
    if (hostApiVersion != HP_GAME_MODULE_API_VERSION) return NULL;
    *count = 1;
    return g_games;
}
```

`BeginPlay` receives the `HPScriptHostAPI` table and returns the module's session state (or `NULL` to sit the session out). `Update` runs once per frame before any script, and `EndPlay` runs when play stops, in reverse start order. A module may export languages, game modules or both; it fails to load only when it exports neither.

Game modules, like scripts, can mount read only ZIP or PK3 archives with `archiveMount` and read their files with `archiveReadFile`. Mounted files share one namespace that ignores case, a later mount wins for the same path, and every mount is removed when play stops. A game that reads content the player owns (an install folder outside the project) mounts it this way at runtime, so it is never packaged.

`imageDecode` (appended; check `structSize`) decodes an image file held in memory to RGBA8, for a module that reads a game's own texture formats: CRN (crunch), DDS (BC1 to BC5, BC7, 32-bit RGBA or BGRA) and what `stb_image` reads (PNG, JPEG, TGA, BMP, PSD, GIF). Only the top level is decoded and channels come out as stored, so a module unswizzles formats such as DXT5 xGxR itself. A module that wants the image on a mesh writes it out (a TGA or PNG in its cache) and names it in a `.hematerial`. The decoder is `Hephaestus::DecodeImageToRgba8` (`engine/Assets/ImageDecode.h`), with crunch's `crn_decomp.h` vendored in `extern/crunch`.

`meshCreate` builds an entity from triangle sections (`HPMeshSection`, one material slot each, counter-clockwise front faces, positions in metres). Its GPU buffers are freed when play stops, together with the session's archives.

`meshUpdate` replaces that mesh's geometry, for animation: pass the same number of sections (their vertex and index counts may change); a section with a material changes that slot's material (a NULL one keeps it), and its bounds follow the new vertices. Uploads go to host visible buffers and never wait on the GPU, so a module can pose a model each frame.

`meshSetViewModel` makes such a mesh a first-person view model: its position, rotation and scale are then in the view's frame (+X forward, +Y up, +Z right, metres), it draws in front of the world in play and casts no shadows. It follows the active camera entity, or the view camera the module drives when no entity has a camera. Pass 0 to make it an ordinary mesh again.

`videoPlay` plays a video file (absolute, or relative to the project root) with its sound, for cutscenes. Each new frame becomes the image named by its `imageId`, so a UI image created with that image id (for example with `uiCreateWidget(..., HP_UI_IMAGE, imageId)` and scale mode `fit`) shows it, in packaged games and Editor Play. Call `videoUpdate` every frame while it plays; it returns 0 once the video has ended or failed, and `videoStop` then frees it and its image. Playing videos stop with play. Windows plays them through Media Foundation (MP4 with H.264 and AAC, and other formats Windows decodes); other platforms have no video backend yet, so `videoPlay` returns 0 there.

`getKeyValues` copies an entity's Key Values component (string pairs you edit in the Inspector's Key Values table) into a buffer as key, NUL, value, NUL, and so on, ending with one more NUL, in the component's order. It returns the size that takes, so call it with a buffer size of 0 first to size the buffer; it returns 0 when the entity has no Key Values component. A game module can keep per-entity settings there, such as the keys of a level entity it imported into the scene.

`audioGetLevel` returns how loud a sound started with `audioPlay` is at its playback position, from 0 to 1 (the peak of 20 ms of the file there), or 0 when it is not playing. Use it to move a talking character's mouth with its voice. The first call for a file decodes it once to build its level envelope.

`uiGetLayoutSize` reports the game UI's size in layout units (1080 tall in games, as wide as the window's shape makes it), so a module can lay its menus out for any aspect ratio, and `uiGetMousePosition` reports the mouse in the same units, for hit testing the widgets a module places with `uiSet`.

`viewCameraSetFieldOfView` and `viewCameraGetFieldOfView` set and read the view camera's vertical field of view in degrees, for a module that drives the view camera with no Camera entity (where `setCameraLens` has no lens to change).

`renderTargetSet` asks for a render target: an off-screen image of the given size, drawn every frame from a camera at `eye` looking at `target` (engine units, +Y up, vertical field of view in degrees) over a transparent background. `meshSetRenderTarget` sends a mesh made by `meshCreate` into it: the mesh is then drawn there, unlit (its material's layers or albedo texture), and no longer in the view, its shadows or editor picking. A UI image whose image id is the target's shows it, so a 3D model can sit on top of the UI, such as a talking head in a subtitle box. The image is one frame behind the world, and targets are removed when play stops; a size of 0 removes one sooner.

`timelinePlay`, `timelineStop`, `timelineGetTime` and `timelineIsPlaying` drive an entity's Timeline component, as Lua's `Timeline` table does; `timelineControl` (appended; check `structSize`) pauses, resumes, seeks and skips one, and with `HP_TIMELINE_CINEMATIC_ACTIVE` says whether a cinematic holds the screen, so a module can keep its menus and HUD out of the way: play from a time (firing the keys at that time too), stop, and read its time and whether it plays. Event keys on a timeline call the named function, with no arguments, on the target entity's script, a game module's script included.

`animationRegisterProperty` adds a property that timelines and sequences can key, listed beside the engine's own (`animation.list_properties` shows both). Give it a component group and a path (`"Warp"` and `"factor"` make `Warp.factor`), a kind (`HP_ANIM_FLOAT` to `HP_ANIM_COLOUR4` animate with one curve per channel; `HP_ANIM_BOOL` and `HP_ANIM_INT` change at keys), an optional unit and range, and `get` and `set` callbacks that read and write up to four floats for an entity. The callbacks run on the gameplay thread until the play session ends, when the property is removed; register it again in the next `beginPlay`. A component and path the engine (or another module) already defines is refused.

`screenshotSave` asks for a picture of the next finished frame (the view with its UI) as a PNG at a path, scaled down to at most a width; it is written a frame or two later, and not at all without a window. Take it before a menu draws over the view, such as on the frame a pause menu opens.

Hiding a mesh with `setMeshVisible` turns off the colliders these calls gave it until it is shown again. `colliderAddMesh` gives an entity one static triangle-mesh collider (points in its local space, metres, three indices per triangle) that goes with it, like `colliderAddConvexHulls` but one body however many triangles: use it for a whole level. `bodyCreateSphere` makes an entity with a dynamic sphere body at a point, already moving, with its mass, bounce (restitution) and friction; it simulates from the next physics step under the engine's gravity, so read it back each frame with `getPosition`, `getRotation` and `getLinearVelocity`, and remove it with `destroyEntity`.

`audioSetPosition` makes a sound started with `audioPlay` 3D at a point in metres: louder near it, panned to its side and duller far off, at full volume inside `minDistance` and silent at `maxDistance` (0 or less keeps the sound's own). `audioSetListener` places the ears for a module that drives the view itself; an active Camera entity moves them back each frame.

`viewRay` and `meshRaycast` (appended; check `structSize`) pick meshes with the mouse. `viewRay` gives the ray from the active view's camera through layout point (x, y), the units `uiGetMousePosition` reports, starting on the near plane with a unit direction; it returns 0 with no view (a server, or no camera). `meshRaycast` casts a world ray at a mesh made by `meshCreate` and fills an `HPMeshHit` for the nearest triangle within `maxDistance`, either side: the world point, the face's world normal, the distance along the ray, the section and the triangle within it (index count / 3 order), the barycentric coordinates of corners 1 and 2, and the interpolated UV. It follows the entity's transform and the mesh's latest `meshUpdate`. To do this, the host keeps a copy of each runtime mesh's triangles (about 60 bytes a triangle) until play stops, and builds a BVH over it on the first cast after each change.

`meshSetBackfaceCulling` draws a mesh made by `meshCreate` with its back faces culled (1) or both sides (0, the default), for geometry whose source culls them, such as id Tech 3 surfaces not marked two-sided.

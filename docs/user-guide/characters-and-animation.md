---
title: Characters and animation
description: Importing rigged characters, the Character Editor, adding animations and playing them from Lua.
order: 9
---

# Characters and animation

Anything that moves with a skeleton (a hero, an enemy, a dog) is a **character** in Hephaestus. A character is a `.hecharacter` asset that bundles a skinned mesh, its skeleton, its animations, its materials and optionally a little Lua controller that decides which animation plays when.

## Importing a character

In the Content Browser, use **Import Character...** (right click a folder or use the import menu) and pick a `.glb` or `.fbx` file with a skeleton. Mixamo characters work nicely.

The import dialog shows you what it found (bones, mesh parts, animation clips, material slots and any warnings) before anything is written:

- **FBX** files are converted to Hephaestus's axes automatically. Leave the conversion on **Auto** unless your character comes in lying down or the wrong size.
- **Strip bone namespace** tidies names like `mixamorig:Hips` into `Hips`.
- A character made of several skinned meshes (a body and separate armour, say) comes in as one character, as long as they share a skeleton. Don't delete the extra parts in Blender first.
- Give it a name and a folder. Hephaestus won't overwrite an existing character with the same name.

A `.gltf` file with separate `.bin` and image files won't import as a character. Export a single `.glb` instead, or use FBX.

If an animation called **Idle** exists, it becomes the default.

## The Character Editor

Double click a character to open the **Character Editor**. It has its own preview viewport and:

- An **animation library**. **Import Animation** adds clips from other GLB or FBX files (extra Mixamo animations work fine). Name them as you import, and rename them later with `F2`. Organise them into folders.
- A **timeline** for scrubbing through a clip.
- A **skeleton overlay**.
- **Sockets**: named attachment points on bones, for things like a weapon in the right hand. Move them with the gizmo.
- **Materials** grouped by mesh part.
- The character's **controller** script.

`Ctrl+S` saves and the usual undo and redo work.

## Placing a character

Drag the `.hecharacter` into the viewport. In the Inspector's **Character** card you can choose the **Default Animation**, the **Playback Speed**, override materials per slot for just this copy and set the controller script.

The character stays in its rest pose in the editor. Animations play when you press Play.

## Controllers and gameplay scripts

There are two kinds of script on a character, and keeping them apart keeps things tidy:

- **The controller** (set on the Character card, switched on with **Run Controller**) is purely about animation: blending from idle to walk based on speed, playing a hit reaction, that kind of thing. Its Inspector variables show under **Controller Parameters**.
- **Gameplay scripts** are ordinary Lua Script components that decide what the character actually does: chasing the player, taking damage, dying.

They talk to each other with `this:CallController("functionName", ...)`, and both can reach the animator:

```lua
function onAwake()
    local animator = this:GetAnimator()
    animator:Play("Idle")
end

function startWalking()
    this:GetAnimator():CrossFade("Walk", 0.25)
end

function onAnimationFinished(clipId)
    if clipId == "Attack" then
        this:GetAnimator():CrossFade("Idle", 0.2)
    end
end
```

The animator also has `Pause`, `Resume`, `Stop`, `SetSpeed`, `IsPlaying`, `GetCurrentAnimation`, `GetTime`, `SetTime` and `GetDuration`, and characters have `GetSocket` and `GetSocketLocal` for attaching things to sockets. See the [Lua API reference](lua-api.md#characters-and-animation).

For movement, pair the character with a [Character Controller](physics.md#character-controller) component.

## Animating with the Sequencer

The **Sequencer** (View > Sequencer, and across the bottom in Animation mode) is where you animate. It works on a **Timeline** component: select an object that has one, or select any object and press **Create Sequence**. A Timeline can animate any animatable property of any object: transforms, a light's colour and intensity, a camera's field of view or physical lens (focal length, sensor, aperture, focus distance, shutter angle), an object's material (colour, glow, metallic, roughness, opacity), a particle emitter's rates, sizes and colours, a sound's volume, and the environment's sky and post-processing. Game modules can add their own.

**Length** on the toolbar sets how long the sequence (or the open shot) is; you can also drag the orange end bar in the time ruler. Keys after the end stay but don't play.

### Keying

- **◆ Key** on the Sequencer's toolbar keys the selected object's position, rotation and scale at the playhead. Its arrow keys just the position, rotation or scale, or everything the object already has animated.
- **The diamonds in the Inspector.** Every animatable property has one, wherever it shows: on its component's card, or, for properties no card shows (such as ones a plugin adds), in the **Animatable Properties** card at the bottom of the Inspector. Hollow grey means not animated; an amber outline means animated; solid amber means there is a key at the playhead; red means you changed it and have not keyed the change. Click a diamond to key the current value at the playhead (or remove the key that is there). Keying an object with no sequence open gives it its own Timeline.
- **K** keys the selected object: everything it already has animated, or its transform.
- **The whole transform at once:** the Transform card's top row has one diamond for position, rotation and scale together.
- **Auto Key** (Shift+K) records: while it is on, the Sequencer's border turns red with a RECORDING badge, and every change you make to the selected object, with the gizmo or the Inspector, becomes a key at the playhead once you let go.
- **+ Track** adds a property, an event (a script function to call), an effect (play, stop or burst particles) or a character clip for the selected object.
- **Quick Animate** (the toolbar, or right-click an object in the Hierarchy or the viewport) adds ready-made motion: Fly-by, Orbit, Spin, Bob, Pulse, Fade and Flicker. They are ordinary keys you can then change.

### Four views of the same animation

- **Sequence**: each track as a bar from its first key to its last. Drag a bar to move the track in time; drag an end to stretch or squeeze it.
- **Dope Sheet**: every key as a diamond (a square is a step key, a triangle a linear one). Click or drag across keys to select them, drag to move them (snapped to frames; hold Shift to place them freely), Alt+drag to retime a selection, Ctrl+C and Ctrl+V to copy them to the playhead, Delete to remove them. Double-click a track to key it at that time.
- **Curves**: the values over time. Drag keys in time and value; drag the handles of a selected key to shape the curve. Automatic tangents never overshoot your keys; a handle you drag makes the key's tangent your own, which can overshoot on purpose (Alt+drag breaks the two sides apart). Right-click for interpolation, tangent mode, weighted handles, what the curve does before its first and after its last key (hold, continue, cycle, ping-pong), and Reduce Keys. F frames the curves.
- **Layers**: clips played over the tracks. **Override** blends toward the clip by its weight; **Additive** adds the clip's motion (a bob, a shake) to what the tracks do. Make one from selected tracks, or from a `.heanim` clip.

The track list shows each object with its tracks: **M**ute, **S**olo, **L**ock and a key button on each, and right-click to rename, group, colour or delete a track. A rotation track's menu chooses **Smooth** (the default: the shortest turn between keys, no flips, what you want for a ship banking through a turn) or **Spin** (the angles as typed, so 0 to 720 degrees is two full turns). The Inspector's rotation fields take values past 360 for spins. A position track's menu has **Face the Way It Moves**: the object turns along the path its keys make (its +X forward and kept upright; a camera looks along it), so keyed round a circle it turns with the circle instead of always pointing the same way. It overrides the object's rotation keys and keeps its last heading after the last key.

The key bar at the bottom edits the selected key's time, value and interpolation; **Advanced** shows its tangent mode and slopes.

**Smoothing** smooths a whole track's path between its keys: right-click keys > **Smooth Between Keys...**, or a track > **Smoothing...**. 0 follows the keys, 50 is a smooth curve through every key, 100 moves straight from the first key to the last. The keys are kept, and it works with the keys' own interpolation (Smooth, Linear or Step, from the key menu or key bar). Timelines made with the old Timeline panel keep their smoothing here.

### Reusable clips in a sequence

A **clip** is a piece of animation for one object (and its children) that you can use again: a door opening, a ship's wobble, a light's flicker. In the Sequence view, a **Clips** track shows the clips placed on an object as blocks, beside its key tracks:

- **Make one**: select key tracks of one object and choose **Make Reusable Clip from Selected Tracks** (in **+ Track**, or right-click a track). Save it as a `.heanim` to use it on other objects and in other sequences, or cancel the save to keep it inside this sequence. The motion does not change.
- **Place one**: **+ Track > Clip from File** puts a `.heanim` at the playhead.
- **Arrange**: drag a clip to move it. Drag its left edge to trim where it starts in the clip; drag its right edge to trim or extend it. **Alt+drag** the right edge to retime it (the same part of the clip, faster or slower).
- **Repeat**: right-click > **Repeat to Fill** loops the clip for as long as the block is; dashed lines show where it starts again.
- **Split**: put the playhead over a clip and press **S** (or right-click > Split at Playhead). Both halves play exactly what the one did.
- **Blend**: drag the top corners in to fade a clip in or out. A clip that overlaps an earlier one on the same track cross-fades from it. Right-click to make it **Additive** (adds its motion on top, for a bob or a shake) and to set its **Weight**.

Blending never changes the clip itself, so one clip can be used, trimmed and blended differently in many places.

### Motion: paths, modifiers and recording

- **Paths.** Add a **Path** component to an object (Add Component > Animation): its children, in order, are the path's points, so you place and move them with the gizmo like anything else (the Path card's **Add Point** puts a new one after the last; **Closed Loop** joins the ends). The viewport draws every path.
- **Follow Path.** Select the object, then **+ Track > Motion > Follow Path** and pick the path. The track's curve is progress along the path (0 at the first point, 1 at the last; it starts as the whole path over five seconds, so edit its keys to change the timing, ease in and out, or pause). Travel is at an even speed whatever the spacing of the points. Right-click the track for **Face the Way It Goes**, **Banking** (it leans into turns by how fast it turns, as a craft would), **Look Ahead**, **Offset** (along, up, across), **Loop Around the Path** and **World Space** (off: the path's own space, for paths that move with their parent).
- **Look At** and **Orbit** (in the same menu) turn an object, or a camera, to face another object, or circle it at a radius and height, its curve being the angle in degrees.
- **Chase** (same menu) is a camera rig for a moving object: the camera rides with it at an offset in the object's own frame (behind, above, beside), so it stays behind a ship through every turn, and looks at it (a little ahead of it with Look Ahead). It starts behind and above, sized to the object; **Bank** 0 keeps the horizon level, 1 rolls with the object. Combine it with Follow Path on the ship for a chase through a fly-by.
- **Modifiers.** Right-click a key track > **Modifiers** adds live motion over its keys: **Noise** (random wander, for shake, flicker or drift in water), **Oscillate** (bob, sway, pulse), **Drift** (a steady change per second), **Stepped** (held for each step, for animation on twos) and **Spring** (moves overshoot and settle). The keys stay as keyed. For cameras, **+ Track > Motion > Camera Shake** adds a ready-made shake.
- **Bake to Keys** (track menu) turns modifiers, or a Motion track, into plain keys you can edit, one per frame, matching what played.
- **Motion trail.** With an animated object selected, the viewport draws its path over the sequence, a tick per frame and a larger dot at each key (the ⋯ menu > Show Motion Trail turns it off). Drag a key's dot to reshape the path: it moves across the view and the position key at that time follows when you let go (one undo step). Dots for Follow Path or Orbit motion are not draggable; edit the path instead.
- **Recording.** Select an object and press **⏺ Record**: move it with the gizmo or change its properties while the playhead runs, then press Record again. The take becomes keys, smoothed and thinned to a few (⋯ > Recording Settings sets how much). In Play, Record records gameplay and the keys are written when Play stops. **⋯ > Record Viewport Camera into Selected Camera** lets you fly the viewport and records the camera move. To compose a shot rather than record one, select a camera and press **Pilot** on the viewport bar: the viewport looks through the camera (its lens and roll) and flying the view moves it. With Auto Key on, each move becomes a key when you stop; scrubbing moves the view with the camera. The view shows the frame at the sequence's letterbox, thirds and the title-safe area (**Show > Framing guides while piloting**). Press Pilot again to stop. Each take is one undo step, and only properties that changed get keys.

### Cinematics

A sequence becomes a cinematic with the tracks in **+ Track > Cinematic**. They belong to the sequence rather than to an object, so they are listed together in a **Cinematic** group at the top of the track list:

- **Camera cuts.** Select a camera, put the playhead where the cut goes and choose **Cut to Selected Camera at Playhead** (or **Blend to Selected Camera** to move smoothly from the last view over the seconds you give). From each cut on, the picture comes from that camera. Gameplay cameras are never changed: when the cinematic ends, or before its first cut, the view is the game's again. Cuts are keys, so they move, copy and delete like any other.
- **Sound.** **Sound at Playhead** places a sound file as a block with its waveform. Drag it to move it, drag its left edge to trim where the sound starts, its right edge to shorten it, and the top corners to fade it in and out; S splits it. Right-click for volume, bus, mute, a **subtitle** and **speaker** (shown while it plays, for dialogue) and **Picture Follows This Sound**: with that on, the sequence's clock follows the music, so pictures never drift from it however the frame rate varies.
- **Titles.** **Title at Playhead** puts text on screen. Each title has a style (Title, Subtitle, Credits, Lower third, Caption) that sets where it sits and how big it is, and can be given its own size, place, colour and fades. Titles keep their place and size at any resolution.
- **Shots.** **New Shot at Playhead** makes an empty shot file (in the sequence's frame rate and letterbox), places it and opens it so you can add its cameras and motion. **Shot from File** places another sequence (a `.hesequence`) as a shot: while it plays, its own tracks and cuts play, in its own time, and what it changed is put back when it ends, so lighting or environment changes for one shot stay in that shot. Shots move, trim and split like clips. Right-click > **Takes** keeps alternate versions of a shot and switches between them; **Edit Shot** opens the shot itself in the Sequencer (the sequence menu goes back).
- **Letterbox** (2.39:1 or 1.85:1) puts black bars over the picture while it plays. While editing, the viewport shows the letterbox, the titles and the title-safe and action-safe guides as you scrub.
- **Scene to Load When It Ends** carries a cinematic on into another scene (or into gameplay); **Scene to Load When Skipped** is where a skip goes. A cinematic made of several scenes names the last scene's next scene as every scene's skip scene, so skipping anywhere ends where watching does. While a cinematic plays, the game prepares its next scene (its models, textures and sky load in the background), so the change to it does not wait for loading; the last picture stays on screen for the moment the change takes. A cinematic, its music included, starts only once its scene's models, textures and sky are loaded and its scripts have started, so its first seconds are never skipped or stuttered over.

The Timeline that plays it sets how players meet it (Inspector, or **+ Track > Cinematic**): **Players Watch** ignores gameplay input while it plays; **Players Can Skip** lets Escape, Enter, Space or a gamepad's Start or A (or a `SkipCinematic` input action) skip it; **Play When Entered** starts it the first time something enters the named trigger. Skipping ends the cinematic as watching would: the objects are left as at its end, the sounds stop, the view is given back, and event keys marked **essential** still run (use them for anything the game needs afterwards, such as opening a door); other event keys and effects do not. A long load on one frame holds the picture instead of jumping over what it would have shown, and a master music track is put back to match it.

### Playing and previewing

Scrub the ruler or press Space to play. What you see is a preview: the scene shows the animation at the playhead, but saving writes the scene as you authored it, and **Stop** (Esc) puts everything back. Scrubbing never adds keys and never runs gameplay; event keys only run in Play. Undo and redo cover every Sequencer edit. Audio tracks are heard too: a short snippet under the playhead as you scrub, and the sections in time while previewing.

Shortcuts work while the Sequencer has focus and can be changed (the ⋯ menu > Keyboard Shortcuts): Space play, Esc stop, K key, Shift+K Auto Key, Left and Right frame by frame, [ and ] previous and next key, Home and End, 1 to 4 for the views, F frame, T seconds or frames, Ctrl+Shift+S snapping, Ctrl+D duplicate keys, M marker, S split a clip.

### Reusable animation files

The sequence menu (top left) can **Save as Reusable Asset**: a `.hesequence` (objects bound by name and id, played from any Timeline) or a `.heanim` clip (animates the object it plays on and its children, so one clip suits any object built the same way). **Play an Existing Asset** points a Timeline at one. Every Timeline playing a file plays the same animation; editing it in the Sequencer changes the file, and undo puts the file back. A shared sequence's object can be bound differently in one scene (right-click the object's row > Bind in this scene only). Objects are bound by a stable id, so renaming or moving them keeps their animation; an object that is gone shows in red with a way to bind another.

Timelines made with the old Timeline panel keep playing exactly as before. **Use Sequencer tracks** in the Sequencer moves their tracks into the Sequencer. The old Timeline panel has been replaced by the Sequencer.

### Automation

The same operations are automation tools: `animation.list_properties`, `animation.create`, `animation.get`, `animation.set_key`, `animation.remove_key`, `animation.move_keys`, `animation.set_key_shape`, `animation.copy_keys`, `animation.delete_keys`, `animation.reduce_keys`, `animation.set_track`, `animation.set_layer`, `animation.set_section`, `animation.make_clip`, `animation.edit_time`, `animation.set_markers`, `animation.quick_animate`, `sequence.bind`, `sequence.evaluate`, `sequence.use_asset` and `sequence.convert_timeline`. Cinematics: `sequence.set_cut`, `sequence.set_audio`, `sequence.set_title`, `sequence.set_shot`, `sequence.set_cinematic`, and `sequence.control` (play, pause, resume, seek, skip or stop a Timeline in Play and read what its cinematic shows). Motion: `path.create`, `sequence.set_motion` (follow path, look at, orbit, and baking), `animation.set_modifier` (add, remove, bake) and `animation.apply_take` (a recorded take as keys).

## What's not there yet

Animation today is clip playback with crossfades between two clips. There's no animation graph or state machine editor, no blend spaces, no root motion and no inverse kinematics yet. Your controller script is the state machine for now, which honestly works pretty well for a lot of games.

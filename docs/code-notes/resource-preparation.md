# Resource preparation

How models, textures and skies are loaded without stalling frames, and how a scene is held until it is ready.
Shared by gameplay and cinematics; nothing in it knows about either.

## Pieces

- **`BackgroundJobs`** (`engine/Core/BackgroundJobs.*`): worker threads (hardware threads less one). Jobs run by
  priority, then in order; each has a cancellation token; a job's `done` callback runs on the thread that calls
  `Poll`, so GPU and scene work stays on the main thread. Destroying it cancels queued jobs and waits for running
  ones. Tested in `BackgroundJobsTests`.
- **`EngineFrameRenderer` owns one pool** for the editor's mesh optimisation and for asynchronous resources
  (`SetAsyncResources(true)`, on in packaged games):
  - `RequestStaticMesh(key, file)` returns a handle at once. A worker imports the model (`ModelImporter`) and
    prepares its levels and surface detail from derived data (`PrepareStaticMesh`); the handle is not drawn
    until uploaded. Ray-traced probes skip meshes still loading.
  - Textures (`ensureMaterialTextureSlot`) are decoded on a worker (`VulkanTexture::DecodeFile`); until uploaded a
    material shows its colour.
  - Skies (`requestSky`) are decoded and their irradiance projected on a worker; the previous sky stays until the
    new one is uploaded.
  - `PendingResources()` counts what was asked for and is not ready (failures are not counted, and are logged once).
- **Scheduled uploads.** Finished work is uploaded at the start of a frame (`pollMeshPreparations`) within
  `SetUploadBudgetMs` (4 ms; unlimited while a scene is held). Uploads are recorded into one command buffer
  (`TextureUploadBatch`, also used by `VulkanTexture`) and submitted with a fence before anything in the frame
  reads them; staging buffers are freed when the fence signals. Textures are never committed while a frame is
  being recorded: its descriptor set would not include them.
- **Scene preparation.** `PrepareSceneResources(scene, config, from, budgetMs)` asks for a scene's material
  textures and sky; with a budget it stops and returns where to continue, so a scene prepared ahead is spread over
  frames.

## The game's scene lifecycle (`GameMain.cpp`)

1. Loading a scene requests its meshes (`RequestStaticMesh`) and prepares its textures and sky.
2. The scene is **held**: the simulation does not run and no game time passes (captures and benchmarks are not
   affected). The first scene shows a black frame; a scene change keeps the last picture (nothing is drawn, only
   `PumpResources` uploads).
3. When `PendingResources()` reaches 0 (or after 60 s), one **warm-up** simulation frame runs with
   `SimulationStepContext::holdTimelines`: scripts and game modules start (their first-use loading stays hidden),
   but no Timeline starts, so a cinematic's clock and music do not begin early. One more held frame follows, so
   the first frame shown starts from a normal frame time.
4. While a cinematic plays, `CinematicState::upcomingScene` (its `nextScene`) is read on a worker thread (the
   file and its models' paths), its models are requested, and its materials are prepared a little each frame.
   Changing to it then finds everything loaded; the read file is not read again to check it.
5. Shutdown cancels the workers, submits and waits for recorded uploads, then releases the device.

## Limits and next steps

- The scene changed to is still read again on the main thread (about 100 ms for the Voyager opening's Part 2);
  instantiating the copy read ahead would make cinematic scene changes seamless.
- A skipped cinematic's preloaded next scene stays loaded (and its pending work runs to completion); a memory
  budget with eviction of unused resources is not implemented yet. Meshes are kept for the whole run.
- Prefabs spawned by scripts load asynchronously too and appear when ready.
- The editor keeps synchronous textures and skies (its mesh optimisation uses the shared pool).
- Music resynchronisation (`Timeline`) remains as recovery for stalls this does not prevent.

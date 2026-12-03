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
- **Scenes read ahead** (`engine/Scene/ScenePreparation.*`): `Prepare(file, onRead)` reads a scene on its own worker (one request per file; asking again does nothing), runs `onRead` there (file lookups) and its returned step on the main thread in `Poll`; `Peek` gives the read scene while it is held, `Take` hands it over, `Cancel`/`CancelAll` drop requests (a read in flight is discarded). `Scene::TakeContents` activates it: the running scene takes its entities, name and source file and keeps its own identity, so everything holding the scene stays valid. Not specific to cinematics: any scene change, and later streamed world cells, can use it.
- **Scene preparation.** `PrepareSceneResources(renderer, scene, config, from, budgetMs)` (Runtime, `FrameSceneAdapter.h`) asks for a scene's material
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
   Changing to it activates that copy (`Scene::TakeContents`): the scene is not read again. Any other scene is read once into a separate scene first, so a file that fails leaves the running scene untouched (it used to be read twice).
5. Shutdown cancels the workers, submits and waits for recorded uploads, then releases the device.

## Ownership, lifetimes and requests

- Each kind of resource has one owner that removes duplicate requests by key: the renderer for meshes (scene key), textures (path and colour space) and skies (path); `ScenePreparation` for scenes (file).
- Every request can be cancelled through its job token (`CancelMeshPreparation`, `InvalidateMesh`, `ScenePreparation::Cancel`); results that come back for a cancelled or replaced request are dropped by token.
- Lifetimes today: meshes stay for the run; textures live in a fixed set of slots reused least-recently-used (`lastUsedFrame`); a prepared scene lives until it is taken or cancelled; decoded data waiting for upload is counted in `PendingResources`.
- For M17's memory budgets and eviction, meshes need the same last-used stamp as textures and requests need a group (the scene that asked) so leaving a scene can cancel and release what only it used.

## Limits and next steps

- Game modules re-mount their archives at each scene start; the archive file system keeps what it read (checked against each file's size and time), so that costs about 15 ms instead of 145 ms.
- A skipped cinematic's preloaded next scene stays loaded (and its pending work runs to completion); a memory
  budget with eviction of unused resources is not implemented yet. Meshes are kept for the whole run.
- Prefabs spawned by scripts load asynchronously too and appear when ready.
- The editor keeps synchronous textures and skies (its mesh optimisation uses the shared pool).
- Music resynchronisation (`Timeline`) remains as recovery for stalls this does not prevent.

## Tests

- `BackgroundJobsTests`: priority order, results on the polling thread, cancellation of queued and running jobs, shutdown with work queued.
- `AsyncResourcesTests` (a hidden window and a real device; skipped without Vulkan): duplicate requests, upload within frames, a mesh cancelled while loading, five rounds of a scene read ahead and activated, a cancelled read, a scene that fails to read, and shutdown with 24 loads and a scene read in flight.
- `RuntimeSceneLifecycleTests`: entering and leaving Play five times with a scene activated from a copy read ahead.
- `SequencerUiTests::sceneReplacedUnderTheSequencer`: the Sequencer's scene replaced while it stays open. It exercises the sequence that crashed the editor, but a read of freed memory does not reliably fault, so it also passed before the fix; the editor's open-and-Play cycles (about 1 crash in 6 before, 0 in 14 after) are the evidence for the fix.
- `GameModuleTests`: archives mounted again after `Clear` give the same files, and one changed on disk is read again.

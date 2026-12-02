# Asynchronous resource preparation, 2026-12-02

Measured while building general asynchronous loading (models, textures and skies prepared on worker threads,
uploads scheduled per frame) and cinematic scene preloading.

- Machine: NVIDIA GeForce RTX 5090 (driver 0x98960000, Vulkan 1.4.341, ray queries), Windows 11, 60 Hz display.
- Build: packaged Release of the Elite Force remaster (`HephaestusBuild --config Release`) with the game player
  replaced by each build under test.
- Scene: the Voyager opening blockout, `VoyagerOpening_01` (Part 1, 14 s, a chase camera from 9 s) continuing into
  `VoyagerOpening_02` (Part 2), 1920x1080, High, real time (vsync on), `--benchmark-seconds 24`.
- Figures come from the benchmark summary (first 3 frames left out) and its per-frame CSV.
- Steam Deck: **not measured** (no hardware).

## Results

| Build | First picture after start | Part 1 → Part 2 change | p99 frame ms | Audio drift p95 / max ms | Hitches |
| --- | --- | --- | --- | --- | --- |
| Before (754fa923, sync loading) | 4.9 s first frame* | 600–1,300 ms frozen | 17.2 | – / 131 | 3 |
| Async loading, no warm-up | 1.45 s black, then 300 + 230 ms hitches | 220 ms | 33.0 | – / 90 | 10 |
| + scripts warm up behind the black frame, next scene read on a worker | 1.3 s black | 220 ms (last picture held) | 27.6 | 6.7 / 36 | 12 |
| + uploads batched per frame (no per-upload GPU wait) | 1.3 s black | 220 ms (held) | 17.0 | 6.7 / 23.8 | 4 |
| + quiet per-mesh logging on a scene change | 1.3 s black | 170 ms (held) | 17.2 | 6.7 / 17.9 | 5 |

\* The music started while that frame loaded; 754fa923 puts it back to the picture, which made the start correct
but did not remove the 4.9 s frame. Its 131 ms drift was not attributed then; in
the asynchronous runs the largest drifts fell on the hitches that the upload batching removed.

A fixed-step capture of Part 1 at 3 s matches the synchronous build's (88 dB PSNR, no differing pixels), so the
picture is unchanged.

## Findings

1. **Per-upload GPU waits caused the early-playback hitches.** Each mesh and texture upload submitted its own
   command buffer and waited for the queue to go idle, which also waited for the frame in flight; uploads of the
   next scene during Part 1 produced 40–90 ms frames in the first second. Recording a frame's uploads into one
   command buffer, submitted before the frame with a fence (staging freed when it signals), removed them: p99 went
   from 27.6 to 17.0 ms.
2. **Ray tracing builds its acceleration structures with its own submission**, so the upload batch must be
   submitted before anything in the frame reads new meshes. Submitting it just before the frame's own submit lost
   the device; it is now submitted at the start of the frame, after the uploads.
3. **The 300 ms frame after the scene is ready is the game module starting** (Elite Force mounts its archives and
   loads HUD textures on its first update). It now runs in a warm-up frame behind the black frame, with timelines
   held, so the cinematic's clock and music start on the first frame shown.
4. **Audio drift** (how far the picture's own clock was from the music each frame before following it) is 6.7 ms
   at the 95th percentile, 17.9–36 ms at its largest across runs; the 20 ms target is met at p95 and in the best
   run's maximum. The music cursor moves in the audio device's periods (about 10 ms), so single-frame maxima carry
   that much quantisation.
5. (Superseded by the follow-up below.) **The remaining 170 ms at Part 1 → Part 2** is reading the scene on the main thread (about 100 ms, the copy
   read ahead for preparation is not reused yet) and the game module's per-scene start. The picture is held, not
   black. Making it seamless means instantiating the prepared scene instead of reading it again.
6. **Part 2 → voy1 (gameplay) takes about 520 ms**, outside the cinematic; not investigated here.

## Follow-up: activating the prepared scene

The scene read ahead is now activated as it is (`ScenePreparation`, `Scene::TakeContents`) instead of being read again, and archives mounted again at each scene start reuse what was read before.

| Build | Part 1 → Part 2 change | Frame at the change | p99 frame ms | Audio drift p95 / max ms |
| --- | --- | --- | --- | --- |
| Activation only | 165 ms | 165 ms | 17.18 | 6.71 / 17.79 |
| + archives mounted again from what was read | about 25 ms | 35 ms (one frame missed) | 17.06 | 6.71 / 25.69 |

With the scene no longer read again, the change itself took about 2 ms; the rest was the Elite Force module re-indexing its five BaseEF archives (19,230 files) on its first update in each scene: about 145 ms. Reusing what was read and sorting the file list without a lower-cased copy per comparison brought it to about 15 ms together; how much each change saved was not measured separately. The largest audio drift varies between runs (17.8 to 25.7 ms across the last runs, 6.7 ms at the 95th percentile throughout), so the 20 ms target holds at the 95th percentile but not in every run's maximum.

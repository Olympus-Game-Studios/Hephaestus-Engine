# M1 baselines, 2026-11-30

First measured baselines for the animation, cinematics and adaptive rendering initiative, taken with the game
player's `--benchmark` mode on `feature/rendering-foundations` (after the probe-gi merge, frustum culling and
render statistics).

- Machine: NVIDIA GeForce RTX 5090 (driver 0x98960000, Vulkan 1.4.341, ray queries, 32 GB), Windows 11.
- Builds: packaged Release (`HephaestusBuild --config Release`) of the FPS project and the Elite Force remaster.
- Resolution 1280x800 (the Steam Deck's) unless noted; 30 s of game time per run; the first 3 frames are left
  out of the summaries.
- **Fixed step** runs advance the game 1/60 s per frame with vsync off: they measure cost. **Real time** runs use
  the wall clock with vsync on (60 Hz display): they measure what a player sees.
- Steam Deck: **not measured** (no hardware available on this run).

## Results

| Scene | Tier | Mode | Mean frame ms | p99 ms | Worst ms | 1% low fps | CPU record ms | GPU ms | Draws | Triangles | Culled |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| FPS Redline | High | fixed | 0.59 | 0.94 | 2.61 | 921 | 0.21 | 0.58 | 40 | 480 | 6 |
| FPS Redline 2560x1440 | High | fixed | 1.25 | 1.96 | 2.03 | 502 | 0.23 | 1.22 | | | |
| FPS Redline | High | real time | 16.66 | 17.04 | 33.13 | 55 | 0.27 | 0.71 | | | |
| FPS Redline | Medium | fixed | 0.44 | 0.72 | 1.27 | 1162 | 0.23 | 0.08 | | | |
| FPS Redline | Medium | real time | 16.65 | 17.03 | 33.46 | 55 | 0.25 | 0.09 | | | |
| EF voy1 | High | fixed | 0.55 | 3.49 | 12.55 | 206 | 0.46 | 0.22 | 101 | 86,314 | 47 |
| EF voy1 | Medium | fixed | 0.46 | 2.64 | 10.96 | 294 | 0.38 | 0.04 | 101 | 86,314 | 47 |
| EF voy1 | High | real time | 18.05 | 22.38 | 2152.78 | 5.8 | 8.66 | 0.30 | | | |
| DeltaFlyerLaunch | High | fixed | 1.14 | 2.87 | 4.94 | 296 | 0.82 | 0.98 | 66 | 391,952 | 752 |
| DeltaFlyerLaunch | High | real time | 16.65 | 17.05 | 33.15 | 53 | 0.97 | 0.92 | | | |

Draw, triangle and culled counts are means after frame 100 of the fixed-step runs; the Redline row is one frame
from the editor's `render.stats`. GPU time is the renderer's smoothed per-stage timer total. No scene had point or
spot lights in the lighting UBO, so the 16 + 16 light limit was not reached here.

## Findings

1. **EF voy1 stalls for about 2.15 s around 6.4 s of game time in every real-time run**, and not in fixed-step
   runs. The renderer's own record time on that frame is about 13 ms and it waited 0.2 ms for the GPU, so the
   time is spent outside `RenderFrame` (game module or script work tied to the wall clock). Not yet attributed.
2. **EF voy1 spends 8.7 ms recording each frame in real time but 0.46 ms in fixed-step runs**, on the same scene
   and draw count. Present time is separate (0.03 ms), so this is CPU work inside `RenderFrame` before submit that
   depends on wall-clock time, most likely per-frame texture work for animated materials. It would cost a third of
   a 30 FPS Steam Deck frame on its own. Needs a CPU profile before any fix.
3. GPU cost is tiny on the 5090 in every scene measured (under 1.3 ms even at 2560x1440). These scenes do not
   stress the GPU; the upscaling and geometry milestones need heavier content (the Voyager blockout, the M7
   high-density scene) to show measurable gains.
4. Real-time runs at 60 Hz show one or two doubled frames (33 ms) per 30 s in every scene even when the GPU and
   CPU are idle most of the frame; worth checking against present mode and frame pacing on the Deck.
5. The Medium tier's GPU total (0.04 to 0.09 ms) is lower than the scene pass alone should be; the GPU timer's
   stage marks may not all run on Medium. Check before using Medium GPU numbers.
6. The persistent pipeline cache made no difference to renderer start-up on this machine (about 80 ms either
   way) because the NVIDIA driver keeps its own shader cache.

## After the video fixes (same day)

Findings 1 and 2 were traced with temporary section timers in `RenderFrame` and the HUI renderer.

- **CPU record time:** almost all of it was `VulkanHUIRenderer::ResolveDynamicTexture` uploading each new 1080p
  cutscene frame after `vkQueueWaitIdle` (6 to 8 ms). Video frames are now staged and copied in the frame's own
  command buffer. EF voy1, High, real time: record **8.66 → 2.48 ms**, p95 **20.60 → 16.98 ms**, p99 **22.38 →
  17.61 ms**. Vulkan validation is clean on that path. The remaining ~2.4 ms is mostly copying 8 MB video frames
  twice on the CPU (decoder to `UIDynamicImages`, then to staging).
- **The stall:** it is the gap between the cutscenes st_01 and st_04. About 200 ms of it was the media engine
  shutting down on the main thread when st_01 ended; that now happens on a worker. Worst frame **2152 → 1922 ms**.
  The remaining 1.9 s is spent in the Elite Force game module on the first gameplay frame after st_01 ends,
  before it starts st_04. It is game code, not engine code, and is not yet attributed further.

## Not measured

- Steam Deck (Proton and native) — no hardware.
- Audio synchronisation drift — needs the audio cursor API planned for M2.
- Streaming and pipeline-compile tagging of stalls — the stall above is found, not attributed.
- Editor Play mode (the numbers above are packaged Release only).

# Checking the renderers on another computer

Hephaestus has so far been measured on one graphics card. This package runs the same checks elsewhere and brings back one file. It needs no Vulkan SDK and no internet connection, only a graphics driver and the Microsoft Visual C++ 2015-2022 x64 Redistributable, which most computers with games already have.

## On the other computer

1. Unpack the zip into a folder you can write to. Install the current graphics driver.
2. Close other programs that use the graphics card. On a laptop, plug in the power supply.
3. Open PowerShell in the folder and run `powershell -ExecutionPolicy Bypass -File run.ps1`. It takes about 12 minutes on an RTX 4090 and longer on slower cards, with `-Quick` about 3. Game windows open and close by themselves; leave the mouse alone.
4. Send back `results\<graphics card>.zip`.

With several graphics cards, `-Gpu 1` picks the second. The report lists them under `capabilities.adapters` in `results.json`.

Everything is written inside the folder. The results contain the graphics card, driver, processor, memory size and Windows version. They contain no user or computer name, but the logs of failed runs contain the path of the folder.

## What it checks

| Part | What a problem looks like |
|---|---|
| 1. Pictures of ten scenes with both renderers, with Vulkan and synchronisation validation | A validation message, or a picture unlike the reference |
| 2. The same without ray tracing | As above |
| 3. Every quality profile | As above |
| 4. The engine's upscaler, FSR 1 and FSR 3.1 | As above |
| 5. Frame time, CPU and GPU time and GPU memory | None by itself; compare the columns in `report.md` |
| 6. Start with an empty and a filled pipeline cache | `sceneReadyMs` in `results.json` |
| 7. Three minutes with a moving camera | GPU memory grows by more than 8 MB |
| 8. The engine's own picture tests | A failure. On other cards a picture past the tolerance is only a warning |

**One known message is not counted:** AMD's FSR 3.1 library declares its luma history (`rw_luma_history`) with another format than the image has.

A picture counts as different when more than 2% of its pixels are over 8 of 255 away from the reference, or 1 of 255 on average. **This is a reason to look at it, not proof of a fault:** drivers round differently. On a card without ray queries the Fidelity pictures of parts 1 and 3 differ from the reference as intended, and those of part 2 should match.

`results.json` is the machine-readable result (`runs`, `failures`, `capabilities`, `system`), `report.md` the readable one. A run that stopped early has `complete: false`, and still holds everything measured before.

## Making the package

```
powershell -File tools\gpu_validation\make_package.ps1 -Game <packaged game> -Output <new folder> -NoZip
powershell -File <new folder>\run.ps1 -Reference -Name reference
```

The first line needs a Release package with the benchmark scenes (`Bench_*`, `Move_Mixed_5000`), a Release build of the tests, and the Vulkan SDK for the validation layer. The second records the pictures and times others are compared with, on the computer that made it. Then delete `results` and `work` and zip the folder.

Linux and macOS need a package made there; run it with `pwsh run.ps1`. The pictures are then recorded, not compared. The script has not been run on either.

# A4.1 and A4.2 report: measurements and validation

Recorded 2026-12-21 on the working tree (uncommitted on top of `ea15a53`), against the I1 baseline. The design is in [UNIVERSAL_MATERIALS_A4.md](UNIVERSAL_MATERIALS_A4.md). Hardware: RTX 4090 (driver 621.47), i9-13900KF, Windows 11. Driver and clock settings were not changed. No AMD or Intel GPU was available, so the cross-vendor release gate remains open.

## Summary

- **A4.1 (one material reader):**
  - The editor, the renderer and packaged games now read `.hematerial` files through one reader.
  - Field for field, it returns what both old readers returned for every material file found (repository, benchmark project and real project) and for generated cases.
  - Behaviour differs only on malformed files, as listed in the design.
- **A4.2 (material identity):**
  - Material caches, compiled programs and preview overrides are keyed by `MaterialId`, not component addresses.
  - **Images:** all 87 editor views and sweep steps are pixel-identical to I1.
  - **Cache off vs on:** every comparison is identical.
  - **Validation:** no validation-layer messages, no render scene verify mismatches, no identity growth across scene switches and Play cycles, and no material uploads on unchanged frames.
- **Performance:** GPU work and material work are unchanged.
  - CPU frame time and render scene sync are **3–4% higher in sum, concentrated at 50,000 objects** (up to +10% CPU and +25% sync in Vis_50000 "all").
  - It was isolated to creating one identity per record. Record size and slot size were ruled out.
  - A proposed fix (lazy record identities) is open for review, not implemented.

## Tests

| Suite | Result |
|---|---|
| Release `ctest`, 87 tests (new: `UniversalMaterial`; extended: `RenderMaterialRegistry`) | 87/87 passed |
| Debug `ctest`, 87 tests | 87/87 passed |
| `UniversalMaterial` | Compares the new reader with frozen copies of both old readers:<br>• every `.hematerial` in the repository;<br>• generated cases: every key, empty, four blend modes, model-import style and editor-saved;<br>• malformed values, format versions, writer round trips (including `LoadMaterialAssetCompat`) and path resolution;<br>• the asset library: reload in place, `.hemshader` changes, unreadable, deleted and newer-version files, name fallback, `Clear`, destructor. |
| `UniversalMaterial` with the benchmark project and s1val material folders added | 30 cases, all three readers agree, no warnings |
| `RenderMaterialRegistry`, new `TestMaterialIdentities` | Covers:<br>• store generations, revisions and parents;<br>• record override lifecycle: edit keeps the id with a new revision, then remove, re-add, destroy;<br>• store switch, `Reset`, and the store kept alive by its render scene;<br>• no store gives no id;<br>• equal values under two ids share one entry;<br>• a revision change rebuilds a shared entry;<br>• values without identity are built, not shared. |
| `MaterialCompatibilityRoundtrip` (editor graph load and save through the shared reader) | Passed |

## Performance against I1

Method: as I1.
- Fresh editor per run, immediate present.
- 22 scenes with every waypoint, plus Play of Mixed_5000, Mixed_25000 and Animated; 300 profiled frames per view.
- GPU clocks sampled during every profile window.
- Two separate sessions of three interleaved I1/A4 rounds: six runs per build.
- Data: `build/rendering-baseline/a4/perf`, `a4/perf_d`; full table `a4/perf_report_table.md`.

Selected views; medians of six runs:

| View | CPU frame (ms) | Render scene sync (ms) | Frame interval (ms) | GPU frame (ms) | Material entries uploaded | GPU clock (MHz) I1 / A4 |
|---|---|---|---|---|---|---|
| Static[0] | 0.40 → 0.43 | 0.03 → 0.03 | 0.46 → 0.50 | 0.19 → 0.20 | 0 | 1995 / 2122 |
| Lighting[0] | 0.59 → 0.59 | 0.02 → 0.02 | 0.62 → 0.62 | 0.35 → 0.35 | 0 | 2805 / 2805 |
| Animated[0] | 0.76 → 0.76 | 0.03 → 0.03 | 0.82 → 0.82 | 0.55 → 0.55 | 0 | 2805 / 2790 |
| Transparent[inside] | 0.42 → 0.41 | 0.04 → 0.04 | 0.48 → 0.48 | 0.22 → 0.22 | 0 | 2805 / 2805 |
| Materials_5000[0] | 0.16 → 0.16 | 0.31 → 0.31 | 0.52 → 0.51 | 0.06 → 0.06 | 0 | 2805 / 2805 |
| Unique_1000[0] | 0.44 → 0.47 | 0.06 → 0.06 | 0.52 → 0.56 | 0.20 → 0.20 | 0 | 2805 / 2805 |
| ShadowLights_10000[overview] | 1.65 → 1.67 | 0.72 → 0.74 | 2.44 → 2.47 | 0.86 → 0.86 | 0 | 2805 / 2805 |
| SharedMaterials_25000[all] | 2.00 → 2.03 | 1.69 → 1.69 | 3.80 → 3.83 | 1.68 → 1.68 | 0 | 2805 / 2805 |
| Vis_25000[all] | 2.50 → 2.58 | 2.28 → 2.27 | 4.96 → 4.94 | 1.70 → 1.70 | 0 | 2805 / 2805 |
| Vis_50000[all] | 7.52 → 8.26 | 5.10 → 6.40 | 12.89 → 14.85 | 5.59 → 6.40 | 0 | 1162 / 1028 |
| Vis_50000[half] | 5.33 → 5.83 | 5.02 → 5.32 | 10.60 → 11.62 | 4.42 → 4.87 | 0 | 930 / 848 |
| Outdoor_50000[eye] | 4.73 → 5.04 | 5.33 → 5.57 | 10.38 → 10.89 | 2.17 → 2.14 | 0 | 1155 / 1148 |
| Outdoor_50000[edge] | 7.71 → 7.86 | 5.22 → 5.19 | 13.22 → 13.32 | 4.53 → 4.42 | 0 | 810 / 832 |
| Play Mixed_25000 | 2.50 → 2.57 | 2.99 → 3.06 | 8.92 → 9.05 | 2.71 → 2.70 | 0 | 2025 / 1852 |
| **Sum of all 66 view medians** | **87.4 → 90.4 (+3.5%)** | **82.5 → 85.8 (+4.1%)** | **179.3 → 186.0 (+3.7%)** | **60.1 → 62.4 (+3.8%)** | | |

Reading it:
- **Material work:**
  - 0 entries uploaded and 0 record misses on unchanged frames in every view, for both builds.
  - Material resolve 0.00 ms; upload bytes per view identical.
- **GPU:** where clocks match, GPU frame and per-pass times are identical. The higher GPU sum comes from CPU-bound 50k views, where the GPU drops its clock (1162 → 1028 MHz in Vis_50000 "all"), as the I1 report described.
- **CPU and sync:**
  - The increase sits in the 50k views (mainly Vis_50000 "all" and "half", and Outdoor_50000).
  - Below 10,000 objects views are within noise.
  - Unique_1000 is bimodal (about 0.25 or 0.5 ms) in both builds.

### Where the CPU and sync cost comes from

The brief asked to check whether material comparisons contribute. They do not: sync compares material values exactly as in S4 and I1 (see the design document). Three experimental builds narrowed it down. Each was measured interleaved with I1 and A4.

| Build | Change from A4 | CPU sum | Sync sum | Data |
|---|---|---|---|---|
| A4b | Record `materialId` in a side table; `RenderObject` back to I1's size | 56.94 vs A4 56.62, I1 55.47 | 66.27 vs A4 65.49, I1 63.74 | `a4/layout` (6 scenes + Play, 3 rounds) |
| A4c | `RenderMaterialCache::Slot` back to 16 bytes; ids only for slots with a program | 89.9 vs I1 87.2 (run means; A4 measured 89.1 in the first session) | 85.8 vs I1 83.1 (A4: 84.9) | `a4/perf_c` |
| A4d | Editor synchronizes without a store: no record identities | 89.13 vs A4 91.32, I1 88.44 | 83.67 vs A4 86.99, I1 84.19 | `a4/perf_d` |

What the three builds show:
- Only A4d returns to I1, so the cost comes from creating an identity per record. Nothing reads the store per frame. The A4b and A4c changes were reverted because they cost code and measured nothing.
- The affected views are bimodal in every build. Sync at 50,000 objects is either about 5.0 ms or 5.4–6.6 ms. A4 lands in the slow mode more often:
  - Vis_50000 "all": 8 of 12 A4 runs, 2 of 12 I1 runs, 0 of 3 A4d runs.
- That points at memory placement during record creation rather than extra work. The mechanism is not confirmed.

**Proposed fix (open question 4 in the design):**
- Create a record's `ObjectOverride` identity only when something needs it: a shader override or the program of a translucent draw.
- A record's own copy is always built with the record and never shared by id, so nothing else reads it.
- A4d gives the expected numbers.

### Memory

| Item | I1 → A4 |
|---|---|
| Render scene, Vis_50000 | 48.36 → 48.85 MB (+8 bytes per record for `materialId`, plus capacity rounding) |
| Record material cache, Vis_50000 | 4.00 → 4.40 MB (+8 bytes per slot for the id) |
| `MaterialStore` | 32 bytes per identity plus 4 per free index. Session peak 194 KB in the lifecycle run (largest scene 5,009 identities); about 1.8 MB at 50,000 records |
| Material registry (CPU) and VMA peak | Identical |
| Asset and failed-file caches | Replaced by `MaterialAssetLibrary`, which holds the same per-asset data |

### Scene activation and material loading

- **Scene open:** the time of `scene.open` (sum of 22 medians, six runs) is 3,682 ms for I1 and 3,762 ms for A4.
  - Open times are quantized to the editor's frame ticks (about 15 ms). Both builds sometimes take one tick more.
  - A4 does so more often in five small scenes (Vis_1000, Vis_5000, Vis_10000, Lighting, ShadowTowers: +7 to +15 ms median). The large scenes are equal within noise (Vis_50000: 433 → 436 ms; Outdoor_50000: 442 → 445 ms).
  - The A4d build matches I1, which is consistent with the identity cost above.
- **Material loading and resolution:**
  - Not benchmarked separately: files are read once per version, as before.
  - Steady-state resolve is 0.00 ms in both builds.
  - Material-heavy scenes open in the same time or faster: Materials_2000 44.6 → 40.5 ms, Materials_5000 67.1 → 59.0 ms, SharedMaterials_25000 157.9 → 155.3 ms.
- **Compilation:** shader and graph compilation code is unchanged, so it was not re-measured.

## Compatibility and visual validation

Under `VK_LAYER_KHRONOS_validation` (errors and warnings to file) and `HEPHAESTUS_RENDER_SCENE_VERIFY=1` unless noted. Data: `build/rendering-baseline/a4/{parity,debug,runtime,pick,matpreview}`.

| Check | Result |
|---|---|
| **A4, cache off vs on**, final Release editor:<br>• 20 scenes (Static, Geometry, Lighting, Animated, ShadowLights_10000, ShadowTowers, Vis_5000, Vis_50000, Outdoor_10000, Outdoor_50000, Indoor_5000, Indoor_25000, Transparent, Materials_2000, Static_RT, Lighting_RT, MultiMaterialRuntimeTest, EnvironmentReflectionTest, SharedMaterials_25000, Unique_1000);<br>• every waypoint plus an orthographic top view, and a 24-step sweep;<br>• stepped Play of Animated, Mixed_5000 and Mixed_25000 | **96/96 pixel-identical**; 0 validation messages, 0 verify mismatches, 0 fatal |
| **I1 vs A4** (same tags; I1 captures from the I1 parity run) | **87/87 editor views and sweep steps pixel-identical.** The 9 stepped-Play captures differ by the amounts two sessions of the same build differ (Animated 13–15% of pixels, Mixed 1.8–2.8%), as documented in I1: Play advances in real time before stepping. |
| **Material edits** with the cache off and on, Release:<br>• asset reload (`material.set`);<br>• masked cutoff change;<br>• create and assign;<br>• trash an assigned asset;<br>• per-entity `Material` change on 200 entities | All 7 steps identical off and on; each edit visibly changes the image; 0 validation messages, 0 verify mismatches |
| Transparency, alpha test, material and shader overrides, instancing, directional, point and spot shadows, probe GI scenes and ray tracing | Covered by the scenes above (Transparent, ShadowTowers, SharedMaterials' masked material, MultiMaterialRuntimeTest, Lighting, Static_RT and Lighting_RT) |
| **Lifecycle, Release and Debug:**<br>• 5 cycles over Vis_5000, SharedMaterials_25000, Materials_5000, Unique_1000 and Static;<br>• 10 Play start/stop cycles each in Mixed_5000, Animated and MultiMaterialRuntimeTest | **Identities are identical on every later cycle** for each scene: Materials_5000 5,009, Unique_1000 1,009, Static 410, SharedMaterials 9. Play does not change them (Mixed_5000 4,961 playing and stopped).<br>0 record misses and 0 uploads in steady state. Registry ids stop at 5,010 after the first cycle.<br>Vis_5000: 5,001 identities and 102 entries on first load, 5,009 and 110 after. These are the 8 SharedMaterials asset materials the library keeps (the bounded retention documented in I1). |
| **Debug editor**, validation and verify:<br>• Static, ShadowTowers, Transparent, MultiMaterialRuntimeTest and Lighting (perspective and orthographic);<br>• stepped Play of Animated, then the edit sequence | 21/21 pairs identical off and on (14 views, 3 Play frames, 4 edit steps); each edit changed the image. 0 validation messages, 0 verify mismatches, 0 fatal.<br>As in I1, `asset.trash` exceeded the automation timeout in Debug. The editor, left with an unsaved scene, did not close in 60 s and was stopped by the script. The full sequence passes in Release (row above). |
| **Development and Release packages** (`pkgproj-s4`, `HephaestusBuild`):<br>• each player identical to its build's game executable;<br>• 11 scenes (Static, Animated, Lighting, Transparent, Mixed_5000, Vis_25000, Outdoor_10000, Materials_5000, ShadowTowers, ShadowLights_10000, Geometry), cache off and on, 15 s each, validation and verify | **44/44 runs exit with code 0** (clean shutdown); 0 validation messages, 0 verify mismatches, 0 fatal, 0 `[MaterialAssets]` messages. The Release player's stats in Vis_25000:<br>• cache on: 0 record misses and 0 entries uploaded per frame;<br>• cache off: 25,000 misses;<br>• 25,000 identities either way. |
| **Material Graph preview** (Material Editor on a graph material, s1val project), validation layers | The graph loads through the shared reader with no issues. The preview renders the material (sphere, HDRI lighting), the editor exits with code 0, and there are 0 validation messages. |
| **Selection outlines and mouse picking**, final Release editor under validation:<br>• outlines in Static, Materials_2000 and SharedMaterials_25000, cache off vs on;<br>• real clicks at five positions in Bench_Static | **12/12 outline captures pixel-identical** off and on (select one, select six, move, clear). The same entity is picked at each of the five positions in both modes. 0 validation messages, 0 verify mismatches. |

Not covered in this round: thousands of distinct material assets on disk (the benchmark's 5,000-material scene uses per-entity materials), the GI settle scenes (Static_GI, Lighting_GI, as in I1), undo and redo through the editor UI (covered through component edits and the `RenderMaterialRegistry` lifecycle test), and AMD and Intel GPUs.

## Limitations and open items

- **CPU and sync +3–4% at 50k objects,** from per-record identities; see the proposed fix above. (Approved and implemented as lazy record identities; remeasured in [A4_3_REPORT.md](A4_3_REPORT.md).)
- **Bounded retention:**
  - The asset library keeps every asset loaded in the session, with its identity, until renderer shutdown.
  - The render scene's shared entries for deleted assets stay until the next invalidation.
  - Both are as in I1.
- **Asset reload still advances the global epoch,** and compiled-shader reload still waits for the device. Both are planned for A4.7.
- **Instance and Preview kinds** are defined but nothing produces them yet; A4.3 defines instances.
- **Cross-vendor:** not run (no hardware). This remains a release gate.

**All checkboxes must be ticked before this work is complete.** Only tick an item after implementing and verifying it. On “Continue where you left off.” read this file, inspect git status and recent commits, then resume at the first open item. Record test evidence and remaining limits here. Commit each independently useful change on `native-renderer-optimizations`.

# Native renderer optimizations

Base is main at aeaa370. Preserve GT4's gameplay and visual intent. Keep enhancements optional and respect saved preferences. Keep local game data, captures, saves and machine paths out of Git.

## 2. Establish references first

- [x] Turn the VU1 checker into a failing regression test with coverage and input checks.
- [x] Compare aligned image sequences, including intermediate and reference GS buffers, with difference images and regression thresholds.
- [x] Run deterministic native versus fallback races, compare physics and images, and document how to repeat with PCSX2 references.

## 1. Resource stability

- [x] Protect texture construction and descriptor retirement under pressure. Test restricted capacity.
- [x] Give queued native meshes explicit lifetime protection through upload and drawing. Exercise wrap, stale references and allocation failures.
- [x] Check target reuse, copies, resolution changes and race transitions under GPU load.

## 3. Modularization

- [x] Separate shader sources, resource management and native geometry from frame orchestration.
- [x] Isolate pass optimization and optional presentation effects. Verify the refactor against captured output.

## 4. Rendering commands

- [x] Make draw, shape, copy and combined pass metadata explicit and preserve order across merging and remapping.
- [x] Track resource dependencies and validate transformations against them.
- [x] Capture and replay rendering commands independently of live gameplay, with a round-trip test.

## 5. Fidelity

- [x] Compare and address native interpolation, depth, clipping, reflection, fog and compositing discrepancies. Keep optional lighting separate.
- [x] Provide a faithful fresh configuration and explicit enhancement choices, retaining saved preferences and checking gameplay timing and controls.
- [x] Run final build, regression suite and hardware checks available here. Document outstanding external validation separately.

## Build and verification notes

Use ignored build directories for tests. The user's third_party/gt4-decomp checkout is on a different revision. Use the pinned sources in a private build directory for the game library. Keep the installed game and existing saves untouched.

- Native checker tested with Clang C++20 on Linux (`-fdeclspec -msse4.1 -fno-strict-aliasing`). A local Nürburgring recording from the fallback path yielded 1,598 decoded calls in 25 kinds, 49,460 comparable vertices and zero mismatches. Missing, empty and truncated inputs fail with exit 2. Capture with `GT4_NATIVE=0` since successful native dispatch returns before recording. Use matching process bitness.
- Baseline build exposed stale game objects after the 32 to 64 grid change. The sorter still used a count at offset 256 while the caller wrote offset 512. Rebuild the game with `tools/port_build.py --force` when switching header revisions. The local ignored build/native-study/rebuild.sh uses a private pinned clone and produces base.exe. Do not overwrite that reference with a modified build.
- `python tests/renderer/test_compare.py` passes with Pillow and NumPy. Compare aligned images with `python tools/render_compare.py expected actual build/diff`. Use the same step filenames in each directory. It enforces exact equality unless both tolerances are deliberately selected. Export scene or alpha PNGs from a software PCSX2 state with `tools/pcsx2_gsmem.py` and use `--field 0` for a double-height port capture at the corresponding field.
- `python tools/render_race.py build/pair --disc PATH` uses isolated saves, the automation gate, fixed clock and a skipped countdown to align cameras. A native/native control (add `--baseline EXE`) matched all RGB pixels on Tsukuba at steps 180, 181, 360. Display alpha can retain boot lettering in the masked channel, so report it separately and opt into gating with `--check-alpha`. CPU/native at the same steps had identical 360-frame physics via phys_trace and matching cameras. Mean absolute RGB errors were 0.748, 0.742, 0.663 levels. Exact RGB comparison correctly failed. No actual PS2/PCSX2 race capture is bundled or implied by this comparison.
- Descriptor stress on Tsukuba with UI upscale 3 reached the hard 330-slot limit before a single texture could safely retire. Kept the hard test cap, added a soft trim budget and reserved burst space. Re-tested with GT4_SRV_TRIM=330 GT4_SRV_LIMIT=1024 GT4_UI_UPSCALE=3 GT4_TEX_MB=48. Peak logged pressure was 689 views and the race reached its timed exit. tests/renderer/run.sh exercises slot eligibility.
- Mesh pressure tested with GT4_MESH_MB=1. The tiny ring wrapped repeatedly (over 60 MB uploaded), fell back under pressure and resumed native drawing. GT4_TEST_NO_MESH=1 kept the VU route alive. Both Tsukuba runs reached timed exit with identical 360-frame physics. Host tests cover a pinned page spanning a boundary, a second use, retirement, and wrap. Ordered GPU copies follow recorded draws. Frame-slot fences protect staging memory.
- Live resize stress used a temporary hidden-window test hook in PresenterPump (excluded from the build) and automated hot race switches from Tsukuba through Autumn Ring Mini and back. Captured 12 window images across 640×480, 800×600, 1280×960 and 1920×1058. No rejected whole copies or GPU faults. Automation returned the prior course_code after switching, so checked course loading events, two-car count and track lengths 1338 m and 2115 m. Coverage tests include GS page wrap and incompatible copies.
- The generated shader matched the original embedded bytes. The renderer keeps private D3D state in one translation unit, with separate sources for descriptors, geometry, texture uploads and packs, HUD upscaling, multiview and pass folding. Rebuilt and compared to aeaa370 native Tsukuba. RGB and camera matched at all three steps and physics matched across 360 frames. Display alpha varied as in the control.
- Shape and local copy commands now have distinct kinds. Frame remapping, typed composites and tile pages passed host tests. The native reference comparison again matched all RGB checkpoints, cameras and 360 physics frames.
- Pass tests run the optimizer on a local copy reading a nominally dead buffer and on glare whose input is overwritten before a fold. The safe cases still fold. Native baseline RGB and physics remained identical.
- Pass --replay-at 100 to tools/render_race.py to require a GPU round trip, or set GT4_COMMAND_REPLAY=100. The Nth eligible native picture is captured in memory after pass folding and replayed into independent shadow surfaces before retiring the mesh pages. It takes no new GS frame or simulation input. Compares every byte of the most frequently shape-drawn target and its separate alpha plane. Excludes multiview, sync, held and interpolated frames. This is a bounded diagnostic, with a GPU wait, not a portable disk trace. Both a 6047-command/687-shape and 2623-command/1223-shape frame passed. The latter also passed baseline RGB, camera and physics comparisons.

## Fidelity results

- The three VU recordings covered 211,457 comparable vertices with zero mismatches at the checker's thresholds. Night driving included sphere and box reflection programs. The shared lighting math still follows VU1. Optional screen-space lighting, paint and ray-traced shadows remain off.
- In the same Tsukuba comparison as the baseline above, screen-linear shading reduced mean RGB errors to 0.472, 0.465 and 0.389. Applying the VU viewport, GS coordinate truncation and integer depth reduced them to 0.0117, 0.0097 and 0.0073. Fog on geometry crossing the eye plane remained conspicuous in Hong Kong. Letting VU1 clip those fogged shapes reduced the worst sampled mean there from 0.116 to about 0.002 at 640×480. Original and Original HD disable the depth bias, approximate darkening fold and delayed lamp readbacks by default.
- Fresh settings use Original HD for PS2 framing and behaviour at PC resolution. Original adds 1× scene sampling. Enhanced provides the previous PC defaults. Version 3 files retain existing choices and implicit defaults. Launcher round trips, legacy migration and in-game partial save tests passed. In six live runs with synthetic stick input, right-stick deflection changed the camera only on Enhanced. These control tests held physics at 60 Hz.
- Rebuilt the game host and Linux launcher. Renderer C++ tests, Python comparison tests, launcher profile tests, launcher smoke tests, JavaScript syntax and automation unit suites passed. The launcher build still reports two existing CS0649 warnings in Window.cs.

### Paired GPU runs

Each row compares translated VU1 to native geometry on Linux through Proton and VKD3D at race steps 180, 181 and 360. Reported values are the worst sampled frame per metric. The limit was 0.2% of pixels with any channel more than two levels apart. Desktop constraints reduced the requested 1920×1080 windows to 1920×1058. Metrics use captured display buffers, independent of the window dimensions.

| Track | Preset | Window | Mean absolute RGB error (0–255) | Pixels over tolerance | Peak channel error |
|---|---|---|---:|---:|---:|
| Tsukuba | Original HD | 1920×1058 | 0.004139 | 0.0530% | 70 |
| Hong Kong | Original HD | 1920×1058 | 0.003462 | 0.0691% | 31 |
| Hong Kong | Original | 1280×720 | 0.002125 | 0.0244% | 55 |
| Nürburgring | Original HD | 1280×720 | 0.000253 | 0.0063% | 18 |
| Tsukuba | Original | 1920×1058 | 0.000458 | 0.0070% | 26 |
| Wet Tsukuba | Original HD | 1280×720 | 0.005315 | 0.0809% | 43 |

After eliminating repeated GS page writes, repeated Hong Kong HD and Tsukuba Original at 1280×720. After the partial-save fix, repeated wet Tsukuba HD. All three passed. Across the nine pairs, the physics comparison agreed for 3,240 frames (ignoring probable guest pointers), every car ran at 60 Hz and camera matrices agreed at all 27 checkpoints. Every native run passed the exact colour and alpha replay on the selected scene target. Display alpha varied between some independent runs as described above. The timing check also rejected deliberately altered final-car samples with 360 Hz, inconsistent rate or invalid dt.

### Performance and limits

A 42-second uncapped Tsukuba run with legacy settings, 1× scale and six physics ticks per step averaged 735.6 pictures/s on the branch versus 742.3 on aeaa370 across eight five-second samples. GPU time averaged 0.936 versus 0.922 ms per picture. Both reported zero missed VBlanks. Shorter tests varied by several percent. Treat this as a small observed cost, with no established speed gain.

No aligned PS2 or software PCSX2 race reference was available. Both port paths share GS emulation and presentation, so these checks cannot certify console parity. Physical controller, VR, triple-screen and native Windows coverage remain external. See the [renderer guide](docs/NATIVE-RENDERER.md) for reproduction and reference export.

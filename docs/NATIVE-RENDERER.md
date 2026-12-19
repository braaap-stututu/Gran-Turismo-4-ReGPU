# The native renderer

GT4 hands its 3D drawing to VU1, the PS2's vertex processor: for each piece of a car or a course it
uploads up to 64 vertices and a few constants and starts one of 24 programs. This port used to run those
programs on the CPU (translated to C++, `src/hal/vu1_fast.cpp`) and send the triangles that came out,
one by one, through an emulated GS to D3D12. Here the piece itself goes to the GPU and a vertex shader does what
the program did. What isn't known keeps the old way, in the same picture and in order.

## The way of a shape

| Where | What |
|---|---|
| VU1 thread, `MsCal` -> `native::TryShape` (`src/native/shape.cpp`) | `DecodeCall` (`shape_decode.h`) reads the program's number and VU1 data memory: strips, matrix, viewport, lighting block. The mesh (hash of its vertices) is found in a 64 MB ring or put there. A shape wholly out of sight is dropped. |
| GS threads (`GifShape`, `KickShape`, `BackPrim`) | One `GsPrim::Op::Shape` in the ordered stream with the current GS registers. Local copies carry their own source and destination. Its constants go in `GsFrame::shapes`. |
| Renderer (`src/host/gs_renderer.cpp`) | `UploadMeshes` copies new meshes to the GPU. `BakeShape` supplies the VU transform, viewport, limits, scissor offset and depth format separately. Each shape gets an indexed draw with shader `vsn`. |

`src/native/shape_math.inl` is the arithmetic, compiled both into the vertex shader and into
`tools/native_check.cpp`.

## VU1 data memory at a program's start (from TOP, in quadwords)

`00` positions, `40` texture coordinates (their w: `[40]` the number of strips, `[41+k]` 3 x the triangles of
strip k), `80` colours or normals, `C0` GIF tag, `C1..C4` matrix, `C5` viewport scale, `C6` offset, `C7` upper limits, `C8`
guard band, `C9..` lighting, `D9..` GS registers to set first.

Programs, from instruction 361 in steps of 5: {without, with lighting} x {plain, cull, cull the other way, clip, clip and
cull, clip and cull the other way} x {GS registers first, not}; entered one instruction late they keep the last constants. ITOP
picks the lighting: 16 none, 23 / 52 / 83 two lights with specular ^4 / ^8 / ^16, B6 / F1 / 12C four lights and four more with
specular ^4 / ^8 / ^16 (the base paint of the menus' cars and some cars' in a race), 169 four lights, 195 / 1D4 one light's
reflection, 215 sphere map and fresnel, 2A1 tint, 2C1 projected coordinates. Entered 6, 8 or 10 earlier it first
converts integer positions, normals and texture coordinates.

259 looks a reflection up in four sides of a box, 2DF is a tint whose alpha comes from a table (blinking lights). 2 and 4 earlier
two shapes are mixed first (the second 32 vertices on, how far at `F2`.w).

A layer over a surface (a car's reflection over its paint, GEQUAL) must go the same way as the surface: the old way's depths
are a little different, and whole triangles of the reflection were lost where the paint under it was left to the old way.

Left to the old way: programs 7AA and 7D4 (tiles, no shapes), flat 2D art (the sharp
UI needs its triangles), and menus while frame interpolation is on (their in-between pictures need triangles).

Screen-space lighting takes its ground from shapes, and the ray-traced shadows whole cars (`g_meshMirror`): GT4's triangles were only
those facing the camera.

## Fidelity and resource ownership

Fresh installs use **Enhanced** with 360 Hz physics and the window's aspect ratio.
Choose **Original HD** for GT4's 4:3 view and 60 Hz simulation at window resolution.
**Original** also fixes scene sampling to 640×448.
See the [preset table](../README.md) for individual overrides and older configuration files.
Extra lighting, paint and shadows remain optional.

The vertex shader applies the VU limits and viewport after computing the homogeneous position.
It truncates projected X and Y to sixteenths of a pixel and uses integer depth. Colour and fog
interpolate linearly on screen. Texture coordinates retain perspective correction. Alpha values
above 0x80 survive until blending. When a clipped, fogged shape's bounds cross the eye plane,
the Original presets let VU1 calculate fog at the new vertices. This decision happens before
the shape changes GS state. These presets also avoid the darkening approximation, delayed
lamp readbacks and extra depth bias used by Enhanced.

CMake embeds `src/host/renderer/gs.hlsl`. The adjacent `.inl` files share private D3D12 state
in the renderer translation unit. The pass optimizer checks reads and writes before folding
draws, including copy sources. GS page tracking handles wrap and rejects incompatible surface copies.
Mesh tickets protect pages referenced by queued shapes. A busy ring falls back to VU1.
Textures under construction and descriptors in flight stay live during cache trimming.
The normal trim budget is 4,096 views with room for bursts up to 8,192. Exhausting all safe
slots stops with a diagnostic. Lower `GT4_SRV_TRIM`, `GT4_SRV_LIMIT` or `GT4_MESH_MB` for stress tests.

## Reproducing the checks

Use a fresh output directory and a build with automation enabled. The Python image tools
require NumPy and Pillow. Supply the path to your own disc image and optionally `--exe PATH`.

```sh
bash tests/renderer/run.sh
python tests/renderer/test_compare.py
python tests/renderer/test_pcsx2.py
dotnet run --project tests/launcher-profiles -r linux-x64
python tests/renderer/profile_input.py --disc PATH
python tools/render_race.py build/pair --disc PATH --profile original_hd --track hongkong \
    --size 1280 720 --replay-at 90 --tolerance 2 --fraction .002
```

The paired run uses isolated saves, a fixed clock and the same race steps for translated VU1
(`GT4_NATIVE=0`) and native geometry. It checks the physics trace and camera matrices, then writes
RGB and alpha differences with metrics. The Original presets also check 60 Hz on every car.
The example allows at most 0.2% of pixels per frame to differ by more than two levels in any
RGB channel. Omit both thresholds for exact RGB. Add `--baseline EXE` to compare two native builds.
Use `--check-alpha` to fail on display alpha too. Masked bytes can retain boot art even between
two identical builds.

`--replay-at 90` requires a successful GPU replay. Set `GT4_COMMAND_REPLAY=90` to run the same
probe directly. It captures the 90th eligible single-view native picture after pass folding,
replays the commands in memory into shadow surfaces without advancing gameplay and waits for
the GPU. It checks every byte of the target with the most shape draws and its separate alpha plane.
The probe uses live mesh and texture resources and does not produce a standalone trace.

For vertex checks record with `GT4_NATIVE=0` and `GT4_VU1_RECORD`, then run
`tools\native_check.cmd REC` with matching process bitness. `GT4_NATIVE_LOG=1` reports shape counts.
For an independent reference, save the same scene and camera in software PCSX2. For the race
target before the colour curve use the Original preset and `GT4_SHOT_FBP=6720` in the port.

```sh
python tools/pcsx2_gsmem.py STATE.p2s 6720 10 640 448 scene.png
python tools/render_compare.py scene.png frame.png build/diff
```

For depth, take a state before the display pass overwrites the race Z buffer. Substitute its
actual ZBP in 64-word blocks for `BP` below. For example, a ZBUF register with page 70 has BP 2240.

```sh
python tools/pcsx2_gsmem.py STATE.p2s BP 10 640 448 depth.npy --depth24
```

The extractor recognises the tested PCSX2 v2.7.191 layout (425-byte offset, verified with a
known 2×2 pixel upload). Other layouts default to 429 bytes. Check with `--find-offset` against
a state with a visible field buffer and supply `--offset BYTES` if needed. Zstandard-compressed
states require Python 3.14 or newer or repacking the archive with Deflate. The [comparison
results](../NATIVE-RENDERER-PLAN.md#pcsx2-comparison) separate field and centred samples.

Replace `frame.png` with the matching port capture. Add `--field 0` to select even rows only
when the port image is double height. For sequences, pass two directories with matching PNG
names. Agreement between the two port paths alone cannot establish console accuracy.

## Historical performance notes

The measurements and defaults below describe the builds at the time of each experiment.
For current defaults see the presets above.

## What held the game's thread up (both renderers)

- VIF1 raises an interrupt some 100 times a picture to stay in step with the texture stream. Its handler waited for the game
  thread's next kernel call: 16 us each, 70% of an uncapped race. `RaiseIntc` / `RaiseDmac` now run those two handlers at once
  (`DirectIrq`, `GT4_IRQ_DIRECT=0` for the old way).
- `DmacIdle` slept on a timer after 40 us and overslept; it watches for about 0.3 ms now (`GT4_DMA_SPINS`).

## GPU passes replaced (scale 4: 2.66 -> 2.07 ms a picture)

- `FoldCurves`: the colour curves (70 tiles, eleven full-screen passes through 8-bit indices) applied by the draw that copies the scene
  into the display buffer. `GT4_CURVES=0`.
- A full-screen draw that writes only depth by the target's own alpha reads the target in place, no copy (`GT4_SELF_INPLACE=0`).
- No alpha test where texture and vertices can't fail it (`GT4_ALPHA_KNOWN=0`); Z buffers cleared whole when only their margin is left out.
- `FoldDarken` (off, `GT4_DARKEN=1`): glare and darkening in one pass, 3% faster but up to 4 levels off the old picture.

All but the last are pixel-exact on paused pictures. `2` for each switch takes turns every second.

Tracks compared old against new: Nurburgring, Tsukuba wet, New York, Hong Kong, Seoul, Capri, Deep Forest, Trial Mountain, Ice Arena,
Grand Canyon, Tahiti Maze (`GT4_DIRECT_RACE=tsukuba_wet` and so on).

The shader cache has a version of its own (101): the old build reads pipeline keys it does not know past its tables and crashes.
Its text hash also takes in the d3dcompiler_47.dll that compiles (`src/host/shader_compiler.h`: Wine's builtin or Microsoft's,
and its version): under Proton without Microsoft's, Wine's can't build `vsn` (E5013, SV_ClipDistance) and the race HUD's
pictures drawn with room (the italic numerals, the edged lettering: `g_cut`) came out invisible, and its bytecode stayed in the
cache after Microsoft's was put beside the exe. `tests/shadercompiler` checks it on the real DLLs.

## Sharper textures (`sharp_textures`, F6 in the game, `GT4_SHARP=0/1/2`)

Native shapes' textures get mipmaps (`FillMips`: weighted by alpha, a cut-out's coverage kept, CLAMP's region filled from its edge),
16x anisotropic filtering, and Catmull-Rom up close. Real cut-outs (`CutOut`: texels there or not) are tested at half alpha. Car
paint's alpha is its reflection and must not be. Costs nothing measurable. Flat art and render targets keep the GS's filter.
A placed texture's size depends on its mipmaps: `PlacedTexture2D`'s size lookup has them in its key (textures overlapped without).

## Speed, third round

- `Bound`: the draw loop sets only what differs from the last run; shapes' constants baked on the workers; the mesh's place in them.
- Readbacks only of a step's own picture. Triple 4 and VR 3 views in flight (`GT4_VIEWS_PIPE`).
- Whole-page uploads known by a hash, put in their GS places only when read (`SettlePage`, `GT4_LAZY_UPLOADS`); page marks and
  hashes remembered.
- TEST.DATE from a copy of the alpha bytes; the darkening pass draws into a second texture that becomes the target
  (`OtherOf`, `GT4_LIGHT_COPIES`); fast clears with the margin black again; `FoldDarken` on (0.17% of pixels up to 3 levels off).
- `SsLightDepthCopy` keeps one copy per size: remade every picture before, 20 MB each, until video memory was full (also in src).

The fps line counts whole sets in triple and VR (checked against GT4_VIEWS_LOG).

## Follow-ups identified at the time

1. Scale 4 is limited by the GPU (1.9 ms): opaque world 0.65 ms, car reflections 0.2, full-screen alpha fills 0.15, present 0.11.
2. Triple, VR and scale 1: the recording thread and the DMA thread (a lock and a copy for each VIF code) share the limit.
3. Per-pixel lighting from the meshes' normals; menus' in-between pictures by mixing the shapes' matrices.

## Fewer lines for the 3D scene (`scene_lines`, F5 in the game, `GT4_SCENE_LINES=1..2`, 9 = 1 and 2 in turn each second)

The game's display buffers hold 224 lines, so every target had twice as many samples a line as a column. The scene itself
has 448 lines: at scale 4 it was drawn 2560x3584 for a 1440-line screen. Each target and Z buffer now has its own lines a
GS line (`Target::sy`, `Depth::sy`); a target that 3D shapes over more than 288 lines are drawn to gets `SceneSy()`.
`scene_lines` 2 is the picture as it was, 1 (the default since native_lines, below) as many lines as columns: a little rougher at edges, nothing else.
A target read by GS addressing keeps the full lines (`wholeLines`). `g_bound.Rect` compares the viewport too: it was set once
a list, and the scene came out twice as tall when the heights first differed.

7680x1440 triple, Nurburgring, 6 cars (one 1440p screen connected, so an oversized window, not three real screens):

| render_scale | lines 2 | 1.5 | 1 |
|---|---|---|---|
| 4 | 196 | 224 | 272 |
| 3 | 284 | 302 | 337 |

(before this: 188 and 270.) Paused, lines 1 against 2: 0.44% of the presented triple picture's pixels differ by more than
8 levels, 0.02% by more than 32. Physics identical over 1825 frames. `GT4_CLEAR_LOG=1` logs the full-screen clears.
Tried, no gain: the depths of an alpha-only fill as a clear.

## Exact window lines (`native_lines`, on; `GT4_NATIVE_LINES=0/1`, 9 = in turn each second)

`render_scale` 4 is 2560 columns; the lines that go with them at 16:9 are 1440, neither 448 nor 224 times a whole number.
So the samples a GS line (`Target::sy`, `Depth::sy`) are fractions now: `NativeLines()` / 448 for the scene, / 224 for
full-width targets (and smaller ones drawn against depths). Scene -> display buffer -> window is sample for sample.
- Targets are made in steps of 112 GS lines (`ExtentH`), which hold whole rows at any of these scales.
- A target read by GS addressing goes back to `ScaleY()` for 600 pictures (`wholeAt`). `RescaleTarget` / `GrowDepth(.., sy)`
  carry the contents over.
- `zcopyps` takes the depths' own samples a GS pixel in m10.xy. Taking them from the depth texture's size was wrong (its
  height need not be the colour target's): the wet tracks' spray lost its depths and headlights shone through everything.
  Look at tsukuba_wet, moving, after any change here: the paused A/B alone did not settle it.

## The threads (triple, 7680x1440)

What held the pictures up, in the order found (`GT4_PROF=1`: `semawait`, `threadwait`; `GT4_PROF_WAITS=1/2`, `GT4_PROF_CALLER=2`):
- `func_004A8CB8` made the 256-entry colour table (log, three exps, a division in EE arithmetic) for every view: the last
  eight are kept by their six inputs (`GT4_CURVE_CACHE=0/1`, 2 compares). Game thread 22% less busy.
- The game sleeps at each view until the last one's VIF1 chain is through (0.55 of 0.95 ms). The DMA thread took a lock per
  VIF command and copied payloads twice: it stages 16 KB now (`RingPush`, `VuStageFlush`; `GT4_DMA_STAGE=0`), flushed before
  anything the game can see. Scale 1: 390 -> 475 fps. The once-a-step 6 ms gap between presents went as well.
- `ExecuteCommandLists` waited for a running `Present`: lists, signals and presents go out in order on one thread
  (`GT4_SUBMIT_THREAD=0`). Five frame slots (`kFrames`), `GT4_VIEWS_GPU` 3.
- No gain: FINISH told early, two presents queued, deeper view queues, the tone mapping pass (3% at most).

| 7680x1440 triple | before lines | lines 1 | now |
|---|---|---|---|
| scale 4 | 188 | 272 | 326 |
| scale 3 | 270 | 337 | 438 |

Single screen scale 4 about 750 (544), fake VR scale 4 395 (291). Physics identical to `src` (1825 frames).

## The window's own resolution (`render_scale = native`, the default)

No multiple of the PS2's picture: every screen, or eye, is drawn with the pixels it is shown with, at any window size, and
follows the window when it changes (`NativeSize`; `GT4_RENDER_SCALE=0`). The log says so: "the picture 3440x1440 drawn,
3440x1440 shown (native)". Samples a GS pixel are a pair now (`Grid`; `Target::sx, sy`), across and down. A number still works:
640 times it across.
- Whole numbers stay for small targets and those read by GS addressing (`BaseScale()`, the nearest): for about 600 pictures
  after a camera cut's crossfade the display buffers too.
- `ExtentW` / `ExtentH` pick steps that hold whole samples for the window's size, so **they change with the window**. Never round
  an existing buffer's size again: `MakeDepth` did, a copy came out smaller than its source, and `CopyResource` took the driver
  down (a page fault, VR start). Sizes are taken as given now, and `CopyWhole` leaves out a copy between sizes that differ.
- Images the headset or the wide picture used are let go with the frame slot, not at once.
- `GT4_WARP=1` runs on the software renderer: no GPU to hang (2 to 5 fps at 640x360).

Checked one to one: 1366x768, 1707x961, 1920x1080, 2560x1440, 3440x1440 ultrawide, 1600x1200, 3840x2160 (picture only), 7680x1440 triple.

## Speed, the night of 14 December (triple 7680x1440, `render_scale = native`)

| track | before | after |
|---|---|---|
| nurburgring | 312 | 427 |
| tsukuba_wet | 180 | 293 |
| hongkong | 213 | 293 |
| newyork | 302 | 420 |
| capri | 297 | 361 |
| grandcanyon | 289 | 414 |

(15 s means in an oversized window on one 1440p screen; the real three screens are untested.) Physics identical to `src`
(tsukuba_wet, 1460 frames, single and triple). Each change has a switch, 0 off and 2 in turn each second, for A/B:

- `GT4_TONE_TABLE`: the tone mapping as a 256^3 table once its constants hold still for 30 pictures (<= 1/255 in 0.5% of pixels).
- `GT4_DROP_DEAD`: unused depth copies (spray) and the display buffer's clear left out (`kDeadPrim` marks, not erased).
- `GT4_FOLD_SCENE`: glare, darkening and the colour curves in the pass that copies the scene into the display buffer.
- `GT4_LEAN`: a shader for whole-screen passes that read a target one sample a pixel. `GT4_TRI_DIRECT`: the views drawn
  straight into the presented picture. Constants through a CBV in the ring instead of root constants.
- `GT4_TILE_SETS` (src/hal/gif.cpp `TilesBegin`, gs_renderer.cpp `TileSets`): the colour curves come from one VU1 program
  (7AA) as 70 tiles of 56 sprites a view, 3900 sprites through every thread. The GS side hashes the set (TEX0 addresses
  relative to the first ones: the CLUT and the picture move from one frame to the next) and, once the renderer has drawn
  that set without its tiles three times (`TilesLearned`), sends the first tile and a note. The renderer folds it from what
  it kept, or rebuilds the other 69 from the kept ones (`3`: GS side in turn, `4`: renderer side in turn, `2`: always rebuild).
  At most 16 sets are kept (about 1 MB each); one the GS side was told of is never dropped.
- `GT4_CURVE_PASS`: where something is drawn over the scene's copy before the curves (wet spray, Hong Kong's lights) the
  tiles become one whole-target pass (`kCurvePass`, `curvesps`) into the target's other texture. tsukuba_wet 202 -> 292.
- `GT4_DEPTH_FIRST`: the race world's solid shapes' depths first, by ExecuteIndirect from a list filled while recording
  (`DepthFirst`); exact by the GEQUAL rule. newyork +4%, grandcanyon +2%, tsukuba_wet -2%: small.
- Tried, no gain: the depth pass on dry tracks, a stencil for the reflections' DATE (they write the alpha they test, so the
  copy stays). Left: the reflections' box copies (0.07 ms a view, 7 us of waiting each), uploads of the same textures per view.

Hong Kong's stutter (presents 6 ms or more apart in 13% of frames; `GT4_HITCH=4` logs each slow picture with its phases):
- Target heaps took blocks up to 4 MB only; a 7680x1440 scene target (24-30 MB) was a committed resource, 3.5 ms each as the
  kernel cleared it, and Hong Kong remakes them at another grid about once a second. Up to 32 MB now (`GT4_RT_SHIFT`, 22 before).
- Its lights' visibility is read back from some 55 places in turn: the GS side kept 8, so most were new and waited for the
  renderer (a whole GPU idle) 15-20 times a second. 64 kept now (`GT4_RB_KEEP`).
- HUD textures that change all the time got a new 4x upscaled texture each (2 ms): one of the same size that nothing in
  flight reads is drawn again instead (`GT4_UP_REUSE`). A target unused for 600 pictures is taken over by a new FBP of its
  size (`GT4_TARGET_REUSE`).
Together: 1% present gaps 16 -> 9-10 ms, slow pictures about 70 -> 23 in 11 s, mean 300 -> 308. Physics identical (1460 frames).
- No gain: AVX2 for the host code (`GT4_ARCH`, a CMake option, SSE2 stays), larger texture caches (`GT4_TEX_MB`,
  `GT4_TEXCONTENT_MB`: the textures made are new content), pairing the reflection copy's barriers.

Hong Kong's game thread, 15 December: it sleeps at each view until its VIF1 chain is walked (woken by DMA channel 1:
`threadwait ... (woken by 101)` under `GT4_PROF`), 0.6 ms a view against Capri's 0.4. GPU 68% busy, so the walk is the limit.
`GT4_WAIT_SUM=1` sums every `WaitLog` wait and the DMA thread's lock takes by kind each 5 s.
- `GT4_DMA_NUDGE`: the DMA thread, idle, slept on a 100 us timer only, so a transfer started meanwhile waited for it. Now
  the game's channel wait (`func_004A0F68`) and every interrupt handler chain (which restarts the GIF and resumes VIF1) wake
  it at once. hongkong 293 -> 320 (3 runs each, +9%); the others are unchanged (GPU-bound).
- `GT4_RB_FAST`: each of the lights' readbacks (some 600 a second) drained the VU1 and GS queues first (0.1 ms) to learn
  the transfer registers. The DMA thread keeps its own copy now (PACKED A+D of BITBLTBUF, TRXPOS, TRXREG in PATH2 and
  PATH3 packets, `SnoopTrx`), and a rectangle read before, all of which the renderer has drawn, is served from that without
  the drain (`GsReadbackDrawnOnly`); the others (about 40%, never drawn) drain as before. `2`: both, compared: 0 of some
  6000 a run differ. hongkong +4%.
- `GT4_LAZY_FLUSH`: VIF1 stops at some 65,000 interrupts a second (every track), with a GIF upload in
  each, and each was its own hand-over to the VU1 thread. Those inside a VIF1 stall stay staged until VIF1's end, or
  until the DMA thread has had 64 idle rounds. Order is unchanged (one stage, one ring). +2% on Hong Kong, nothing elsewhere.
- Together (13 s sweeps, the 14 December build first): hongkong 294 -> 335, lows 242 -> 280; nurburgring 435/433,
  tsukuba_wet 280/293, newyork 420/418, capri 367/366, grandcanyon 420/420 (GPU-bound: unchanged within noise).
  Single 1440p Hong Kong 871, fake VR 460.
- Physics identical (hongkong and tsukuba_wet triple, 1460 frames, against last night's traces); single, fake VR and menu
  ran clean; 20 Hong Kong boots, none hung.
- No gain: the stage swapped into an empty ring instead of copied, the targets' optimised clear colour (alpha 0, the
  scenes' clear): reverted.
- Measured, not done: the reflections' alpha copies (`SelfCopyAlpha`, 33 of 59 GPU waits a view on tsukuba_wet) skipped
  outright would give 5-6% at most on tsukuba_wet and nurburgring, nothing on capri: not worth the stencil rework.
  Longer DMA spinning (`GT4_DMA_SPINS`) gave +5% on Hong Kong at a core's cost; the nudge gives more without it.
- `GT4_PROF_DEPTH=n`: a wait sample counts under the nth return address of ours on the stack. Careful: the scan also finds
  stale addresses, so a thread asleep can show as "WAIT _mtx_do_lock"; time real lock waits with `GT4_WAIT_SUM`.

Later on 15 December (ideas from the FM3 projects: `Godot\frame-ir\RENDERER-OPTIMIZATION.md`, the FM3 recomp's PGO):
- `GT4_RB_FAMILY` (default 1): Hong Kong's lights come into view one after another (a new readback rectangle about six
  times a second), and each new one held the game until the renderer had drawn and copied it (10-20 ms). A new
  32-bit rectangle of the same size and width as four or more kept ones now reads what local memory has, and the
  renderer's copy from its next frames on, as the kept ones always did: that light's glare starts a few frames
  (~10 ms) later. The car thumbnails (16-bit) and the first of a kind still wait. Slow pictures (4 ms and more) in a
  23 s Hong Kong race 87 -> 42, readback stalls 34 -> 12 (the rest at the race's load). Physics identical.
- **PGO** (`GT4_PGO` in CMakeLists.txt, `build-pgo.cmd`): MSVC whole-program (`/GL`, `/LTCG`) and profile-guided
  optimisation of the host code, linked with MSVC's link.exe in a build folder of its own (the default build keeps
  lld-link). LTCG alone: no change; PGO trained on six tracks' races, single screen and the menu: capri +2.3%
  (366 -> 374, three pairs), hongkong within noise. An instrumented build writes its counts before GT4_RUN_SECONDS's
  TerminateProcess (`PgoAutoSweep`). For link.exe the game library's fallbacks for names it cannot find are weak
  now (tools/port_link.py): with /LTCG it had taken those over the host's own `gt4_*` functions (the race never
  started). The LLVM here has no 32-bit profile runtime, so clang PGO is out.
- Not done: a 64-bit build. The game's structures keep 32-bit pointers to its own memory, which is mapped at its PS2
  addresses: every game function would need base + offset addressing. More registers might give 5-15% on the
  CPU-limited tracks only.
- Tried, no gain or not worth it: off-screen passes the same in every view (`fbp` 11200, 1026 primitives: it reads
  the scene target, so it differs per view), the targets' optimised clear colour, a deeper view queue
  (`GT4_VIEWS_PIPE=6 GT4_VIEWS_GPU=5`: +2-3% on capri and hongkong for 1-2 ms more input lag; left as it was).
- Where the GPU time goes (nurburgring, a view, 0.73 ms): the course's shapes 0.22 (pixel-bound: 0.23 -> 0.11 at a
  quarter of the pixels), blended shapes 0.10, the reflections' DATE runs 0.08 (copies and waits, not pixels),
  nine whole-target fills 0.076 (each a reset after the sky's shapes, ~0.015 each), the environment map 0.046.
  The shader is already specialised (PLAIN, NOTEST); what is left is the GS's own arithmetic, kept exact.

Capped and triple, 15 December (midday):
- **Bug, triple: the readbacks' copies never ran in a race** (`GT4_READBACK_TRIPLE=0`: as before). The renderer copies
  what GT4 reads back only from the step's own picture with `view <= 0`, but in triple that picture closes as the right
  screen's frame (a pass's world shows with the next pass): `GT4_RB_LOG` showed copies started in 0 pictures a race.
  Hong Kong's lights' tests read what was there as the race began. Now (`GT4_READBACK_TRIPLE=2`) the step's own picture
  and the two after it, the step's other screens': each screen's pass tests its own lights. About 69% of the reads are
  then served from a copy (the step's picture alone, `=1`: a third); every picture (`GT4_READBACK_ALL=1`) costs 1-3%,
  this nothing measurable. VR keeps the first eye's. Physics identical. Not checked by eye (a light's glare). The sun's
  visibility test is one of these readbacks too (the seeded rectangles): in triple its glare had kept the race start's.
- `GT4_VIEWS_AHEAD` (default 3, 0: as before): a triple screen's finished view frames queue for the renderer (up to a
  set) instead of the GS waiting for each to be taken. With `max_fps = 165` the renderer sleeps to its next slot, and
  with one frame held the GS, VIF1 and the game stopped one view into the next set: Hong Kong's presents were 10.7 ms
  apart at 95%, 12.7 at 99% (nurburgring and capri were even). Now 7.0-7.2 and 8.6-9.7; 1 or 2 help less, 5 no more.
  Uncapped the queue stays empty (no change); capped a picture can wait up to two views longer (some 4 ms at 165).
  Not for VR (the headset paces it, latency counts) nor the one-screen loop's Mid pictures (870 -> 825 fps queued:
  its wait in FinishBuilding is how it starts fewer). The 165 cap's even pictures need the cap: `GT4_SIM_REFRESH` does
  not pace presents.
- Real vsync, one screen on the 360 Hz test screen: hongkong, tsukuba_wet, nurburgring a flat 360, 99% of presents
  within 4.6 ms. Every track paces evenly with `max_fps` 144 and 165 in triple (95% within 1.4 ms of the period).
- `GT4_DEPTH_FIRST=3` (not the default): depths first or not, whichever the GPU draws a picture in less time, tried in
  turn each half second for 20 s after the race's first 15, then kept 60 s. It picks as measured by hand (off on
  tsukuba_wet 100.8%, nurburgring 100.6%; on on newyork 94.3%, grandcanyon 98.2%), but what it gains after (+1.4% on
  tsukuba_wet, nurburgring either way) is within noise, so 1 (always) stays. A first try over whole seconds from the race's
  start chose wrong on newyork: the intro's camera cut and whole seconds of scene change outweighed the difference.
- An 8-minute Hong Kong race (triple): mean 444, low 300, no errors. 20 boots, none hung.
- `GT4_TRIM_APART` (default 1): the texture content cache's trim (over 96 MB, every second or two in a race) let go of
  some 30 MB of pixels under g_mutex: 2.4-3.7 ms of the GS thread each (`GT4_HITCH` logs it). They go on a thread of
  their own now: 0.45 ms. Presents' spread the same within noise; one stall of the GS thread less.
- Tried and taken out: pacing the sets to the cap's period as VR does (`period` in gt4_views_free_wait): Hong Kong 155
  fps and no evener. PATH3's texture data left in RAM instead of copied (an unguarded test): capri +2%, hongkong 0, not
  worth guarding RAM pages for (99.9% of the 2.3 GB/s PATH3 carries is the same bytes from the same place each view; the
  9800X3D's cache makes the copies cheap). A 64-bit build: see above.

Afternoon, 15 December (the Godot FM3 research file, MSAA):
- The FM3 project's research file (`Godot/frame-ir/research/OPTIMIZATION-RESEARCH-2026-12-09.md`: Threat Interactive,
  SimonDev, the DOOM studies, papers) read against this renderer. Already true here: fills as hardware clears, copies by
  the copy engine, 8-bit targets, worst-frame figures, readbacks without stalls, presents paced by the display.
  Not for an exact GS: anti-aliasing tricks, half-resolution effects, shadows, probes, LODs.
- **Where the GPU's time goes** (capri, a view, `GT4_RESOLUTION=1920x360`, a sixteenth of the pixels): 0.38-0.47 ms a
  picture against 0.77-0.79 at 7680x1440, so half of it does not scale with pixels. It is not the draws (merged below:
  947 -> 493 a picture, the same time), not the runs (texture breaks ignored in a test: 536 -> 178 runs, the same), not
  pipeline switches (`GT4_PLAIN_PSO=0`: 371 -> 157 switches, the same), not depth-first, not rasterising the shapes
  (all clipped: the same) and hardly the shapes at all (none drawn: 0.32 ms). What is left are chains of small steps that
  wait for each other (copies, ~35 barrier waits a picture), each with the GPU's latency.
- `GT4_SHAPE_MERGE=1` (default 0; 2 every other second): the shapes of a run with one culling in one indexed draw, the
  indices of the picture's shapes written into one list with each shape's number in their top 16 bits (`vsn` MERGED
  reads its constants from t9 by that number). Depth-first draws use the same list and shader, so their depths match
  to the bit. Halves the draws and is right, but measured no faster on the GPU or the drawing thread, so off.
- Smaller vertices and vertex-cache order: not done. All of a picture's shape work (vertices included) is ~0.1 ms of the
  GPU's 0.8 (none drawn: 0.32 ms at the small size), and the drawing thread is idle a third of the time, so neither can
  give more than 1-3%.
- **MSAA** (gt4.ini `msaa = 2`, `4` or `8`; `GT4_MSAA` over it; default 0: none): the race's scene target (`tallAt`
  this picture, no more than 640 GS lines, 64 shapes or more a picture: not the HUD's display buffers, the cars'
  reflection targets or the 1100-2240-line grown targets) gets a multisampled copy, with one of its Z buffer. Every draw
  into it that does not read it goes into the copy. Anything else first brings the target up to date from the copy:
  a read (texture, copy source, readback, the shown picture) resolves it and the copy stays the one drawn into
  (`MsSync`); a write by other means (a single-sample draw, a copy into it, the colour curves) resolves it and leaves the
  copy behind (`MsResolve`), and the next multisampled draw starts it again from the target (`MsSeed`). TEST.DATE and the
  shader's blend resolve only their box straight into their copies; a target read as a texture by sprites or triangles
  resolves only the box its UVs cover (`GT4_MSAA_BOXES=0`: all of it); the sky's depth marking (a self-read writing only
  depths) stays in MSAA (`GT4_MSAA_SKY=0`: not). Colours and alpha bytes are averaged; Z buffers keep each pixel's nearest
  sample (`msdepthps`). `GT4_PROF` counts seeds, resolves and boxes a picture.
- MSAA numbers (fps; triple 7680x1440 and one 2560x1440 screen, `render_scale = native`):

  | | off | 2x | 4x | 4x one screen (off) |
  |---|---|---|---|---|
  | hongkong | 345 | 290 | 246 | 547 (864) |
  | capri | 365 | 327 | 286 | 565 (665) |
  | tsukuba_wet | 295 | 218 | 191 | 431 (650) |

  How it got there (hongkong, one screen, 4x): 192-266 with the reflection targets and grown targets multisampled too
  and every read ending the copy, 410 with reads resolving into the target (`MsSync`) and only the scene, 547 with the
  sky's depth marking kept in MSAA (a seed and a Z seed fewer a picture). 8x on capri (one screen, an early build): 259.
  Physics identical with 4x (hongkong, 1460 frames). MSAA off: all six tracks as before within 1%.

Testing notes:
- The game draws one picture and the next half a line apart: two shots of a paused race can differ at every edge (~12%
  of pixels > 2). `GT4_SHOT_FINAL` takes up to 8 times now; compare the best pair of two in a row each second (scratch
  `fin4.ps1`), and repeat a track if even its control differs.
- `GT4_PROF` suspends threads; a thread stopped inside `getenv` held the CRT lock the sampler's own `getenv` then wanted, and
  the renderer froze (1 boot in 7 with a getenv in the draw loop). The sampler reads its settings before it samples now.

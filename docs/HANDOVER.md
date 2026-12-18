# GT4 PC port: handover (12 Nov 2026)

## What this is
A native PC port of Gran Turismo 4 (SCUS-97328 v1.01) built from the gt4-decomp decompilation:
the game's own code compiled for 32-bit x86 with clang, a D3D12 renderer, native replacements
where the decomp has no source. No emulation. PCSX2 is the visual parity reference only.

## Where it stands (HEAD fd497f2)
- Boots, runs menus, loads an Arcade race at Nurburgring, draws the HUD and, since swarm 4, the 3D world
  (sky, terrain, track map, tach with needle). The race route gives 0 crash lines.
- Defects: black polygon streaks across sky/horizon (frame_139), unfilled lap-time box, race sim still never starts.
- VU1 programs 3D50 and 3EA0 are translated (commit 7a4bd1e). They were NOT the cause of the black world.
- The "event 4 is never posted" premise was wrong. Event 4 is only a HUD countdown notice. At 0x3883EC a start-type
  getter result of 0 or 3 stores -1 (no countdown), 1 keeps the option value, 2 stores 3. The race itself starts in
  raceStart 0x389D48, called from updateCommon 0x389758 when byte org+0x900 > 0. racePreUpdate is at 0x3C0208
  (not 0x3C02F8). Open question: why org+0x900 never becomes > 0, and who writes it.
- The car physics object (self = *(RaceCarModel->unk0+4)) held NaN at load. Part of the cause was the EE-FPU-vs-x86
  class below. 1151 qNaN words remain near 0x1BE5C00..0x1BF3xxx (5 blocks at stride 0x35E0: 0x50-byte Segment parts,
  +0x00 pos and +0x10 vec mixed 7FC00000/FFC00000, vtable 0x686570, methods func_0041B898/B5F0/B9A8/B910/BCA0/BCC0,
  ctors func_00419068/419430 set +0x10=(0,0,0,1)) plus 183 words near 0x1C27614. The writer is not found. Heap
  addresses shift per run, so arm GT4_WATCH_EXEC_DATA at the entry of func_0041B898. +7FC00000 is not an x86 runtime
  invalid result (that is FFC00000): look for compile-time folded 0/0 or SNaN quieting.
- No sound. Movies decode but slowly.
- 30,126 of 30,244 decomp sources compile; 148 link stubs; 34 unresolved symbols (counts from swarm 1).
- Visual status page: `docs/reports/gt4pc-status.html`.

## EE FPU vs x86 NaN class
The EE FPU has no NaN/inf: divide by zero and 0/0 give +-FLT_MAX (0x7F7FFFFF), sqrt of a negative uses sqrt(|x|),
overflow clamps to +-FLT_MAX, denormals flush to 0 (ref_src/pcsx2 FPU.cpp, ps2tek). On x86 the same code makes NaN/inf.
- Constants: 19 static words with exponent 255 (e.g. 0x7FFFFFFF, the EE "largest float") are patched finite in
  `src/hal/game.cpp` (3ea85dd). Scanner: `py -3 tools/scan_fpu_nonfinite_consts.py [START END]` (reads
  build/core/ram.bin, lists lwc1 loads of such words).
- Probe: `GT4_FPE_TRAP=1` unmasks SSE/x87 invalid and divide-by-zero and logs unique eips (898a521). It found an x87
  stack overflow at func_002B1FE0+0x10 / func_002FE444: unresolved, probably a trap artefact.
- Swarm 4 fixed x87 stack leaks from float/double returns: synth signature return kind, soft-float dp natives, fptodp
  double (3b74d7c); float-returning tail-call wrappers declared void now return the callee float via
  `tools/fix_float_tailcalls.py` (7eb8927); named/s32 forms, e.g. 002E97B8, 0033B498, 005FA7D8 (fd497f2). RTV/DSV heaps
  raised 64 to 256, which fixed a crash at the 65th frame buffer target.
- Untouched checker findings: check_short_float_calls 63, check_float_params 638, check_wide_returns 8. The variadic
  wrappers func_0044DFC8/DFE8 are excluded by design.

## Env probe flags (all off by default; added in swarms 2-4 unless noted)
- `GT4_TRACE_RACE` (3e27ef9): race-path call tracing.
- `GT4_WATCH=<hex>@<fn>`, `abs:`, `vu0:<vf>@<fn>` (exists since the first commit; swarm 4 added `@start`): hardware
  data watchpoint on a guest word, logs the writer.
- `GT4_WATCH_NAN` (6b29798): with GT4_WATCH, log only writes that leave a NaN.
- `GT4_TRACE_FCALL=<hex>` (6b29798): log arguments of calls through pointers to that function.
- `GT4_WATCH_EXEC=<hex>` (49f081f): execute-breakpoint tracing of the race start path.
- `GT4_WATCH_EXEC_DATA=R<hex>|O<hex>` (49f081f): on the first exec hit, also write-watch a word at that offset from a0.
- `GT4_FPE_TRAP=1`, `GT4_FPE_TRAP_AFTER=<s>`, `GT4_FPE_MAX=<n>` (898a521): FP exception trap, start delay, log cap (64).
- `GT4_FPE_X87_RESET=1` (898a521): on an x87 stack fault empty the stack (diagnostic, changes behaviour).
- `GT4_X87_STEP=<s>` (3b74d7c): after that time, single-step the thread at its first FP trap.
- `GT4_X87_SAMPLE=1` (7eb8927): sampler thread logs `x87sample:` when a game thread's x87 stack is not empty.
- Also in use: `GT4_SHOT_RAM=1` (RAM dump), `GT4_RECOMP_TRACE=1` (first-call lines).

## Commits (master, no remote)
- 3b7d2d3 first snapshot; 60b7ec1 swarm 1 (VU reference and tests, hardware table, checkers, audits, plan)
- Swarm 2: f767af6 check_all.sh, f52b7ae check_vu1_coverage, 3e27ef9 GT4_TRACE_RACE, 7a4bd1e seed all VU1 pairs and
  translate 3D50/3EA0, 4a0d621 MAX/MINI raw bits, 7fc3bf3 OPMSUB/OPMULA and CLIP, 937cce2 alias VU0 state
- Swarm 3: 6b29798 NaN probes, 49f081f exec-breakpoint tracing, 37be853 render_course_for_renderer ABI, aa997ae f12-f14
  through the render chain
- 3ea85dd finite EE huge-float constants
- Swarm 4: 898a521 GT4_FPE_TRAP, 3b74d7c x87 leaks, 7eb8927 float tail-call wrappers, fd497f2 named/s32 wrappers and
  RTV/DSV heaps

## Remaining plan
Detail in docs/SWARM-PLAN.md. Next: find the writer of the remaining qNaN blocks; find why org+0x900 stays 0 (race
start); black streaks (GS or VU1, plan phases 3.4-3.8); then 4.4-4.5, phase 5 performance, 6 64-bit, 7 cleanup.

## Build and run
- Build: `bash tools/rebuild.sh [--recomp] [--full]` (17 s to 2 min). It stops on any failed stage.
- Race route: from PowerShell,
  `Start-Process cmd -ArgumentList "/c D:\GT4\tools\route_arcade.cmd 4"`.
  Output goes to `port_arc4/gt4.log` and `port_arc4/frame_<t>.png`. About 40 s of wall time.
- Original MIPS code: `py -3 tools/ee_dis.py ADDR` (hex, no `0x`). Native address to function:
  `py -3 tools/addr2func.py ADDR`.
- There is one build directory, so only one agent may change and build the main tree at a time.
- More detail and the known bug classes are in the memory note `gt4-build-loop`.

## The owner's rules for this phase
1. Do not modernise the game's C logic.
2. Never guess a PS2 hardware address. Cite ps2tek, ps2sdk or PCSX2 for every one.
3. Fixed-width 32-bit types for guest pointers and guest-visible fields, so a 64-bit build
   cannot corrupt addresses.
4. Struct byte offsets must match the original MIPS disassembly exactly.
5. Isolate the hardware, do not rewrite it: route SDK calls, MIPS asm blocks and register pokes
   into clean boundary functions before touching gameplay logic.
6. Lowest level first: vector units (VU0, VU1) with unit tests, using GLM for the reference math.
7. No blind changes: every change is followed by a build and a test, then verified.
8. Use Sonnet for spawned agents (token cost).

## References (local, in `ref_src/`, git-ignored)
`ps2sdk/`, `pcsx2/` (VU semantics: `pcsx2/VUops.cpp`, `VUflags.cpp`), `glm/` (1.0.1),
`ps2tek/ps2tek.html`.

## Swarm 1 (done)
Eight mappers and seven builders produced the VU reference (`src/vumath`, tests in `tests/vumath`), the struct-offset,
hardware-address, 64-bit and isolation checkers, audits in `docs/audit/`, and `docs/SWARM-PLAN.md`. Swarms 2-4 then
ran serial fixes in the main tree, one verified commit per task.

## Other sessions
The earlier "GT4 boot crash chase" session (`local_21e315e7-c5d0-4526-b8a2-d8e14b1bf8a8`) was stopped mid-turn. Its
work up to the race HUD is in the first commit.

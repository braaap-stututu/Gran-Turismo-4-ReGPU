# GT4 native port: serial work plan (SWARM-PLAN)

Scope: ordered, serial plan for the main tree. Only one agent may edit and build the main tree at a time
(`tools/rebuild.sh` takes 17 s to 2 min, single build dir). Lowest level first: 0 hygiene, 1 VU, 2 hardware
isolation, 3 3D path, 4 simulation, 5 performance, 6 64-bit, 7 cleanup.

Hard rules apply to every task (do not modernise decomp logic; every PS2 address/bit cited to ps2tek, ps2sdk or
PCSX2 or marked UNVERIFIED; fixed-width guest types; struct offsets proven with `tools/ee_dis.py`; hardware isolated
not rewritten; every change followed by build + test with real output reported; no commits; never edit
third_party/ or ref_src/).

Legend: size S/M/L. Risk L/M/H. `[P]` = parallel-safe (touches only isolated new/test/doc files, no main-tree
build needed). `[S]` = serial (touches shared source, needs rebuild).

Standard main-tree verify loop ("LOOP"):
1. `bash tools/rebuild.sh` (must end with no errors; report tail).
2. `tools\route_arcade.cmd 4` (about 40 s). Read `port_arc4/gt4.log` and `port_arc4/frame_134.png`.
3. Compare against baseline B0 (task 0.1) and, where a visual claim is made, against a PCSX2 reference shot from
   `tools/pcsx2_drive.py` of the same moment.
4. Unit/checker scripts named in the task.

## STATUS (updated at HEAD fd497f2; read before the task list below)
- Done: 0.2, 0.3, 0.4, 1.1 (3D50/3EA0 translated), 1.3, 1.4, 1.8, 3.2, 3.3, plus unplanned swarm 4 work (EE-FPU NaN
  constants, x87 float-return leaks, tail-call wrappers, GT4_FPE_TRAP, RTV/DSV heaps 256).
- The 3D world now draws (sky, terrain, map, tach). VU1 programs 3D50/3EA0 were not the black-world cause.
- Phase 4 premise corrected: event 4 is only a HUD countdown notice. At 0x3883EC a start-type getter result of 0 or 3
  stores -1 (no countdown), 1 keeps the option value, 2 stores 3. The race starts in raceStart 0x389D48, called from
  updateCommon 0x389758 when byte org+0x900 > 0. racePreUpdate is 0x3C0208. Read tasks 4.1, 4.2 and 4.4 below with
  that in mind; the open question is why org+0x900 never becomes > 0 and who writes it.
- Open: 1151 qNaN words near 0x1BE5C00 (5 blocks, stride 0x35E0, vtable 0x686570) and 183 near 0x1C27614, writer
  unknown; black streaks across the sky (GS or VU1); unfilled lap-time box; sim frozen; untouched checker counts
  (short_float_calls 63, float_params 638, wide_returns 8).
- Next order: NaN writer (GT4_WATCH_EXEC_DATA at func_0041B898) -> org+0x900 / raceStart -> 3.4-3.8 streaks and GS ->
  4.4-4.5 -> 5 -> 6 -> 7. Probe flags and commits are listed in docs/HANDOVER.md.

---------------------------------------------------------------------------------------------------------------

## Conflicts and unverified claims in the inputs (read first)

C1. **What 3D50/3EA0 are.** The vu1 and sim maps (and docs/HANDOVER.md, gt4pc-status.html) treat the untranslated
    programs 3D50/3EA0 as the black-world blocker or "world and car geometry". The render3d map shows they are
    entered by MSCALF from `func_004A81A8` (0x4A883C, imm 0x7AA) and `func_004A9470` (0x4A9CF8, imm 0x7D4) via
    the tiled copy/blur routine `func_004A7D90`, i.e. post-effect. No lit-model programs (0x1508, 0x10A8, 0x5B0,
    0x788, 0x960) appear in the race vu1stats window (gt4.log:1128-1133). Plan treats 3D50/3EA0 as a real missing
    feature to fix (task 1.1) but NOT as the world fix. Mark: render3d reading is better evidenced; sim claim
    is UNVERIFIED.
C2. **Why the world is black** has three unproven candidates, none run: (a) three disjoint VU0 register files
    (vu0 map, "blocker", hypothesis only: native 0x49E3E0 writes `gt4_vu0_vf[20..23]`, recompiled
    `func_003E3458` reads `hal::Vu0().vf[20]`); (b) ABI mismatch in `CourseData__render_course_for_renderer`
    (0x396AD0; the only CONFIRMED defect on the path); (c) degenerate/NaN matrices from the never-started
    simulation (render3d: 15-prim batches at box 320,224-320,224; sim: ~7384 NaN words in RaceCarModel
    objects). Task 3.1 (counters) decides between them before anyone edits.
C3. **Sim "frozen" vs "never started".** The sim map shows the race never leaves pre-start; event 4 is never posted
    (`RaceOrganization__racePreUpdate` 0x3C02F8; `RaceBase::initialize` 0x387FB0 stores request = -1 at 0x38842C).
    Root cause of the skipped start is UNVERIFIED (moderate-low confidence). Task 4.1 is analysis first.
C4. **VU0 "blocker" label vs the 2D HUD working.** The HUD draws fully while hand-written natives and recompiled code
    already disagree on VU0 state; so the VU0 split only matters for functions that read vf20-31 across the
    boundary (51 recompiled functions, e.g. 003B7C98, 00451238, 003E7F08, 0049F4C8, 004A7A00). Impact UNVERIFIED.
C5. **Interpreter vs microVU.** PCSX2 default is microVU; GT4 uses vuClampMode 2 (GameIndex.yaml:522-523, recompiler
    only). Foundations model the interpreter (vu_float.h) with only `vu_rec_clamp1` for the recompiler; XTOP/XITOP
    backup differs between backends (vu_intctrl.h has a `microvu_xtop_backup` switch). The plan's parity target is
    microVU. Where the two differ, cite both and pick microVU.
C6. **EFU rows** in vu_divconv.h are reproduced against host libm pow() only (34/34), not hardware captures. Hardware
    sticky DS/IS and RNEXT ft=vf00 are UNVERIFIED. ps2tek says exponent 255 is a normal value; the PCSX2 model
    clamps it. The model is a PCSX2 reference, not hardware.
C7. **Struct-offset checker** final result is 6 mismatches (all one bug: libio `__fmtflags` is 8 bytes on EE,
    4 on x86-32). Recall measured only by 2 mutations; jump-table functions downgrade C-ONLY to informational
    (func_00503FD0 dismissed without tracing s0). So "0 other mismatches" is NOT proof of correct offsets.
C8. **Perf has no measured profile.** The perf map ranks by static estimate. prof.txt cannot be symbolised (map file
    stale). Its text was truncated in the input after item 7; items on build layer and IPU are as given.
    Perf tasks start with measurement (5.1).
C9. **Inputs truncated:** host64 verifier text and the perf map's last paragraph were cut off in the briefing;
    nothing in this plan depends on the missing text.
C10. **`build/vu1_micro.bin` provenance** is not reproducible from `build/core/ram.bin` (16304 of 16368 bytes differ:
    the ram.bin snapshot is not the uploaded image). Hash/ provenance task 1.7 addresses it.
C11. GS map says RTV/DSV heaps hold 64 each and 54 targets + 22 Z buffers already created in 35 s: overrun is
    imminent/likely, yet the run has not crashed. Whether the overrun is already happening is UNVERIFIED (no
    D3D12 debug-layer run).
C12. vu1 worklist item "D=0x20?" for divFlag carries a question mark: the D/I status bit values must be taken from
    VUops.cpp:930-1005 / microVU_Lower.inl:15-135 / ps2tek.html:2811-2812 before coding (task 1.5).

---------------------------------------------------------------------------------------------------------------

## Foundations already delivered (verified, untracked in git; do not redo)

| Deliverable | Files | Verify command | State |
|---|---|---|---|
| vu_float model | src/vumath/vu_float.h, tests/vumath/test_vu_float.cpp, build_float.sh | `bash tests/vumath/build_float.sh` | 732 checks, hash DEFE71EB, 4 builds; includes read-only differential against src/hal/vu1_rt.h |
| vu_divconv model | src/vumath/vu_divconv.h, test_vu_divconv.cpp, build_divconv.sh | `bash tests/vumath/build_divconv.sh` | 841 checks, hash B221CB60 |
| vu_intctrl model | src/vumath/vu_intctrl.h, test_vu_intctrl.cpp, build_intctrl.sh | `bash tests/vumath/build_intctrl.sh` | 177 tests/414 checks |
| struct offsets | tools/check_struct_offsets.py, docs/audit/struct_offsets.md | `py -3 tools/check_struct_offsets.py --selftest` and `--all-overrides` | 6 true mismatches (ios ctors 0x591248, 0x592E40, 0x5933E0) |
| hw registers | src/hal/ps2_hw.h, tools/check_hw_addresses.py, tests/hw/test_ps2_hw.cpp, docs/audit/hw_addresses.md | `py -3 tools/check_hw_addresses.py --md docs/audit/hw_addresses.md` | 333 ps2tek + 575 source citations verified; 257 MATCH, 16 RANGE, 8 UNKNOWN (data words) |
| 64-bit | src/hal/guest_types.h, tools/check_64bit.py, tests/hw/test_guest_types.cpp, docs/audit/host64.md | `py -3 tools/check_64bit.py --selftest` | 117 checks; header included nowhere yet |

Known port-vs-PCSX2 divergences already demonstrated by the differential test (inputs to phase 1):
MAX/MINI flag push and clamp; status D/I (0x30) dropped by VuWrite (keeps old&0xFC0, PCSX2 VUops.cpp:62 keeps
0xFF0); round-to-nearest vs chop MXCSR 0xFFC0 (Pcsx2Config.cpp:37-41,604); OPMSUB writes w=0; OPMULA writes ACC.w;
CLIP float vs integer compare (96 of 2197 edge cases differ; VUops.cpp:909-925).

Known gaps in foundations: tests/hw/test_guest_types.cpp:109-113 mirrors the header formula (tautology);
`gvtable_entry.index` (+2) unverified; ee-gcc WCHAR_TYPE unverified (libio_legacy.h:155 says `int`).

---------------------------------------------------------------------------------------------------------------

## Phase 0: hygiene and guards

### 0.1 Baseline B0 snapshot [S, S-size, risk L]
- Goal: freeze numbers every later task is compared to.
- Files: none changed. Output kept in scratchpad, summarised in the task report.
- Change: none. Run LOOP once on the clean tree. Record: stub count (`build/game/link.md`, 148), `grep -c "stub calls"`,
  the 'vu1: no translated code at 3D50/3EA0' lines (gt4.log:291,293), vu1stats line (gt4.log:1128-1133),
  vsyncs/presented frames, prims per frame, count of 'new frame buffer target' / 'new Z buffer', frame_134.png hash.
- Verify: `bash tools/rebuild.sh`, `tools\route_arcade.cmd 4`; save `port_arc4/gt4.log` copy as B0.
- Deps: none. Size S.

### 0.2 One-shot guard script `tools/check_all.sh` [P, S, risk L]
- Goal: one command that runs every foundation test so later tasks can prove "no regression".
- Files: NEW tools/check_all.sh (only file).
- Change: run in order: build_float.sh, build_divconv.sh, build_intctrl.sh, check_struct_offsets.py --selftest,
  check_struct_offsets.py --all-overrides (expect exactly the 6 known WIDTH-C until task 6.2), check_hw_addresses.py,
  check_64bit.py --selftest, tests/hw tests; also existing tools/check_float_params.py, check_passthrough.py,
  check_short_float_calls.py (read-only mode, no --fix). Exit non-zero on any failure.
- Verify: `bash tools/check_all.sh`; report each sub-result line.
- Deps: none. Size S.

### 0.3 Vu1 translation completeness guard [P, S, risk L]
- Goal: make "dropped VU1 program" a hard, visible fact.
- Files: NEW tools/check_vu1_coverage.py (read-only).
- Change: scan build/vu1_micro.bin with tools/vudis.py logic; list every 8-byte pair that is code-reachable from
  any MSCAL immediate in the EE image (scan build/core/ram.bin for `0x1400xxxx/0x1500xxxx` VIF MSCAL/MSCALF words;
  vu0 map confirms immediates 0x7AA, 0x7D4 style) and compare with `case` labels in src/hal/vu1_gen.cpp. Report
  untranslated entries (known today: 3D50, 3EA0).
- Verify: `py -3 tools/check_vu1_coverage.py` prints exactly {3D50, 3EA0} before task 1.1 and {} after.
- Deps: none. Size S.

### 0.4 Env-gated race probes [S, M, risk L]
- Goal: observable counters needed by 3.1 and 4.x, off by default (no behavioural change).
- Files: src/game/runtime/model_render.c (around ModelSet2___render :600, Visible() :559-585),
  src/game/runtime/game_native.c (render_course entry), src/hal/vu1.cpp (log mscalSeen once per exit, gif.cpp:125,213),
  src/hal/gs.cpp primlog (add TEX0 CLD/CSA/CSM/CPSM/CBP, TEXA, CLAMP, TEX1, COLCLAMP, PABE, FBA, DTHE, FOGCOL).
- Change: `GT4_TRACE_RACE=1` logs, once per frame: RacePS2Base__render_course entry (arg2, CourseData ptr),
  CourseData__render_course_2 (n, p->model), ModelSet2___render (index, Visible() result 0/1/2, first opcode,
  each func_0049D308 call), func_0049D328 (cmd->count), and gt4_vu0_vf[24..27], gt4_vu0_m, ctx+0xED0/+0xF10.
- Verify: LOOP with GT4_TRACE_RACE unset: log/frame identical to B0 (compare counters). Then with it set: table
  printed. Report actual numbers.
- Deps: 0.1. Size M.

### 0.5 CRT/IO guard for ios `__fmtflags` offset (analysis only) [P, S, risk L]
- Goal: decide whether 6.2 can wait. Disassemble `0x591248`, `0x592E40`, `0x5933E0` and list which race code reads
  ios `_fill/_state/_exceptions/_precision` (rule 4).
- Files: none (report only). Verify: `py -3 tools/ee_dis.py 591248`, compare with `--all-overrides` WIDTH-C lines.
- Deps: none. Size S.

---------------------------------------------------------------------------------------------------------------

## Phase 1: VU0/VU1 correctness against src/vumath, and missing programs

Order inside phase: translator fixes (regenerate vu1_gen.cpp only via tools/vu1_translate.py), then runtime
numerics, then fallback safety, then VU0 unification. Each task regenerates `src/hal/vu1_gen.cpp` and diffs it.

### 1.1 Seed every pair; translate 3D50 and 3EA0 [S, M, risk M]
- Goal: no VU1 program silently dropped (gt4.log:291,293, vu1stats `3D50 x18`).
- Files: tools/vu1_translate.py (seeding at :290-297, :327-338), src/hal/vu1_gen.cpp (generated), src/hal/vu1.cpp:74-81.
- Change: seed all pairs 0x0000..0x3FF0 step 8, catch Unsupported/falls-off only for non-code pairs and drop those
  labels; keep vi15 closure. Extend (not replace) the default seeds. Do not hand-edit vu1_gen.cpp.
- Verify: `py -3 tools/vu1_translate.py build/vu1_micro.bin src/hal/vu1_gen.cpp` prints more than 1821 pairs,
  header contains 3D50 and 3EA0; `py -3 tools/check_vu1_coverage.py` empty; LOOP: no 'no translated code' lines,
  vu1stats shows 3D50 non-zero. Frame diff only expected in post-effect batches (type-4 blur). State explicitly
  that this does NOT fix the 3D world (C1).
- Deps: 0.1, 0.3. Size M.

### 1.2 ILW/ILWR followed by conditional branch uses NEW vi [S, S, risk M]
- Goal: match microVU (microVU_Lower.inl:1156,1197; microVU_Analyze.inl:497-501; microVU_IR.h:137).
- Files: tools/vu1_translate.py:146 (ILW op 0x04), :205 (ILWR x==0x3E): emit no-backup VuSetVi form;
  src/hal/vu1_rt.h only if the helper is missing.
- Branches affected (vu1 map): 3180 32F8 3338 34B0 34F0 3668 36A8 3820 3860 39D8 3A18 3B90.
- Verify: regenerate, `diff` shows only ILW/ILWR lines; new unit test in tests/vumath (3-pair program
  `ilw.x vi02; ibne vi02,vi00`) expects branch on NEW value; `bash tests/vumath/build_intctrl.sh`; LOOP; frame vs
  PCSX2 shot. Note memory rule "branch after FMAND sees new vi": keep consistent.
- Deps: 1.1 (same generated file). Size S.

### 1.3 MAX/MINI must not touch MAC/status; raw-bit semantics [S, S, risk M]
- Files: tools/vu1_translate.py arith() (ops 0x10-0x17, 0x1D, 0x1F, 0x2B, 0x2F), src/hal/vu1_rt.h.
- Change: write vf result without VuWrite flag push (still set vfReady); use PCSX2 fp_max/fp_min integer semantics
  (VUops.cpp:785-798, microVU_Upper.inl:270-272). 83 such pairs in the image.
- Verify: new test case in tests/vumath asserting MAC unchanged and values equal `vu_float.h`
  (+-0, denormal, exp255); `bash tests/vumath/build_float.sh` still 0 failed (differential section now expects
  agreement for MAX/MINI: update the "demonstrated divergence" expectation in the same task); LOOP.
- Deps: 1.2. Size S.

### 1.4 OPMSUB w lane and OPMULA dest; CLIP integer compare [S, S, risk M]
- Files: tools/vu1_translate.py:65-70 (OPMSUB), :105-109 (OPMULA), src/hal/vu1_rt.h VuClip (:134-146).
- Change: OPMSUB writes xyz only; OPMULA ignores dest and leaves ACC.w and w MAC bits (VUops.cpp:841-847);
  VuClip compares sign-magnitude ints with denormal |w|=0x007FFFFF (VUops.cpp:908-925).
- Verify: differential tests in test_vu_float.cpp flip from "divergence demonstrated" to "equal"; run the three
  vumath scripts; LOOP.
- Deps: 1.3. Size S.

### 1.5 FP environment and MAC/status model [S, M, risk H]
- Files: src/hal/vu1_rt.h, src/hal (move FpcrScope from src/vumath/vu_divconv.h), tools/vu1_translate.py.
- Change: run Vu1Exec (and Vu0Exec) under MXCSR 0xFFC0 (Pcsx2Config.cpp:37-41,604; VU1microInterp.cpp:261);
  implement clampE for mode 2 per microVU_Clamp.inl (partially modelled by `vu_rec_clamp1`); add U/O MAC bits
  (VUflags.cpp:16-48), D/I status bits from DIV/SQRT/RSQRT (VUops.cpp:930-1005; confirm values per C12) and keep
  status 0xFF0 on FMAC (VUops.cpp:60-62).
- Verify: `bash tests/vumath/build_float.sh` all differential divergences closed except documented recompiler ones;
  `bash tests/vumath/build_divconv.sh`; LOOP expecting no frame regression (record that); compare one captured
  PATH1 packet (GifPath1 dump) vs PCSX2 for the same frame.
- Deps: 1.4. Size M. Risk H because it changes every float op; do it as the last VU1 numeric change.

### 1.6 P/EFU latency and remaining flag timing [S, M, risk M]
- Files: tools/vu1_translate.py:207-213, vu1_rt.h.
- Change: model ERLENG 24-cycle latency, WAITP, MFP old-P (microVU_Lower.inl:399; ps2tek.html:2920); ILW 4-cycle
  stall; branch VI-backup chain window (microVU_Analyze.inl:505-565). Only where the image uses it (erleng 5,
  waitp 2, mfp 3; fmand 12, fcand 11, fcget 19).
- Verify: hand-built tests in tests/vumath vs `vu_intctrl.h` pipeline; LOOP.
- Deps: 1.5. Size M.

### 1.7 VU1 safety net: image hash, MSCAL mask, fallback interpreter [S, L, risk M]
- Files: src/hal/vu1.cpp (:36-81, :193-203), NEW src/hal/vu1_interp.cpp, tools/vu1_translate.py (emit hash),
  docs note on `build/vu1_micro.bin` provenance (C10).
- Change: hash g_micro[0..0x3FF0) at MPG vs baked hash; mask MSCAL imm with 0x7FF (Vif_Codes.cpp:110); log
  mscalSeen; fallback interpreter built from vu1_rt.h primitives, with D/T/M bits, EFU ops
  (ESADD ERSADD ELENG EATAN* ESUM ERCPR ESQRT ERSQRT ESIN EATAN EEXP) and R ops, cite VUops.cpp:1680-1800,
  3605-3650; use vu_divconv.h for EFU numerics.
- Verify: differential test (translated vs interpreter over every entry, random TOP/UNPACK data) bit-identical on
  vf/vi/MAC/status/clip/Q/P and XGKICK stream; normal run logs 'image hash ok'; corrupted scratch copy runs the
  fallback and logs it; LOOP shows no dropped program.
- Deps: 1.1-1.6. Size L. The interpreter file itself is `[P]` until wired in.

### 1.8 VU0 state unification [S, M, risk H]
- Goal: remove the three disjoint VU0 register files (vu0 map). Hypothesis only for the black world (C2).
- Files: src/hal/vu0.cpp (:83,:152 `gt4_vu0`), src/game/runtime/vu_natives.c:14 `gt4_vu0_vf`,
  gfx_matrix.c:9-10 (`gt4_vu0_m` = vf28..31, `gt4_vu0_vi13`), gfx_matrix.c:159 `g_vu0_mem` (-> Ptr(0x11004000)),
  model_render.c, vu0_micro.c; static_assert(offsetof) between `struct gt4_vu0_regs` (tools/gen_recomp.py:1755)
  and `hal::Vu1`.
- Change: alias to the hal file; no logic changes. VU0 data memory 0x11004000: cite ps2tek memory map before
  touching (UNVERIFIED until cited).
- Verify: `bash tools/rebuild.sh`; `nm build/Release/gt4pc.map` style check that `gt4_vu0_vf`/`gt4_vu0_m` are
  defined only once; GT4_TRACE_RACE shows non-zero vf28..31 inside `func_00451238`; LOOP; compare frame vs PCSX2.
  Report whether the world appears (do not assume).
- Deps: 0.4, 1.7. Size M.

### 1.9 VU0 numerics in natives and macro mode [S, M, risk M]
- Files: src/game/runtime/vu0_micro.c:45 (Recip(0) must be +-0x7F7FFFFF, VUops.cpp:939-952),
  vu_natives.c:69 (Load2), gfx_matrix.c (Rotate 4A7988/4A79B0/4A79D8 uses libm sinf/cosf vs micro 0x0010
  polynomial), tools/gen_recomp.py (`vu0()` float semantics: saturation, denormal flush, rsqrt 0/0 -> +-0
  VUops.cpp:983-996, vclip bitwise gen_recomp.py:812).
- Change: replace hand versions by `gt4_vu0_callms(0x678/0x700/0x858/0x78/0xB8/0xF8)` only if a differential test is
  bit-equal; else fix per cited PCSX2 semantic.
- Verify: tests/vumath cases through old vs Vu0Exec (include w=0 and 0x7FFFFFFF clamp row at RAM 0x6AF790);
  `bash tests/vumath/build_float.sh`; LOOP.
- Deps: 1.8. Size M.

### 1.10 Missing COP2 functions and checker [S, M, risk M]
- Files: tools/gen_recomp.py, tools/recomp_synth_sigs.json, NEW tools/check_cop2.py.
- Change: 004AC260/004AC334 float(float) signatures (sin/cos for mColorFace 00285690); add sub-functions 0049D580,
  0049D728, 0049D970, 0049DA10, 0049DB08, 0049DCB0 and handle the tail-jump chain behind stubbed `0049DA60`
  (skip "second frame"); FBRST (vi28) 0x202 handling (microVU_Macro.inl:396-402,520-538; ResetPath.s:20-22);
  cfc2/ctc2 widened to PCSX2 VU.h:8-22 register list.
- Verify: `GT4_RECOMP_WHY=all py -3 tools/gen_recomp.py 0049DA60 004AC260 004AC334` prints no skip; stub count in
  `build/game/link.md` below 148; `py -3 tools/check_cop2.py` zero unsupported sites; LOOP.
- Deps: 1.8. Size M. Whether the race reaches these is UNVERIFIED (log shows only fclose stub called).

### 1.11 VIF0/VIF1 UNPACK corners and VIF0 hardening [S, S, risk L]
- Files: src/hal/vu1.cpp:96-158 (V3 w from following word, V4-5 forces mode 0: Vif_Unpack.cpp:60-120), src/hal/vu0.cpp
  :117-124 (add MSCNT/ITOP/OFFSET/BASE and other UNPACK formats; serialise Vu0CallMs/Vif0Data with a lock).
  Fill-write behaviour UNVERIFIED: check newVif before touching.
- Verify: table-driven test through Vu1Command comparing memory with Vif_Unpack.cpp; LOOP log must show no
  'vif0: ... not handled' lines.
- Deps: 1.8. Size S.

---------------------------------------------------------------------------------------------------------------

## Phase 2: hardware isolation routing

Goal: SDK (sce*) calls, MIPS asm blocks and register pokes live in clean functions at the boundary
(src/hal), using constants from src/hal/ps2_hw.h. Verified constants only.

### 2.1 Hardware literal inventory against ps2_hw.h [P, S, risk L]
- Files: tools/check_hw_addresses.py (extend), docs/audit/hw_addresses.md. Report the 8 UNKNOWN literals
  (5 in gfx_dma.c/vu_natives.c have no MIPS counterpart: judged data words by context; disassembled 3).
- Verify: `py -3 tools/check_hw_addresses.py --md docs/audit/hw_addresses.md` exit 0; `tools/check_hw_isolation.py`
  output attached (no invocation args known: run with `--help` first; UNVERIFIED).
- Deps: none. Size S.

### 2.2 Route raw pokes in game_native.c through hal [S, M, risk M]
- Files: src/game/runtime/game_native.c (GS CSR writes ~409/415 `*csr = 0x100` and `*csr = 2`; FBRST 0x49FF38
  at :492-501; vu1 upload :429-430), src/game/runtime/gfx_dma.c, src/hal (NEW small wrappers, e.g. hal_gs_csr_write).
- Change: replace literals by `PS2_*` names from ps2_hw.h and by hal calls; no behavioural change in this task.
- Verify: `bash tools/rebuild.sh`; `py -3 tools/check_hw_isolation.py`; `py -3 tools/check_hw_addresses.py`; LOOP
  identical to B0.
- Deps: 1.10. Size M.

### 2.3 GS CSR semantics (write-1-to-clear, RESET, SIGNAL, LABEL) [S, M, risk M]
- Files: src/hal/gs.cpp, src/hal/kernel.cpp:345-352 (VBLANK sets VSINT/FIELD), memory mapping of 0x12001000
  (memory.cpp:110: CSR is plain memory today).
- Change: write-1-to-clear per PCSX2 GS.cpp:31-75 and bits GSRegs.h:286-310; SIGNAL updates SIGLBLID and stalls
  (GS.cpp:50-65); LABEL (0x62).
- Verify: unit test (write 2 to CSR after FINISH, read bit 1 cleared); LOOP: 'boot: N vsyncs' line unchanged,
  CSR.FIELD toggles.
- Deps: 2.2. Size M.

### 2.4 GIF descriptor fixes and path arbitration [S, M, risk M]
- Files: src/hal/gs.cpp GsPacked (descriptors 0xC/0xD not decoded; REGLIST NOP is 0xF not 0xE, ps2tek.html:1475-1494),
  src/hal/gif.cpp (MSKPATH3, PATH priority ps2tek.html:1252-1262, 1505-1515).
- Verify: unit test with crafted tags; LOOP primlog counts unchanged for existing frames.
- Deps: 2.3. Size M.

### 2.5 IPU/IOP isolation (movie only) [S, S, risk L]
- Files: tools/fix_ipu_access.py; func_0054C8F0, func_0054CDF0, func_004A0D98 still trap via vectored handler
  (ipu.cpp:871-906). Extend the transform so they use gt4_ipu_rd/wr.
- Verify: LOOP plus a movie route if one exists (UNVERIFIED which script).
- Deps: 2.2. Size S. Low value for the race goal; schedule last in phase.

---------------------------------------------------------------------------------------------------------------

## Phase 3: 3D world path (VIF1 -> VU1 -> GS) to PCSX2 parity

### 3.1 Decide the cause (diagnostic only) [S, S, risk L]
- Run LOOP with GT4_TRACE_RACE=1 from 0.4. Pass: a table showing the deepest stage reached: n==0 /
  Visible()==0 / mesh submitted to 0049D328; whether matrices are finite and non-zero; result for the car path
  (render_cars 0x340950 -> RaceCarModel -> model_render). Decides 3.2/3.3/3.4. No source edits.
- Deps: 0.4, 1.8 done or skipped. Size S.

### 3.2 ABI fix: CourseData__render_course_for_renderer [S, S, risk L]
- Confirmed defect (MIPS: `swc1 $f12,0x14DC($v0)`, then `jal func_397638` with a0 live): imported source takes
  `(f32 fparg0)` and calls evalVMMethods with no argument.
- Files: NEW src/game/override/race/unit_00394D48/CourseData__render_course_for_renderer.cpp (`(void*, float)`,
  asm label with leading underscore), stores `D_006214DC = dt`, calls `CourseData__evalVMMethods(course)`.
  Read `tools/ee_dis.py 396AD0` and `397638` first.
- Verify: `bash tools/rebuild.sh`; `py -3 tools/check_float_params.py` and `check_passthrough.py` no longer list it;
  log D_006214DC (0.0 from render_course, dt from updatePlay); LOOP; report whether any of 0x1508/0x10A8/0x5B0 now
  appears in vu1stats.
- Deps: 3.1. Size S. (Never edit third_party.)

### 3.3 Float-arg mismatches along the render chain [S, M, risk M]
- Candidates: CourseData__render_model, VisionList__getVoronoi callers, func_0033F1C8 / 0033F2E8 / 0033E6E0
  (decomp `(i,i,i,i,f)` vs recompiled call with all ints). Many checker lines are stale: confirm each with
  `tools/ee_dis.py` first.
- Verify: per function, dis shows which of a0-a3/t0/f12-f14 are read; checker line disappears; LOOP.
- Deps: 3.2. Size M.

### 3.4 ModelSet2___render opcode operand audit [S, M, risk M]
- Only if 3.1 says valid meshes enter but nothing is submitted. Files: src/game/runtime/model_render.c (ops
  40/50/51/54/55/65/66 only skipped pc+=16/4/3; table 0x6AABD0, default handler 0x455900); `Visible()` Behind constant
  and vf23 guard-band vs MIPS 0x4557xx; struct offsets of 0049D328/0049D080/0049D1A0/0049E548 via
  `py -3 tools/check_struct_offsets.py --all-overrides` (per-function invocation syntax UNVERIFIED).
- Verify: per-op operand-size table matches the MIPS handlers; 3.1 counters now reach 0049D328.
- Deps: 3.1. Size M.

### 3.5 GS resource lifetime (blocker for long runs) [S, M, risk H]
- Files: src/host/gs_renderer.cpp (rtv/dsv heaps of 64; TargetFor/DepthFor `nextRtv++/nextDsv++` unbounded;
  textures `nextSrv++ % 4096` aliasing target SRVs and slot 0; lastUse never read).
- Change: heap >=256 or free-list; texture SRV free list with frame fence; key targets/Z by (FBP,FBW,PSM);
  evict by lastUse.
- Verify: LOOP plus a 5-minute run with the D3D12 debug layer (launch option UNVERIFIED), no descriptor errors;
  'new frame buffer target' counter plateaus; report peak GPU memory.
- Deps: 3.1. Size M. Independent of VU work, but it changes the renderer so keep serial.

### 3.6 Z buffer as texture/FRAME (PSMZ24) [S, L, risk H]
- Evidence: gt4.log 'type 6 fbp 12640 fpsm 31 tbp 2240 psm 31 tw 1024 th 512 tex -1' 20 prims/frame.
- Files: src/hal/gs_mem.h (PSMZ32 0x30, PSMZ24 0x31, PSMZ16 0x32, PSMZ16S 0x3A; block XOR 0x18,
  GSLocalMemory.h:479-482, 1141-1143), src/hal/gs_tex.h DecodeTexture, src/host/gs_renderer.cpp (depth readable as
  colour). PCSX2 ref: GSRendererHW.cpp:2216-2227, 3025.
- Verify: primlog for that run shows tex>=0 or fb>=0; frame vs PCSX2 shot.
- Deps: 3.5. Size L.

### 3.7 CLUT buffer, CLAMP, TEX1, TEX2 [S, L, risk M]
- Files: src/hal/gs_tex.h:44-69, src/hal/gs.cpp, src/host/gs_renderer.cpp (sampler is POINT/WRAP; CLAMP/TEX1 stored
  not used; TEX2 never merged GSState.cpp:1886-1900; CLD/CSA/CSM2/TEXCLUT per GSClut.cpp:165-199, ps2tek.html:2116-2122).
- Verify: unit test of CLD=1 load / CLD=0 draw vs PCSX2 CLUT read; blue lap panel (rgba 00000000 box 190,20-448,77)
  vs PCSX2 shot using the 0.4 primlog dump to find which field is the cause (cause UNVERIFIED).
- Deps: 3.5, 0.4. Size L.

### 3.8 Remaining GS state and primitives [S, L, risk M]
- Points/lines/line strips rasterised (56 line prims per sampled frame); TRXDIR handling (GSState.cpp:2281-2312,
  Move() 3058); FOGCOL/COLCLAMP/PABE/FBA/DTHE/DATE/DATM; scissor in batch key; As/FIX above 1.0; CT16 quantisation
  and partial FBMSK. Implement only those that GT4 uses (find via primlog).
- Verify: per feature frame diff vs PCSX2; unit tests under tests/ for TRXDIR 0/2/1.
- Deps: 3.7. Size L.

### 3.9 Parity gate [S, S, risk L]
- Run the arcade route; compare world frame and HUD with PCSX2 shots (tools/pcsx2_drive.py). Report pixel/diff
  numbers, not impressions. Deps: 3.2-3.8 as applicable. Size S.

---------------------------------------------------------------------------------------------------------------

## Phase 4: simulation unfreeze

### 4.1 Why event 4 is never posted (analysis) [P, M, risk L]
- Files read-only: RaceBase::initialize 0x387FB0 (condition at 0x3883F0-0x388450 storing -1 into org+0xB4 at
  0x38842C), RaceOrganization__racePreUpdate 0x3C02F8 (case -1 posts event 24 value 12), RaceBase__updateCommon
  (vtbl +0x278 = 0x389D48 raceStart), mode vtbl +0x28.
- Verify: `py -3 tools/ee_dis.py 00387FB0`, plus the range above; deliverable is a concrete explanation of what posts
  the start for request -1, or a statement that none exists. Compare with how PCSX2 behaves for the same mode
  (Arcade; countdown option m40=2, m41=0).
- Deps: none (static). Size M.

### 4.2 Dynamic confirmation [S, S, risk L]
- `GT4_RECOMP_TRACE=1` run, grep `recomp: first call RaceBase__`; `GT4_WATCH=<hex>@<fn>` on org+0xB4 (object
  addresses vary per run: 0x1BE03D0, 0x1BF50A0 seen). Confirm which thread calls the Task step (vtbl+0x60 at
  0x101308 via iterators 0x100EE0/0x100F50/0x100FC0, lists 0x617CB8/0x617CF8).
- Verify: log shows first-call lines or absence; watchpoint names the writer. Pass = org+0xBC counts down or
  raceStart logged. Deps: 4.1, 0.1. Size S.

### 4.3 NaN source in RaceCarModel objects [S, M, risk M]
- 6 objects (first 0x1BE1EF4, vtable 0x67DE00), NaN offsets around +0x1A0 and +0x35E0 steps; ~7384 NaN words in
  0x1BE0000..0x1D00000 constant across snapshots. Use check_float_params.py, check_short_float_calls.py,
  check_passthrough.py (no --fix) on the filling code; memory notes (x87 float-return leak; emms fix in ui_natives).
- Verify: `GT4_SHOT_RAM=1` dump: NaN count (0x7FC00000/0xFFC00000) drops substantially; tach/car transform finite.
- Deps: 3.2 (similar ABI class), 4.1. Size M.

### 4.4 Apply the start fix (override, ABI/hardware-boundary only) [S, M, risk M]
- Depends on 4.1's finding. Overrides live in src/game/override/ and must not change decomp logic (rule 1).
  If the cause is a missing RPC server answer (PBGM 5042474D funcs 1,2,4,7,8,9; VOIC 564F4943; MPG2 4D504732;
  SPUP/SPUT 53505550/53505554, 'answering zeros'), bind native servers; low prior (no wait on them found).
- Verify: LOOP: RaceBase fields (+0xD30, +0xD34, +0xD44, +0xD4C, +0xD80, +0xCD0) change between 90 s and 139 s
  RAM dumps (before: only 1707 of 6,815,744 words differ); lap timer/box shows text instead of the opaque blue
  rectangle (that is a GS item, 3.7).
- Deps: 4.1-4.3. Size M.

### 4.5 Stubs on the race path [S, M, risk L]
- Stubs of interest: 00349418 (via 00349F48), 0040FC78 (via 00410630/00410E60), 00490D08, 00492EF0, 004AC034,
  00498E48, 004A0738; 0x5C1B98 is a dynamic_cast failure path. Only implement when a run logs the stub call.
- Verify: log 'unimplemented' lines; stub count in link.md. Deps: 4.4. Size M.

---------------------------------------------------------------------------------------------------------------

## Phase 5: performance to full speed

All tasks start from measurement; do not optimise by static ranking (C8).

### 5.1 Measurement harness [S, S, risk L]
- Files: src/hal/log.cpp or a new profile hook; env `GT4_PROFILE=1`. QueryPerformanceCounter around Vu1Exec,
  GsKick, texture decode, renderer submit, per-syscall histogram, ms/frame at 1x speed (current logs are 4x).
- Verify: `tools\route_arcade.cmd 1` (speed flag UNVERIFIED; GT4_SPEED env exists), 60 s race, report ms/frame
  avg and p99 and a ranked table. Symbolise prof.txt only after rebuilding the map. Deps: 4.x done. Size S.

### 5.2 Kernel/thread hot spots [S, M, risk M]
- Evidence (static, unmeasured): GetThreadId (0x2F) ~1,550/vsync; every syscall takes a recursive mutex + GetCurrentThreadId
  + GetTickCount64 (kernel.cpp:118-122); timer thread 1000 wakeups/s (kernel.cpp:331-338); DMAC thread spins
  (dmac.cpp:211-236, YieldProcessor then Sleep(0), ABOVE_NORMAL); VIF1 stall loop (gif.cpp Vif1Interrupt);
  two getenv per thread block (kernel.cpp:227,231); synchronous log flush per line (log.cpp:75).
- Change: fast path for GetThreadId; wait on an event in DMAC thread; cache getenv; GT4_LOG_ASYNC default.
- Verify: 5.1 table before/after; vsync count unchanged; LOOP result identical (determinism). Deps: 5.1. Size M.

### 5.3 GS front-end cost [S, M, risk M]
- std::mutex per register write; per-prim cache lookup/page validity scan; per-chunk page stamping twice and
  per-pixel diff in Upload (757,695 uploads in 5.4 s of boot); decode+hash on EE thread; GL texture cache clear
  at 2048 entries (gs.cpp GsEndFrame). Renderer: committed upload buffer per texture, 3x vertex expansion of strips
  (gs_renderer.cpp), silent prim drop at kMaxVertices (1<<20).
- Verify: 5.1 numbers, frame hash identical to pre-change; primlog counts unchanged. Deps: 3.5, 5.1. Size M.

### 5.4 VU1 hot path [S, L, risk H]
- Fully scalar vu1_gen.cpp, per-pair bookkeeping (pbk/bk, cyc++, VuStall x2), VuWrite pushes MAC/status on 1,009
  sites with only 53 flag reads; compiled by MSVC cl /O2 (perf map) while rest uses clang (tools/port_build.py:55).
  Plan: basic-block translation, static flag/Q/P instance resolution (microVU mVUsetFlags), SSE FMAC per pair,
  bulk GifData per XGKICK (gif.cpp:229-239).
- Verify: bit-identical output vs the 1.7 differential test on all entries; 5.1 shows Vu1Exec ms/frame before/after.
  Deps: 1.7 (fallback/diff harness), 1.5, 1.6, 5.1. Size L. Do only if 5.1 ranks VU1 high.

### 5.5 Call/recomp overhead [S, S, risk L]
- gt4_fcall (game.cpp:103-146): 190 call sites; call_once + two binary searches; no-signature path takes mutex +
  std::set lookup (6 targets in race log). Resolve at link time. Verify: 5.1. Deps: 5.1. Size S.

---------------------------------------------------------------------------------------------------------------

## Phase 6: 64-bit readiness

### 6.1 Include guest_types.h and start migrating guest-visible types [S, L, risk M]
- Files: src/hal/guest_types.h, tools/check_64bit.py (7749 layer-1 hits, 441 oracle diagnostics today),
  tools/port_import.py transforms; src/hal/memory.cpp (static_assert 32-bit mapping).
- Change: incremental: hal first (u32 guest pointers), then runtime natives, then imported decomp via transforms.
  Constant `GT4_GUEST_BASE` path and real mapping are untested on x64 (known gap).
- Verify per step: `py -3 tools/check_64bit.py --selftest`, `py -3 tools/check_64bit.py` hit counts decrease
  monotonically, `bash tests/hw/` builds on i686 and x86_64, LOOP unchanged.
- Deps: phases 0-5 stable. Size L, done in many S slices (one directory per slice).

### 6.2 Fix ios `__fmtflags` layout mismatch [S, S, risk M]
- Files: libio constructors 0x591248 (istream), 0x592E40 (ostream), 0x5933E0 (iostream); fix with a fixed-width
  guest type (u64 field in the import transform / override), never by editing third_party.
- Verify: `py -3 tools/check_struct_offsets.py --all-overrides` WIDTH-C count drops from 6 to 0; `--selftest` still
  passes; hand-check with `tools/ee_dis.py` (`sd a1,0x10(t0)`); LOOP. Deps: 0.5. Size S. May move up if 0.5 shows
  race code reads these fields.

### 6.3 Close guard gaps [P, S, risk L]
- Replace the tautological `guest_addr_ok` test (tests/hw/test_guest_types.cpp:109-113) with literal bounds;
  verify `gvtable_entry.index` (+2) against RAM; cite ee-gcc WCHAR_TYPE or keep UNVERIFIED; trace s0 in
  func_00503FD0 (0x504038 `lw a0,0x48(s0)`) and add more mutation cases to check_struct_offsets.py selftest.
- Verify: tests pass on i686 and x86_64. Deps: none. Size S.

### 6.4 x64 smoke build [S, M, risk H]
- Build the hal + natives for x86_64 with GT4_GUEST_BASE; boot to the menu only. Report failures as failures.
  Deps: 6.1. Size M.

---------------------------------------------------------------------------------------------------------------

## Phase 7: structure cleanup

### 7.1 Split/remove dead and duplicated code [S, M, risk L]
- Remove debug probes left in (perf map: 'TEMP' = 0, 'gt4_dbg3' = 0; Log() 102 call sites, all rate-limited);
  decide the fate of the not-linked decomp render_world.cpp vs recompiled version; dedupe gt4_vu0_regs layout;
  reduce 109 sources skipped by check_struct_offsets (102 without PS2 address: add a map).
- Verify: `bash tools/check_all.sh`; LOOP identical to previous gate. Deps: all earlier. Size M.

### 7.2 Docs [P, S, risk L]
- Update docs/HANDOVER.md and gt4pc-status.html with corrected world-blocker claims (C1, C2), final task results,
  and the audit tables. Files: docs/ only. Deps: any. Size S.

### 7.3 Build layer [S, M, risk M]
- Consolidate build scripts: tools/rebuild.sh, tools/port_build.py, CMakeLists.txt (/arch:SSE2 vs clang scalar
  SSE); decide one compiler for vu1_gen.cpp. Verify: clean rebuild time, LOOP. Deps: 5.4. Size M.

---------------------------------------------------------------------------------------------------------------

## Parallel-safe set (touch only isolated new/test/doc files; run while the main tree builds elsewhere)

0.2, 0.3, 0.5, 2.1, 4.1, 6.3, 7.2, plus the interpreter source of 1.7 until wired in. Everything else is `[S]`.
Rule: a `[P]` agent must not run `tools/rebuild.sh` and must not modify any file under src/ that is linked into gt4pc.exe.

## Order at a glance

0.1 -> {0.2, 0.3, 0.5, 4.1 in parallel} -> 0.4 -> 1.1 -> 1.2 -> 1.3 -> 1.4 -> 1.5 -> 1.6 -> 1.7 -> 1.8 -> 1.9 ->
1.10 -> 1.11 -> 2.2 -> 2.3 -> 2.4 -> (2.5) -> 3.1 -> 3.2 -> 3.3 -> 3.4 -> 3.5 -> 3.6 -> 3.7 -> 3.8 -> 3.9 ->
4.2 -> 4.3 -> 4.4 -> 4.5 -> 5.1 -> 5.2 -> 5.3 -> 5.4 -> 5.5 -> 6.2 -> 6.1 -> 6.4 -> 7.1 -> 7.3.

Shortcut note: because 3.1 is cheap and decides the biggest unknown, the lead may run 0.4 + 3.1 right after 0.1
and then continue in the phase order; this does not change the phase ordering for edits.

## Per-task reporting contract

Every task report states: files changed; exact commands run; tail of build output; relevant log lines before/after
versus B0; frame/PCSX2 comparison result (numbers); checker output; items marked UNVERIFIED; failures as failures.

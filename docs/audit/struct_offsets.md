# Struct-offset audit (decomp/override C vs original MIPS)

Tool: `tools/check_struct_offsets.py` (see its docstring for method and limits). No source was changed.

## Re-run

    py -3 tools/check_struct_offsets.py --selftest
    py -3 tools/check_struct_offsets.py --all-overrides [--json OUT] [-v]
    py -3 tools/check_struct_offsets.py FUNC|ADDR|path [...]      (also --list FILE)

## Run summary (`--all-overrides`, ~15 s)

    sources: 747  functions checked: 638  skipped sources: 109
    functions with asm-tracked accesses: 338  with C-tracked accesses: 343  clean: 635
    asm accesses tracked: 1719  C accesses tracked: 1751  parameter records cross-checked against -fdump-record-layouts: 286
    mismatches: WIDTH-C=6  (total 6 in 3 functions)
    informational: COPY=1, JT-UNTRACKED=8, NOTE=1, UNDECLARED=4
    tool errors: 0
    skipped: compile failed=7, no function with a known PS2 address=102

Self-test: 11 known-good functions clean (asm and C accesses present in each), unit checks, and two
mutation checks (a deliberately broken copy of func_00104B68 must be reported: fields shifted by 4 ->
C-ONLY; a 4-byte field widened to 8 -> WIDTH-C).

## Precision loop

First full run reported 28 mismatch lines. All 28 were hand-checked against `tools/ee_dis.py`:

| function | lines | verdict | why |
|---|---|---|---|
| func_0026F060 | 4 | false positive | the original ends at 0x26F0A8; `j func_26F2B8` (tail call) made the tool read on into the next function |
| func_00414D88 | 4 | false positive | same: `j func_414DC0` tail call, reported stores at 0x414E2C+ are in the callee |
| RaceChampionshipInformation__finishEntryCar | 1 | false positive | same (0x3EEDCC is past the end at 0x3EE7BC) |
| func_003721D8 | 2 | false positive | same (0x372AF8 is past the end at 0x372970) |
| func_005087D0 | 2 | false positive | same (0x508960 is past the end at 0x508840) |
| RaceInformation__randomEnemyPickup | 1 | false positive | alloca (`subu sp, sp, v0`) discarded the spill slot; `lw v0,0(fp)` / `lw v1,0x60(v0)` at 0x3BB668 does read info->sub |
| func_0017C348 | 4 | false positive | jump-table function: 0x18/0x2C/0x30 are real accesses through untracked s-registers (0x17C6E4, 0x17C704, 0x17C744), 0x24 is `addiu s1,s2,0x24` (&self->aux, 0x17C910) |
| execute0 (0x321428) | 3 | false positive | jump-table function: 0x28/0x2C are loads at 0x3214C8/0x321674, 0x30 is `addiu a0,s3,0x30` (0x321668), address only |
| func_00503FD0 | 1 | false positive (existence of the access verified, register aliasing to param 4 not traced) | `lw a0,0x48(s0)` at 0x504038 in a jump-table function |
| istream / ostream / iostream ctors | 6 | TRUE | see below |

Precision of the first run: 6/28 = 21%. Fixes (all in the tool): tail-call-aware function extent, sp-slot
survival across alloca, `jumptable` functions downgrade C-ONLY to an informational JT-UNTRACKED when the
function touches that offset with any non-sp base, address-of (`addiu`) counts as touching a field
(ADDR-TAKEN). Final run: 6 reported, 6 hand-verified true = 100% (the 28 line hand check above plus the
mutation checks make up the evidence; the 22 removed lines were each confirmed false by the table).
Recall is limited by the documented tracking limits, not measured beyond the mutation checks.

## Verified true mismatches

`istream::istream` 0x00591248, `ostream::ostream` 0x00592E40, `iostream::iostream` 0x005933E0
(`build/game/src/libstream/unit_0057A128/func_005912xx.cpp` family, libio `struct _ios_fields`).

Original (0x591248, `t0 = this + 8`, the ios subobject): `addiu a1,zero,0x11` / `sd a1,0x10(t0)` at 0x591288 stores
the 8-byte `__fmtflags _flags`; `sh a0,0x18(t0)` (0x591284, a0 = 0x20) stores the 16-bit `_IO_wchar_t _fill`;
`sb 4,0x1A(t0)`, `sb 0,0x1B(t0)` store `_state`/`_exceptions` bytes; `sw 6,0x1C(t0)` stores `_precision`.
The same sd/sh/sb/sw sequence is at 0x592E70-0x592E8C (ostream) and 0x593430-0x593444 (iostream).

C: `typedef unsigned long __fmtflags;` (func_00591248.cpp line 569) and `_IO_wchar_t` = `_G_wchar_t`/`short`.
On the EE `unsigned long` is 8 bytes (the original uses `sd`); built for 32-bit x86 it is 4. Clang's layout
therefore has `_flags` 4 bytes at this+0x18 where the original has 8, and every following ios field
(`_fill`, `_state`, `_exceptions`, `_precision`, `_arrays`) is 4 bytes lower than in the original
(C `_fill` halfword at this+0x1C, original at this+0x20; C 4-byte field at this+0x20 vs original `sh`).
Reported lines (3 functions x 2): WIDTH-C at the `_flags` offset (asm 8 vs C 4, 64-bit hazard class) and at
the `_fill` offset (asm 2 vs C 4). The ostream/iostream lines are the same defect at their `this`
displacement; the reported "C width 2" at the sd offset is the shifted `_fill`.
Impact: anything that touches an `ios` through the game's guest-visible layout (SDK or game code reading
`_flags`/`_fill`/`_precision` at original offsets) sees fields 4 bytes off; the ios subobject size also differs.
Not fixed here (scope); a fix is making `__fmtflags` a fixed 64-bit type (`unsigned long long`, 8-aligned) in
that libio header copy.

Informational lines (not mismatches): 8 JT-UNTRACKED (jump-table functions the tool cannot track through),
4 UNDECLARED (asm touches a `pad` array region), 1 COPY (asm block copy).

## Limits worth knowing

* Only `parameter + constant` bases, integer params in a0..a7 by IR signature; see the tool docstring.
* Jump-table functions are analysed without tracking in the table-reached code; C-ONLY there is only reported when
  nothing in the function touches the offset at all.
* Functions whose address cannot be resolved (102 sources) and sources that do not compile with the port flags
  (7) are skipped and counted, not hidden.
* `--runtime` is out of scope.

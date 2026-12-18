# Building the game code

The game's own code is gt4-decomp's C/C++, compiled natively for x86-32. Nothing from the decomp is
edited or forked: a pinned checkout is imported through mechanical rewrites, and anything that needs
more than that gets an override file in this repository.

```bat
git clone https://github.com/gustavocanepa/gt4-decomp third_party\gt4-decomp
git -C third_party\gt4-decomp checkout <commit in src\game\decomp.lock>
py -3 tools\port_import.py     :: -> build\game\src, build\game\include, manifest.json
py -3 tools\port_build.py      :: -> build\game\obj, triage.json, triage.md
py -3 tools\port_link.py       :: -> build\game\gt4game_linkcheck.exe, link.json, link.md
```

Compiler: LLVM 23.1.5 (official release, unpacked into `tools\llvm\`: `clang.exe`, `lld-link.exe`,
`llvm-nm.exe`, Clang's built-in headers). A full compile takes about 13 minutes on 16 threads. Later
runs compile only sources whose import changed, unless you pass `--force`; after a header change, use
`--force`.

The import reads the game's code image from the disc once: `py -3 tools\core_dump.py <disc.iso>` writes
`build\core\ram.bin`, and `py -3 tools\syscalls.py > build\core\syscalls.txt` lists its kernel calls for the link.

On Linux `linux/build.sh` runs all of it (and CMake, `cmake/linux-x64.cmake`), with the Linux build of the same
LLVM in `tools/llvm` and the MSVC CRT and Windows SDK from xwin in `tools/winsdk`, both fetched against the
checksums in `linux/toolchain.env` (`linux/README-LINUX.md`). `tools/host_toolchain.py` is where the tools find
LLVM and the Windows SDK on either system (`GT4_LLVM`, `GT4_WINSDK` point elsewhere). The runtime's sources take
the Windows SDK's and MSVC's headers with `-idirafter`, after Clang's own: MSVC's `<emmintrin.h>` declares the
`_mm_*` intrinsics as functions nothing defines.

## Import (tools/port_import.py)

| Rewrite | Why |
|---|---|
| `long` -> `long long` (code only, not `libstream/`) | ee-gcc's `long` is 8 bytes; this target's is 4. Struct layouts and 64-bit arithmetic depend on it. |
| asm labels get the `_` C prefix | i686 C symbols are `_name`; `__asm__("func_X")` labels must name the same symbol |
| one-instruction MIPS idioms -> C | `min.s max.s abs.s neg.s sqrt.s rsqrt.s add/sub/mul/div.s mov.s plzcw mtc1 mfc1 pref sync ei di vnop` |
| m2c's guessed libc declarations dropped | `s32 memcpy(s32, s32, s32); /* extern */` conflicts with the real declaration |

Headers: `build/game/include` is upstream `include/` with `src/game/include/` laid over it as one
tree. Upstream headers include their siblings by quoted relative path, which a separate override
directory would miss. Port headers so far:

- `gt4port_prelude.h` (force-included)
- `m2c_macros.h` (real `MULT_HI`, `CLZ`, ...; upstream's return 0)
- `spr.h` (scratchpad at its PS2 address)
- `ee_kernel.h` (no `$gp`, no interrupt-exit asm)
- `stl/stl_iterator.h` (stream iterators fenced off)

A file at `src/game/override/<path under src/>` replaces that upstream source entirely. This is
where hardware-touching functions get their native versions.

## Compile (tools/port_build.py)

Target `i686-w64-windows-gnu`: GCC struct and bitfield layout and Itanium C++ names (close to
ee-gcc's), in COFF objects that lld-link combines with the MSVC-ABI host code over a C interface.

| Flag | Why |
|---|---|
| `-fwchar-type=int -fsigned-wchar` | EE `wchar_t` is a 4-byte int; MinGW's is 2 |
| `-fno-auto-import` | data symbols are absolute addresses; no `.refptr` indirection |
| `-fwrapv -fno-strict-aliasing` | MIPS integer wraparound; m2c output type-puns |
| `-msse2 -mfpmath=sse` | single-precision float without x87 excess precision |
| `-fno-exceptions -fno-rtti` | the game's own RTTI and EH tables are data at their PS2 addresses |

## Link (tools/port_link.py)

How each undefined symbol is resolved:

1. **`D_XXXXXXXX` and data names in the symbol tables:** COFF absolute symbols at the PS2 address,
   because the data is mapped there (`src/hal/memory.h`). This covers vtables (`_ZTV<Class>`) too.
2. **Named functions** (`memcpy`, `__builtin_new`, script natives from `config/adhoc_methods.txt`,
   C++ references to `func_X` and its constructors and destructors): `/alternatename` to the native
   `func_<address>`.
3. **PS2 functions no compiled source defines:** a stub that reports the call and exits
   (`src/game/runtime/unimplemented.c`). As override sources land, the stubs disappear.
4. **Compiler runtime:** `src/game/runtime/rt.c` (64-bit division, float conversions, MinGW's stack
   probe and alloca, `sqrtf`, `wcslen`).

The link check is a real `lld-link` of every game object into `gt4game_linkcheck.exe`. Its entry
point only prints that the link resolved; it does not run game code. That starts in M2.

## Moving the pin

Done once so far (2026-12-05, `6ac7a9a` to `07cc0dfc`). The runtime's recompiled functions
(`src/game/runtime/recomp_gen*.c`) win the link over decomp objects, so new upstream C only takes
effect once its function leaves the recompiled set.

1. Record a baseline physics trace (`tools/phys_run.ps1 -Out ... -Exe <copy of the current exe>`).
2. Check out the new commit, update `decomp.lock`, then `port_import.py` and a full `port_build.py`.
3. Delete objects under `build/game/obj` whose source upstream renamed or deleted (an import now
   removes them with the source it drops, but objects older than that change stay).
4. Run the `tools/check_*.py` checkers and `tools/proto_order_check.py` on the new import and on a
   worktree of the old pin, and diff the outputs. Each new finding comes from a new definition
   that disagrees with how callers declare it, or from new code calling something declared
   differently. Either fix the caller (an override) or list the new source in
   `src/game/decomp_hold.txt`, which keeps it out of the import.
5. List the new functions that compile and are clean in `tools/recomp_to_decomp.txt`, then
   `bash tools/rebuild.sh --recomp`. Compare the stub list and the link's unresolved symbols with
   the old build's (upstream renames break the C names overrides use).
6. Diff a new physics trace against the baseline (`tools/phys_trace.py diff`), then run
   `tools/race_check.ps1`.

## Known issues (tracked in docs/ROADMAP.md)

- **47 duplicate definitions**: some sources also define helpers they inlined. The link keeps the
  first definition (`/force:multiple`); it should keep the owning file's.
- **libstream keeps a 32-bit `long`**: its long and long long overloads are distinct on the EE.
  Formatting of 64-bit values through iostream may be wrong; the game uses iostream little.
- **iostream methods with gcc 2.96 names** (`flush__7ostream`) do not match Itanium references
  (`_ZN7ostream5flushEv`) and are stubbed. That needs a gcc2-to-Itanium name map.
- **Function pointers in data**: vtables and callback tables in PS2 data still hold PS2 code addresses.
  Relocating them to native functions is the first M2 task.

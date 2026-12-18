# 64-bit host safety audit (host64)

Scope: vocabulary header `src/hal/guest_types.h`, scanner `tools/check_64bit.py`, selftest
`tests/hw/test_guest_types.cpp`. The header is NOT included anywhere yet; nothing else was changed.

Re-run everything from D:\GT4:

    py -3 tools/check_64bit.py --selftest      # fixtures + header syntax (C/C++, i686/x86_64) + runtime test, both widths
    py -3 tools/check_64bit.py                 # the scan (summary by class)
    py -3 tools/check_64bit.py --list CLASS    # every file:line of one class

## 1. guest_types.h

Rule: nothing whose size depends on the host may appear in a guest-visible layout.
Provides gu8..gu64 / gs8..gs64 / gf32 / gu128 (8- and 16-byte aligned on every host), `gptr`
(uint32_t guest address), `gfnptr` (32-bit code address held in guest data), `GPTR(T)` (plain `gptr`
in C, 4-byte `guest_ptr_t<T>` in C++), `guest_ptr()/guest_addr()` (identity on a 32-bit host,
base+offset on a 64-bit host, base = `GT4_GUEST_BASE` constant or the `gt4_guest_base` variable),
`guest_r8..64/f32` and `guest_w*` accessors, `glong/gulong` (EE `long`, 64-bit), `gsize/gptrdiff/gintptr`
(32-bit), `gvtable_entry {s16 delta; s16 index; u32 fn}`, `gpmf`, and GUEST_ASSERT_SIZE/OFFSET.
Conventions are written at the top of the header.

Evidence for the non-obvious parts:
- `long` is 64-bit on the EE: ps2sdk common/include/tamtypes.h:29-35 (unsigned) and :57-63 (signed),
  as cited in the header.
- vtable entry shape and pointer-to-member-function shape come from the original code, not assumption:
  `0038860C lw v0,8(a1) / addiu v0,v0,0x48 / lh a0,0(v0) / lw v1,4(v0) / jalr v1 / addu a0,a1,a0`
  (delta s16 at +0, fn u32 at +4, this += delta) and `0055ADE4..0055AE08` (index s16 at +2, <0 means
  plain function, else 1-based slot, slot*8, entry at -8). Reproduce: `py -3 tools/ee_dis.py 0038860C +18`.
- wchar_t = 4-byte signed int: cited to the game's own EE libc header third_party/gt4-decomp/include/libio_legacy.h:155 (`typedef int _G_wchar_t;`; same file :150-157 gives size_t = unsigned int, ptrdiff_t = int, wint_t = unsigned int, i.e. the ILP32 guest ABI). ps2sdk has no wchar_t definition; ee-gcc's WCHAR_TYPE is not in the local references (UNVERIFIED). tools/port_build.py:44 only configures the host compiler to match.
- No PS2 hardware address or register is stated or used by the header or test.

Verification (actual selftest output): scanner fixtures 18/18 ok; header `-fsyntax-only` OK for
{i686-pc-windows-msvc, x86_64-pc-windows-msvc, i686-pc-windows-itanium, x86_64-unknown-linux-gnu} x
{C99, C11, C++11, C++20}; tests/hw/test_guest_types.cpp built and run (exit 0) for i686 and x86_64
windows-msvc targets. The test shows the hazard directly: a guest `Node` is 32 bytes on both widths,
the same struct with host pointer types is 32 on i686 and 40 on x86_64.
Limit: the x86_64 test run exercises the base+offset path with a calloc'd window; it does not prove the
real memory.cpp mapping (which currently static_asserts a 32-bit process).

## 2. Scanner results (current tree)

Two layers: a textual scan (comment/string-blanked, casts typed from per-file declarations) and a clang
oracle (`--target=x86_64-pc-windows-msvc -fsyntax-only` over host .cpp and runtime .c).
Scanned: 47 host files, 47 game-side natives, 747 override files (261815 lines). 7749 layer-1 hits,
441 oracle diagnostics. Counts are source lines. Override sources are the imported decomp text, so their
counts are dominated by repeated declarations and are a size indicator, not a to-do list.

| class | host | native | override | total |
|---|---|---|---|---|
| ptr_to_int32 | 9 | 25 | 61 | 95 |
| int32_to_ptr | 0 | 28 | 57 | 85 |
| uintptr_addr | 29 | 25 | 0 | 54 |
| const_addr_ptr | 0 | 227 | 9 | 236 |
| identity_accessor (hal::Ptr) | 29 | 0 | 0 | 29 |
| guest_struct_ptr_member | 0 | 22 | 2175 | 2197 |
| guest_struct_fnptr_member | 0 | 0 | 344 | 344 |
| fnptr_int_cast | 8 | 15 | 35 | 58 |
| long_in_guest_layout | 0 | 2 | 1266 | 1268 |
| host_size_type | 0 | 2 | 2341 | 2343 |
| printf_ptr_as_int | 1 | 0 | 0 | 1 |
| sizeof_pointer | 1 | 0 | 0 | 1 |
| x86_inline_asm | 0 | 5 | 1 | 6 |
| x86_asm_label (`__asm__("_func_..")`) | 0 | 589 | 113 | 702 |
| x86_callconv | 3 | 0 | 272 | 275 |
| x86_context (CONTEXT.Eip/Esp/Eax..) | 52 | 0 | 0 | 52 |
| interlocked_long | 3 | 0 | 0 | 3 |
| x87_mmx_state | 0 | 0 | 0 | 0 |

Oracle (x86_64): ptr_to_int 56 (native), int_to_ptr 306 (native; boot_natives.c 218), CONTEXT members
69 (main.cpp 48, ipu.cpp 19, kernel.cpp 2), static_assert 1 (memory.cpp:8), other 9 (naked asm in rt.c,
redeclared snprintf/memcpy). The oracle sees 0 pointer<->int casts in host code because host code launders
guest addresses through `uintptr_t(...)`, which compiles clean on x64 and silently reinterprets a guest
address as a host address; that is why layer 1 reports 29 `uintptr_addr` + 29 `hal::Ptr` hits in host code.
Note: `x87_mmx_state` is 0 because the one `emms` (src/game/runtime/ui_natives.c:66, the float-return
workaround) is an inline-asm statement and is counted under `x86_inline_asm`; the class matches nothing else.

### Hand-verified hits (20, each opened and read at file:line)

1. src/game/runtime/archive_load.c:187 `int d = (int)t - RW(4);` pointer t cast to int: truncates on x64. TRUE.
2. archive_load.c:505 `node[2] = (int)node;` pointer stored as int into a guest node. TRUE.
3. archive_load.c:94 `((void (*)(void *))fn)(self + d);` int fn called as a function: needs a code-address map. TRUE.
4. src/game/runtime/gs_upload_004A4DE0.c:13 `(volatile uint32_t *)(uintptr_t)0x700021F8u`: address literal as host pointer. TRUE as a hazard. Region VERIFIED: 0x70000000-0x70003FFF is scratchpad RAM, 16 KB (ref_src/ps2tek/ps2tek.html:88 and :42). The meaning of offset 0x21F8 (a DMA write pointer) is game data, not a hardware register, so there is no ps2tek entry for it; it is only the game's convention (comment in gs_upload_004A4DE0.c:1-3).
5. gs_upload_004A4DE0.c:21 `(uint32_t *)(uintptr_t)p` guest address p turned into a pointer. TRUE.
6. src/hal/memory.cpp:8 `static_assert(sizeof(void*) == 4, ...)` pins a 32-bit process. TRUE (and intended today).
7. src/hal/memory.h:38 `Ptr(uint32_t) = reinterpret_cast<uint8_t*>(uintptr_t(address))`, the identity choke point; becomes guest_ptr(). TRUE.
8. src/hal/ipu.cpp:634 `case 0: return &c->Eax;` x86-32 CONTEXT register selection. TRUE.
9. src/main.cpp:99 `reinterpret_cast<const uint8_t*>(uintptr_t(c->Eip))` plus :125 `c->Eip += n`: decoding and skipping an x86 instruction in the exception handler (divide-by-zero path, :122). TRUE; needs Rip and the same decoder.
10. src/main.cpp:176 `c->Dr0, c->Esp` debug-register watch. TRUE (Dr0 exists on x64, Esp does not).
11. src/hal/gs.cpp:329 `_InterlockedOr(csr, long(bit))` TRUE hit, but benign on Win64 (long is 32-bit there); breaks only on LP64.
12. src/hal/kernel.cpp:351 `_InterlockedOr(csr, 0x8), _InterlockedAnd(csr, ~0x2000L)` same: benign on Win64.
13. src/hal/vu1.cpp:68 printf `%04X` of `p`: FALSE POSITIVE. `p` is the key of `std::map<uint32_t,unsigned>` (line 55), not a pointer. Known weakness: structured bindings are not typed by the scanner.
14. src/game/runtime/rt.c:87 `__declspec(naked) void gt4_alloca(void)` with `__asm { pop edx ...}`: x86-32 only. TRUE.
15. src/game/runtime/ui_natives.c:7 `__asm__("_func_0026EE28")`: the 32-bit COFF underscore name. TRUE; x64 symbols carry no underscore, so these labels would need a per-arch prefix.
16. src/game/override/adhoc/hAttribute/hAttribute__structor_0.c:12 `arg0->unk4 = (s32)hAttribute__vtable;` address stored in a 32-bit field. TRUE.
17. src/game/override/adhoc/hClass/func_002F2ED8.cpp:4 `struct VEnt { s16 delta; s16 pad; void (*fn)(...); }`: host function pointer in a vtable entry (12 bytes on x64 instead of 8), exactly what gvtable_entry replaces. TRUE.
18. src/game/override/adhoc/hClass/func_002F2ED8.cpp:6 `struct Obj { char pad[4]; VT *vt; }` data pointer inside a guest object. TRUE.
19. src/game/override/libstream/unit_0054DF90/func_005504C8.cpp:127 `*(volatile s32 *)0x1000F520`: constant address dereferenced. TRUE as a hazard. 0x1000F520 is D_ENABLER, DMAC disabled status, read-only (ref_src/ps2tek/ps2tek.html:172 map, :1675 register description, bit 16 = DMAC disabled; ps2sdk common/include/ee_regs.h:187 `A_EE_D_ENABLER (0x1000f520)`). The write twin 0x1000F590 is D_ENABLEW (ps2tek.html:173, :1676; ee_regs.h A_EE_D_ENABLEW), and the code's `| 0x10000` sets bit 16 as ps2tek documents.
20. src/game/override/libstream/unit_0057A128/func_00591248.cpp:142 `typedef long _G_fpos_t;` newlib header copy: `long` in a guest type (EE 64-bit, Win32 32-bit). TRUE, but only matters if it crosses the ABI.
Also read: src/game/override/network/unit_00494578/func_0054D070.c:16 `__asm__ volatile("sync ei")` is guest MIPS text, not x86, so class x86_inline_asm over-reports there; hObject__structor_1.cpp:12 `sp[0]=(int)p` and hBuiltinMethod__call_const_2.cpp:41 `(RefCounter *)newVal` are TRUE.
Result: 19 of 20 TRUE, 1 false positive (#13), 1 over-classification (the sync ei line).

## 3. Decomp side: what depends on 32-bit (analysis)

Measured by the tool from the current build tree:
- recomp_gen*.c: 12 files, 1721 functions, 49924 dereferences of an integer register used as an address,
  680 integer-called-as-function sites, 42197 `__asm__("_func_XXXX")` underscore labels.
- functable: 31154 entries, all keyed by the underscore labels. absolute.s: 25305 symbols placed at the
  original addresses, 0x0000F85D .. 0x008A2150. 30244 imported source files.
- tools/port_build.py targets `i686-pc-windows-itanium` (GCC struct/bitfield layout, 4-byte signed wchar);
  tools/port_link.py links with `/base:0x60000000 /largeaddressaware /dynamicbase:no` (port_link.py:483), i686.

Dependencies on 32-bit: (a) imported decomp functions take and return `int`/`T*` as 32-bit and the
generated code uses integer registers as pointers; (b) vtables, jump tables, callback tables and
function-pointer fields in guest data hold 32-bit code addresses that are the native function's own
address today (image at 0x60000000, below 4 GB, so they round-trip through `(s32)`/`(void*)`); (c) data
placed at original PS2 addresses by absolute.s must be reachable at those exact 32-bit addresses;
(d) struct layout (GCC/itanium ABI, pointer = 4, Windows long = 4 but EE long = 8) is relied on for
offsets that were verified against the MIPS disassembly.

Ways to a 64-bit host:
- Option A, keep an ILP32 guest ABI: the game side keeps 4-byte pointers; no decomp text changes (rule 1).
  Clang on Windows has no x86_64 ILP32 target, so this means the game image stays 32-bit (i686) and the
  64-bit parts (renderer/HAL) live in another process or behind a thunk layer. Cost: IPC/thunk design.
- Option B, pointer-width rewrite: ~2200 pointer members become GPTR(T), `(int)p`/`(T*)i` go through
  guest_addr()/guest_ptr(), function tables become gfnptr plus a table lookup, and the generators rewrite
  the 49924 register dereferences. Regular and mechanical, but it changes decomp C text, which conflicts
  with rule 1 unless done purely in the transform layer (port_import.py / gen_recomp.py).
- Hybrid: a 64-bit process that reserves the guest window below 4 GB (possible on 64-bit Windows), so
  guest_ptr() stays the identity (GT4_GUEST_BASE = 0) and the 49924 dereferences keep working, while
  native code addresses stop being raw function pointers (move to a 32-bit gfnptr thunk table instead of
  an image at 0x60000000). The struct pointer members and function tables still need the Option B work.
  This is a design assessment, not tested.

## 4. Staged migration recommendation

1. Stage 0 (safe now): adopt guest_types.h in new code only; add GUEST_ASSERT_* to hand-written guest
   structs in src/hal and runtime; run check_64bit.py as a report (no gating).
2. Stage 1 host: replace `hal::Ptr()` (29) and the 29 `uintptr_t(...)` guest-address casts in src/hal with
   guest_ptr()/guest_addr(); move the sizeof(void*)==4 assert behind GT4_HOST64. Identical on i686
   (identity), so testable in the current build.
3. Stage 2 exceptions: put the CONTEXT use (52 hits in main.cpp/ipu.cpp/kernel.cpp) behind one small
   per-architecture layer (Eip/Rip, Esp/Rsp, registers by index) and re-derive the x86 instruction
   decoder for the divide-by-zero path; make interlocked ops take explicit 32-bit types.
4. Stage 3 natives: convert the 25+28 casts and 227 constant-address pointers in src/game/runtime to
   guest_ptr()/accessors; replace asm in rt.c (gt4_alloca, gt4_chkstk_ms) with per-arch code.
5. Stage 4 data model for imported decomp code: choose Option A, B or the hybrid with a prototype that
   boots to the menu. Only then touch port_import.py / gen_recomp.py.
6. Stage 5 `long`: audit every `long` crossing a guest ABI (the newlib `_G_*` typedef copies are probably
   inert) and map them to glong or the 32-bit int types in the transform layer.
Each stage is verified by the scanner counts dropping plus the normal build and a boot run.

## 5. Known limits
- guest_types.h is deliberately not included anywhere yet, and src/hal/memory.cpp:8 static_asserts a 32-bit
  process, so the real guest mapping on x64 and the migration itself are NOT exercised. What is exercised
  (py -3 tools/check_64bit.py --selftest): the variable-base path (tests/hw/test_guest_types.cpp, calloc window), and,
  in the tool's self-test 4/4, the constant GT4_GUEST_BASE path (base 0 and base 0x100000000) over a fixed-address
  VirtualAlloc window, with guest_addr_ok() bounds written as literals (host base +0, +0xFFFFFFFF accepted; +2^32 and -1
  rejected). The guest_addr_ok check in tests/hw/test_guest_types.cpp:109-113 recomputes the header's formula; it was
  outside this task's write scope, so the independent check lives in the tool instead.
- gvtable_entry.index (+2) is not read by the virtual-call sequence (0038860C-00388620); its value in the data tables is
  unverified, so the header treats it as opaque.
- Layer 1 is textual: structured bindings, macros and typedef'd pointers can be missed or misclassified.
- Override counts are inflated by copy-pasted headers; use the host and native columns to plan work.
- Overrides are not compiled by the oracle (they only compile after port_import.py).
- This task did not touch the build, gt4pc.exe or any hardware address; hardware addresses quoted from
  existing files are cited to ps2tek/ps2sdk where an entry exists (hits 4 and 19); any without a citation are marked UNVERIFIED.

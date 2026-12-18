# Progress log

## Night of 2026-11-07/08 (M1 → first boot)

Where it stands: the decomp's game code is compiled natively (x86-32, clang), linked into
`gt4pc.exe` and runs from the real start-up sequence on top of a native EE kernel. It gets into
the library initialisers; it does not draw yet. Each run gets further; the loop is "boot, read
gt4.log, write the native piece it reached, rebuild".

### How to run a boot

```
cmd /c build.cmd Release
set GT4_HEADLESS=1
set GT4_RUN_SECONDS=10
build\Release\gt4pc.exe --boot "SCUS-97328 (1.01).iso"
```

`gt4.log` (working directory) gets: every first call to a function with no native code yet
("unimplemented PS2 function"), every kernel call not implemented yet, IOP RPC binds and calls,
crashes with a stack of native return addresses, and (GT4_RUN_SECONDS) the EE threads with
where each one is. Symbolise addresses with `py -3 -I tools/addr2func.py ADDR...`; read the
PS2 code of a missing function with `py -3 tools/ee_dis.py ADDR` (needs `pip install rabbitizer`
and `build/core/ram.bin` from `py -3 -I tools/core_dump.py <iso>`).

### What was done

Linking and ABI
- The game library no longer replaces host C runtime functions. The decomp carries its own
  newlib (malloc, free, fclose...); under /FORCE:MULTIPLE those had replaced the host's and the
  executable died before main. They are compiled as `gt4libc_*` (port_build.py -D, and the
  importer rewrites newlib's `#define free free`); port_link.py refuses a clash from now on.
- Hand-written SDK libc (memset, memcpy, strcmp, ...) maps to the host CRT
  (port_link.py HOST_EQUIV); cache/kernel-mode housekeeping maps to empty functions (NOOPS).
- Stubs return 0 in eax:edx (they returned garbage before).
- C++ decomp functions (`__Z13func_XXXXXXXXv`) are in the PS2-address function table.
- `/alternatename` chains are collapsed (lld does not follow them).
- Native overrides: a function defined in `src/game/runtime/*.c` replaces the decomp object
  that defines it (port_link.py drops that object).

The game's compile target is now i686-pc-windows-itanium (was i686-w64-windows-gnu). MinGW
made C++ member functions thiscall (`this` in ECX), while the decomp's C half calls methods by
their asm names as plain cdecl functions; MinGW also lays bitfields out the MSVC way. Cygwin
fixes both but pops the struct-return pointer in the callee, which breaks callers that declare
such functions as taking the buffer as a first argument. windows-itanium has none of the three
problems (GCC layout, 8-byte long long, cdecl methods, caller-popped sret).

Decomp-to-native fixes (the decomp matches the PS2 instructions, which hides some ABI facts)
- m2c writes tail calls as `void f(...) { g(...); }`; on the EE g's return value passes through
  $v0, natively it is lost. The importer now makes 109 such wrappers return g's value.
- Arguments passed straight through in $a0 that m2c dropped need a per-file override
  (src/game/override/; one so far: func_00579B60).
- gcc 2.9's hand-spelled va_start (`__builtin_next_arg`/`__builtin_args_info`) now yields a
  native va_list; the SDK printf formatter (0x005AF850) is native over vsnprintf, with EE
  `%ld` (64-bit) passed as `%lld`.

Native EE kernel (src/hal/kernel.cpp)
- All 200 kernel-call stubs forward (number, a0-a3) to gt4_syscall.
- Threads (create/start/exit/terminate/sleep/wakeup/suspend/resume/priority/rotate/refer),
  semaphores, INTC/DMAC handlers, alarms, VSync flag; priority scheduling with one EE thread
  running at a time; a 59.94 Hz VBLANK source. Interrupts are taken at kernel calls or, when
  all threads wait, on the timer thread.
- libkernl's BIOS patching (FindAddress, SetSyscall, kernel memory copies) is answered so it
  completes and patches nothing.

Native hardware windows
- EE registers (0x10000000), VU memory (0x11000000) and GS privileged registers (0x12000000)
  are mapped as plain memory. Nothing acts on them yet: the plan is a device thread that
  watches DMA channel starts (as the hardware runs beside the CPU) and feeds the GS back end.

Native IOP (src/hal/iop.cpp, src/game/runtime/sif_native.c)
- sceSifInitRpc/BindRpc/CallRpc go straight to native RPC servers by server id; calls to a
  server with no native code yet are logged and answered with zeros. Next: the servers GT4
  binds (file system / CD, pad, memory card, libsd sound).

Second half of the night
- Generated stubs had been defining MSVC compiler helpers (`__chkstk`, `__aulldiv`, ...) that the
  windows-itanium objects reference, so the CRT's own were replaced and the exe died before main.
  port_link.py now leaves those to the host (HOST_PROVIDED).
- Global constructors had never run: gcc's .ctors list (370 entries, 0x00616F24) sits in the
  tail of the code section, above 0x00600000, which LoadGame skipped as "code". That tail is now
  placed and relocated, and __do_global_ctors (0x005BC4C8) is native (reports entries with no
  native code). This explains several earlier "object has no vtable" crashes.
- C++ functions that fall off the end without `return` (common in the decomp; on the EE $v0 just
  holds whatever) were compiled by clang as unreachable traps. Now -fno-strict-return, plus
  -fwrapv and -fno-delete-null-pointer-checks for EE integer/pointer semantics.
- Integer division by zero: the EE never traps, x86 does. The exception handler finishes such a
  division with 0 and steps over it (logged).
- sceSifCallRpc's end callback now runs at the next kernel entry, like the IOP reply interrupt,
  instead of inside the call.
- Native CD/DVD file server (src/hal/iop_cdvd.cpp): init, S-commands (clock, media mode),
  sector reads, file search, disk ready, all on the disc image.

- Arguments the EE passes through untouched registers: m2c writes `f()` against an unprototyped
  `T f();` (or a `(void)` one), and wrappers `void f(void) { g(); }`, where on the EE the callee
  still receives the caller's $a0-$a3. port_import.py now forwards the caller's leading 32-bit
  parameters in such calls (about 6300 call sites); parameterless C wrappers take and forward
  a0-a3 (harmless under cdecl). Not covered: a prototyped declaration with fewer parameters than
  the callee really takes (e.g. func_004ACC28 declared as (Obj*), really 6 args); those get
  native versions as boot reaches them.
- STL template instances (tools/stl.py sources) are mapped to their PS2 addresses by the
  instance their header comment names (port_link.py), so they no longer fall to stubs.
- `lrand48` (newlib) provided natively: 40 more STL files compile (30028 of 30244 now).
- The kernel lock is depth-aware (a kernel call inside a handler or callback nests it; waiting
  releases every level).
- The game's TTY (printf over DECI2, 0x005AF1C0) is native and goes to gt4.log as `tty:` lines
  (it was a busy loop waiting for a DECI2 host).
- Native fileio server (0x80000001) for cdrom0: paths on the disc image.
- A subagent wrote native versions of the stubs boot reached (src/game/runtime/boot_natives.c),
  from the R5900 disassembly, in batches.

Where boot is at 06:30: SDK init, C runtime, library init, all 370 global constructors, then
main's start-up (IOP modules, CD init, threads) up to the network/game-object registrations.

Known systemic issue (needs a decision): about 570 decomp C++ files declare classes with real
`virtual` functions. Those match gcc 2.9's ABI only on the EE (vtable pointer after the first
members, 8-byte {delta, index, fn} entries); clang lays them out the Itanium way, so a decomp
virtual call or constructor is wrong natively. Data-driven calls through the game's own vtables
(the m2c style `VEntry` structs) are fine. These are being replaced by native code as boot reaches
them; a source transform in port_import.py would fix them wholesale.

Tools
- tools/core_dump.py: CORE.GT4 → build/core/ram.bin (flat EE RAM image).
- tools/syscalls.py: kernel-call stub → syscall number table (port_link.py reads it).
- tools/ee_dis.py: R5900 disassembly of any function, calls marked STUB / syscall N.
- tools/addr2func.py reads lld's 16-digit map addresses.

### Next steps (in order)
1. Keep booting: native servers for the RPCs GT4 binds; native code for the SDK functions it
   reaches (each logged on first call).
2. Device thread: DMA channel starts (GIF/VIF1 path) → GS packet parser → D3D12 (the ReGPU
   model, docs/ARCHITECTURE.md), first 2D frames.
3. GT4.VOL file access through the CD/file server.
4. Reference captures from PCSX2 for visual comparison.

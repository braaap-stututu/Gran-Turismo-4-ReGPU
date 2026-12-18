# Hardware isolation inventory

Generated 2026-11-12 17:31 by `py -3 tools/check_hw_isolation.py`. Do not edit outside the SPOTCHECK block; fix the tool instead.

Goal (owner's rule 5): SDK (`sce*`) calls, MIPS asm blocks and hardware register pokes get routed through clean boundary functions before gameplay logic is touched. This page lists every one found and how the port resolves it today.

## Method and limits (read before trusting a number)

- The decomp has NO `sce*` symbol names (the SDK was stripped; names exist only in comments and in `knowledge/attempts.jsonl`). An SDK function is therefore recognised by evidence, never by name alone: (1) listed in `config/asm_functions.txt` as a kernel-call stub or SDK hand asm, (2) executes `syscall` itself or is a `gt4_syscall` link stub, (3) a `sce*` name appears in its own source / the decomp attempt log / the port's native-file comments, (4) it sits in the SDK address band and touches hardware directly. The `sdk_by_confidence` totals below show how many have which evidence. SDK wrappers with none of these (pure RPC wrappers such as the sceDbc calls) are NOT found and are UNVERIFIED as a class.
- The SDK address band starts at 00581980. It is derived, not chosen: `third_party/gt4-decomp/knowledge/architecture.md:215` says the Sony SDK is built by another compiler and sits in the libstream/runtime subsystems (`config/subsystems.txt`), and the band starts at the lowest function in them that `config/asm_functions.txt` notes as an SDK kernel-call/sce function or whose own source comment names an `sce*` function. Its upper end is the last such function, so an SDK function outside it (or any wrapper with no name, syscall or direct-hardware evidence, e.g. RPC-only ones) is not found: the SDK list is a LOWER BOUND, 98 of the 287 listed SDK entries are `unresolved` (nothing in the link references them). Each routed group below carries the registers game code touches, with the `ps2_hw.h` line that holds the ps2tek/ps2sdk/pcsx2 citation, or UNVERIFIED where no register is cited at that exact address.
- `syscall` numbers in `port_arc4/gt4.log`'s hot list are `number & 0xFF` (`kernel.cpp` `g_syscallCount[number & 0xFF]`); negative (i-variant) numbers are recovered from the link stubs (`build/game/gen/stubs.c`).
- Syscall names: PCSX2 `R5900::bios[256]` (pcsx2/R5900OpcodeImpl.cpp:84), falling back to ps2sdk `ee/kernel/include/syscallnr.h` (negative defines are the i-variants, kept by magnitude) and `ee/kernel/src/alarm.c` SysEntry[]. Kernel-call stub tables (`break`/`addiu $zero,$zero,N` pairs) are decoded by the `addiu` immediate.
- Hardware windows and the register-family names come from `src/hal/ps2_hw.h` (every constant there is cited to ps2tek + ps2sdk/PCSX2; window sizes included). KSEG0/KSEG1 aliases are reduced to the physical address (ps2tek Memory Map, as cited at `PS2_KSEG1` in ps2_hw.h). The IOP I/O window size (64 KB) is the ps2tek Memory Map row cited in ps2_hw.h; the `family` is the nearest cited register at or below the address, so a gap address can be mislabelled (the exact register is in the JSON).
- Disassembly facts come from a linear constant-propagation pass over `build/core/ram.bin` (lui/ori/addiu chains, reset at calls/returns, branch joins ignored). It finds loads and stores through a constant-built base register; it does not see addresses passed in as arguments. `--verify` re-checks a sample against rabbitizer, the decoder `tools/ee_dis.py` uses.
- `compiled-as-is` means the decomp source (after `port_import.py` rewrites) is compiled unchanged. The EE register, VU memory and GS-privileged windows are plain mapped host memory (`src/hal/memory.cpp:110`), so a poke there compiles and runs; whether anything acts on it depends on the page: `src/hal/memory.cpp:107-109` says a device thread acts on the writes, but its `devices.cpp` does not exist; see the 'Which register pages the HAL itself reads or writes' table for the pages dmac/gif/gs/ipu/kernel name.
- `hal-native` = a hand-written runtime native whose body calls a HAL `gt4_*` function (per function when the body could be parsed, else per file), or a `gt4_syscall` link stub that `src/hal/kernel.cpp` serves. `runtime-native` = a runtime native with no HAL call. `recompiled-from-asm` = `tools/gen_recomp.py`/`gen_straight`/`gen_trivial` output.
- Calls are found as `jal`/`j` targets; calls through registers (`jalr`, vtables, callback tables) are invisible, so the caller lists are a lower bound.
- `unresolved` = no source object, no native and no generated stub: `tools/port_link.py` only stubs functions something references or `config/symbol_addrs.txt` names, so an unreferenced, unnamed function simply has no native (it is absent from the functable); `compile-failed->stub` with `stub_in_link: false` is the same situation for a source that failed to compile.
- 2 function symbol(s) at a non-4-aligned address are excluded from the code scan (not instructions): 00166666, 0053D3F7.
- Multi-entry kernel-call stub tables (several `syscall N` in one function entry) are grouped by their most common syscall group; the names list shows every number.
- Reach evidence (not a race-path trace): the only runtime evidence is `port_arc4/gt4.log` (stubs that logged a call, syscalls logged hot or unimplemented). There is no per-function coverage, so 'reached' is exact only for those, and the log has no race-start marker: events are split into boot/init (before 0.1 s) and post-boot only.

## Totals per class and resolution

| class | items | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|---|
| (a) SDK functions | 287 | 78 | 24 | 34 | 2 | 42 | 1 | 8 | 98 |
| (a) game functions calling an SDK function | 663 | 0 | 8 | 7 | 13 | 618 | 10 | 1 | 6 |
| (b) asm-only functions (asm_functions.txt) | 289 | 78 | 39 | 56 | 0 | 1 | 0 | 8 | 107 |
| (b) sources with inline MIPS asm (non-label) | 440 | 0 | 12 | 23 | 26 | 364 | 15 | 0 | 0 |
| (b) functions using COP2/VU0 macro mode (disasm) | 99 | 0 | 34 | 31 | 1 | 18 | 3 | 2 | 10 |
| (b) functions with cop0/ei/di/cache/sync/syscall (disasm) | 314 | 78 | 10 | 1 | 19 | 111 | 2 | 7 | 86 |
| (c) sources with hardware-window address literals | 110 | 0 | 1 | 0 | 25 | 83 | 1 | 0 | 0 |
| (c) non-SDK functions loading/storing a register window (disasm) | 51 | 0 | 5 | 1 | 20 | 23 | 1 | 0 | 1 |
| (c) functions touching scratchpad 0x70000000 (disasm) | 118 | 0 | 16 | 3 | 10 | 87 | 0 | 0 | 2 |

Inputs: 28368 functions scanned; port_link.log lists 82 decomp objects replaced by natives; 140 generated stub definitions (58 unimplemented, 78 syscall, 4 no-op); 118 sources fail to compile.

```json
{
 "functions_scanned": 28368,
 "sdk_functions": 287,
 "sdk_by_confidence": {
  "named (sce name)": 26,
  "kernel-call (syscall stub/insn)": 171,
  "hw band only": 90
 },
 "game_functions_calling_sdk": 663,
 "asm_only_functions": 289,
 "asm_sources": 440,
 "asm_statements": 711,
 "asm_sources_hw_bound": 133,
 "hw_literal_sources": 110,
 "hw_literal_sources_deref": 68,
 "functions_touching_hw_windows_by_disasm": 62,
 "functions_touching_scratchpad": 118,
 "functions_using_cop2": 99,
 "functions_with_cpu_control": 314
}
```

## (a) SDK functions and their callers

| group | sdk fns | game callers | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|---|---|
| kernel | 175 | 370 | 59 | 4 | 31 | 1 | 20 | 1 | 6 | 53 |
| dma | 12 | 11 | 7 | 0 | 1 | 1 | 0 | 0 | 0 | 3 |
| gif_gs | 8 | 1 | 3 | 0 | 0 | 0 | 0 | 0 | 0 | 5 |
| vif_vu | 17 | 210 | 0 | 15 | 2 | 0 | 0 | 0 | 0 | 0 |
| ipu | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| sif_iop | 30 | 140 | 9 | 4 | 0 | 0 | 16 | 0 | 1 | 0 |
| pad | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| mc | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cdvd | 5 | 3 | 0 | 0 | 0 | 0 | 5 | 0 | 0 | 0 |
| sound | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| unclassified | 40 | 10 | 0 | 1 | 0 | 0 | 1 | 0 | 1 | 37 |

All SDK functions (address, evidence, resolution):

| addr | subsys | group | name / syscall | evidence | resolution |
|---|---|---|---|---|---|
| 00100228 | startup | kernel | ExitThread | asm_functions.txt | unresolved |
| 004A7350 | network | vif_vu |  | asm_functions.txt | recompiled-from-asm |
| 004A7454 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A747C | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A74A0 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A74B4 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A7550 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A75D8 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A7698 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A7774 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A7844 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A7880 | network | unclassified |  | asm_functions.txt | unresolved |
| 004A7890 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A7988 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A79B0 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A79D8 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A7A00 | network | vif_vu |  | asm_functions.txt | recompiled-from-asm |
| 004A7A54 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 004A7AA8 | network | vif_vu |  | asm_functions.txt | runtime-native |
| 005809C0 | libstream | cdvd | sceCdSync | sce name in decomp attempts.jsonl | compiled-as-is |
| 00581980 | libstream | cdvd | sceCdRead | sce name in own source comment | compiled-as-is |
| 00581B60 | libstream | cdvd | sceCdReadIOPm | sce name in own source comment | compiled-as-is |
| 00582E38 | libstream | cdvd | sceCddaStRead | sce name in decomp attempts.jsonl | compiled-as-is |
| 00583358 | libstream | cdvd | sceCddaStRead | sce name in own source comment | compiled-as-is |
| 00583B88 | libstream | kernel |  | asm_functions.txt | compiled-as-is |
| 00584180 | libstream | sif_iop | _sceErxGetSysMemoryInfo | sce name in own source comment | compiled-as-is |
| 00585408 | libstream | sif_iop | _sceErxReleaseModule | sce name in own source comment | compiled-as-is |
| 00585660 | libstream | sif_iop | _sceErxReferModuleStatus | sce name in own source comment | compiled-as-is |
| 00586680 | libstream | sif_iop | _sceErxUnLinkLibraryClients | sce name in own source comment | compiled-as-is |
| 005876A0 | libstream | sif_iop | _sceErxSelfStopUnloadLoadStartModuleFile | sce name in own source comment | compiled-as-is |
| 005877F0 | libstream | sif_iop | _sceErxSync | sce name in own source comment | compiled-as-is |
| 0058A280 | libstream | unclassified |  | asm_functions.txt | unresolved |
| 0058A4A8 | libstream | unclassified |  | asm_functions.txt | link-stub |
| 0058A5F8 | libstream | unclassified |  | asm_functions.txt | unresolved |
| 0058A668 | libstream | unclassified |  | asm_functions.txt | unresolved |
| 0058A7A8 | libstream | unclassified |  | asm_functions.txt | unresolved |
| 0058A950 | libstream | unclassified |  | asm_functions.txt | unresolved |
| 0058AB08 | libstream | unclassified |  | asm_functions.txt | unresolved |
| 0058AC20 | libstream | unclassified |  | asm_functions.txt | unresolved |
| 0058B120 | libstream | kernel | UNVERIFIED (no name in pcsx2 bios[] or ps2sd | asm_functions.txt | recompiled-from-asm |
| 0058B138 | libstream | kernel | ResumeT3IntrDispatch | asm_functions.txt | recompiled-from-asm |
| 0058B140 | libstream | kernel | RFU009, AddSbusIntcHandler | asm_functions.txt | recompiled-from-asm |
| 0058B150 | libstream | kernel | RemoveSbusIntcHandler, Interrupt2Iop, SetVTL | asm_functions.txt | recompiled-from-asm |
| 0058B168 | libstream | kernel | SetVCommonHandler, SetVInterruptHandler | asm_functions.txt | recompiled-from-asm |
| 0058B178 | libstream | kernel | AddIntcHandler | asm_functions.txt | unresolved |
| 0058B198 | libstream | kernel | UNVERIFIED (no name in pcsx2 bios[] or ps2sd | asm_functions.txt | recompiled-from-asm |
| 0058B1B8 | libstream | kernel | ResumeT3IntrDispatch | asm_functions.txt | recompiled-from-asm |
| 0058B1C0 | libstream | kernel | RFU009 | asm_functions.txt | recompiled-from-asm |
| 0058B1C8 | libstream | kernel | AddSbusIntcHandler | asm_functions.txt | recompiled-from-asm |
| 0058B1D0 | libstream | kernel | RemoveSbusIntcHandler | asm_functions.txt | recompiled-from-asm |
| 0058B1D8 | libstream | kernel | Interrupt2Iop | asm_functions.txt | recompiled-from-asm |
| 0058B1E0 | libstream | kernel | SetVTLBRefillHandler, SetVCommonHandler, Set | asm_functions.txt | recompiled-from-asm |
| 0058B200 | libstream | kernel | RemoveIntcHandler | asm_functions.txt | recompiled-from-asm |
| 0058B208 | libstream | dma | AddDmacHandler | asm_functions.txt | recompiled-from-asm |
| 0058B210 | libstream | kernel | RemoveDmacHandler, _EnableIntc, _DisableIntc | asm_functions.txt | recompiled-from-asm |
| 0058B228 | libstream | dma | _EnableDmac, _DisableDmac, _SetAlarm, _Relea | asm_functions.txt | unresolved |
| 0058B248 | libstream | kernel | ExitDeleteThread | asm_functions.txt | unresolved |
| 0058B250 | libstream | kernel | TerminateThread, iTerminateThread | asm_functions.txt | recompiled-from-asm |
| 0058B260 | libstream | kernel | DisableDispatchThread | asm_functions.txt | recompiled-from-asm |
| 0058B268 | libstream | kernel | RotateThreadReadyQueue, iRotateThreadReadyQu | asm_functions.txt | recompiled-from-asm |
| 0058B278 | libstream | kernel | ReleaseWaitThread | asm_functions.txt | unresolved |
| 0058B280 | libstream | kernel | iReleaseWaitThread, GetThreadId | asm_functions.txt | recompiled-from-asm |
| 0058B290 | libstream | kernel | ReferThreadStatus, iReferThreadStatus | asm_functions.txt | unresolved |
| 0058B2A0 | libstream | kernel | SleepThread | asm_functions.txt | recompiled-from-asm |
| 0058B2A8 | libstream | kernel | UNVERIFIED (no name in pcsx2 bios[] or ps2sd | asm_functions.txt | unresolved |
| 0058B300 | libstream | kernel | ResumeT3IntrDispatch, RFU009, AddSbusIntcHan | asm_functions.txt | recompiled-from-asm |
| 0058B360 | libstream | kernel | _EnableIntc, _DisableIntc, _EnableDmac, _Dis | asm_functions.txt | recompiled-from-asm |
| 0058FAC8 | libstream | sif_iop | sceSifCallRpc | sce name in decomp attempts.jsonl | compiled-as-is |
| 0058FB38 | libstream | sif_iop | sceDbcCrea | sce name in decomp attempts.jsonl | compiled-as-is |
| 00590260 | libstream | sif_iop | sceDbcSRData | sce name in own source comment | compiled-as-is |
| 005903F0 | libstream | sif_iop | sceDbcSendData | sce name in own source comment | compiled-as-is |
| 005906D0 | libstream | sif_iop | sceDbcSendData3 | sce name in own source comment | compiled-as-is |
| 005AD880 | runtime | kernel | FullReset | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD890 | runtime | kernel | ResetEE | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD8A0 | runtime | gif_gs | SetGsCrt | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 2 handled) |
| 005AD8B0 | runtime | kernel | UNVERIFIED (no name in pcsx2 bios[] or ps2sd | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD8C0 | runtime | kernel | Exit (pcsx2) / KExit (ps2sdk) | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 4 handled) |
| 005AD8D0 | runtime | kernel | ResumeIntrDispatch | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD8E0 | runtime | kernel | LoadExecPS2 | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 6 NOT handled) |
| 005AD8F0 | runtime | kernel | ExecPS2 | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 7 NOT handled) |
| 005AD900 | runtime | kernel | ResumeT3IntrDispatch | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD910 | runtime | kernel | RFU009 | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD920 | runtime | kernel | AddSbusIntcHandler | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD930 | runtime | kernel | RemoveSbusIntcHandler | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD940 | runtime | kernel | Interrupt2Iop | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD950 | runtime | kernel | SetVTLBRefillHandler | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 13 NOT handled) |
| 005AD960 | runtime | kernel | SetVCommonHandler | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 14 NOT handled) |
| 005AD970 | runtime | kernel | SetVInterruptHandler | asm_functions.txt; direct syscall instruction | unresolved |
| 005AD980 | runtime | kernel | AddIntcHandler | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 16 handled) |
| 005AD990 | runtime | kernel | AddIntcHandler | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 16 handled) |
| 005AD9A0 | runtime | kernel | RemoveIntcHandler | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 17 handled) |
| 005AD9B0 | runtime | dma | AddDmacHandler | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 18 handled) |
| 005AD9C0 | runtime | dma | AddDmacHandler | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 18 handled) |
| 005AD9D0 | runtime | dma | RemoveDmacHandler | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 19 handled) |
| 005AD9E0 | runtime | kernel | _EnableIntc | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 20 handled) |
| 005AD9F0 | runtime | kernel | _DisableIntc | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 21 handled) |
| 005ADA00 | runtime | dma | _EnableDmac | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 22 handled) |
| 005ADA10 | runtime | dma | _DisableDmac | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 23 handled) |
| 005ADA20 | runtime | kernel | SetAlarm | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 252 NOT handled) |
| 005ADA30 | runtime | kernel | iSetAlarm | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 253 NOT handled) |
| 005ADA40 | runtime | kernel | _iEnableIntc | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall -26 handled) |
| 005ADA50 | runtime | kernel | _iDisableIntc | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall -27 handled) |
| 005ADA60 | runtime | dma | _iEnableDmac | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall -28 handled) |
| 005ADA70 | runtime | dma | _iDisableDmac | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall -29 handled) |
| 005ADA80 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADA90 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADAA0 | runtime | kernel | CreateThread | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 32 handled) |
| 005ADAB0 | runtime | kernel | DeleteThread | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 33 handled) |
| 005ADAC0 | runtime | kernel | StartThread | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 34 handled) |
| 005ADAD0 | runtime | kernel | ExitThread | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADAE0 | runtime | kernel | ExitDeleteThread | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 36 handled) |
| 005ADAF0 | runtime | kernel | TerminateThread | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 37 handled) |
| 005ADB00 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADB10 | runtime | kernel | DisableDispatchThread | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADB20 | runtime | kernel | EnableDispatchThread | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADB30 | runtime | kernel | ChangeThreadPriority | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 41 handled) |
| 005ADB40 | runtime | kernel | iChangeThreadPriority | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall -42 handled) |
| 005ADB50 | runtime | kernel | RotateThreadReadyQueue | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 43 handled) |
| 005ADB60 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADB70 | runtime | kernel | ReleaseWaitThread | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADB80 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADB90 | runtime | kernel | GetThreadId | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 47 handled) |
| 005ADBA0 | runtime | kernel | ReferThreadStatus | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 48 handled) |
| 005ADBB0 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADBC0 | runtime | kernel | SleepThread | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 50 handled) |
| 005ADBD0 | runtime | kernel | WakeupThread | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 51 handled) |
| 005ADBE0 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADBF0 | runtime | kernel | CancelWakeupThread | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 53 handled) |
| 005ADC00 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADC10 | runtime | kernel | SuspendThread | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 55 handled) |
| 005ADC20 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADC30 | runtime | kernel | ResumeThread | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADC40 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADC50 | runtime | kernel | JoinThread (pcsx2) / RFU059 (ps2sdk) | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADC60 | runtime | kernel | RFU060 | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADC70 | runtime | kernel | RFU061 | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADC80 | runtime | kernel | EndOfHeap | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 62 handled) |
| 005ADC90 | runtime | kernel | UNVERIFIED (no name in pcsx2 bios[] or ps2sd | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADCA0 | runtime | kernel | CreateSema | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 64 handled) |
| 005ADCB0 | runtime | kernel | DeleteSema | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 65 handled) |
| 005ADCC0 | runtime | kernel | SignalSema | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 66 handled) |
| 005ADCD0 | runtime | kernel | iSignalSema | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall -67 handled) |
| 005ADCE0 | runtime | kernel | WaitSema | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 68 handled) |
| 005ADCF0 | runtime | kernel | PollSema | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 69 handled) |
| 005ADD00 | runtime | kernel | iPollSema | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall -70 handled) |
| 005ADD10 | runtime | kernel | ReferSemaStatus | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADD20 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADD30 | runtime | kernel | iDeleteSema | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADD40 | runtime | kernel | SetOsdConfigParam | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 74 handled) |
| 005ADD50 | runtime | kernel | GetOsdConfigParam | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 75 handled) |
| 005ADD60 | runtime | gif_gs | GetGsHParam | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADD70 | runtime | gif_gs | GetGsVParam | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADD80 | runtime | gif_gs | SetGsHParam | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADD90 | runtime | gif_gs | SetGsVParam | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADDA0 | runtime | kernel | CreateEventFlag | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADDB0 | runtime | kernel | DeleteEventFlag | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADDC0 | runtime | kernel | SetEventFlag | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADDD0 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADDE0 | runtime | kernel | ClearEventFlag (pcsx2) / xlaunch (ps2sdk) | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADDF0 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE00 | runtime | kernel | WaitEventFlag (pcsx2) / _SetTLBEntry (ps2sdk | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE10 | runtime | kernel | PollEventFlag (pcsx2) / GetTLBEntry (ps2sdk) | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE20 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE30 | runtime | kernel | ReferEventFlagStatus (pcsx2) / ExpandScratch | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE40 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE50 | runtime | kernel | GetEntryAddress | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE60 | runtime | kernel | EnableIntcHandler | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE70 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE80 | runtime | kernel | DisableIntcHandler | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADE90 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADEA0 | runtime | dma | EnableDmacHandler | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADEB0 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADEC0 | runtime | dma | DisableDmacHandler | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADED0 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADEE0 | runtime | kernel | KSeg0 | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADEF0 | runtime | kernel | EnableCache | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADF00 | runtime | kernel | DisableCache | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADF10 | runtime | kernel | GetCop0 | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADF20 | runtime | kernel | FlushCache | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 100 handled) |
| 005ADF30 | runtime | kernel | CpuConfig | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADF40 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADF50 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADF60 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADF70 | runtime | sif_iop | sceSifStopDma | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 107 NOT handled) |
| 005ADF80 | runtime | kernel | SetCPUTimerHandler | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADF90 | runtime | kernel | SetCPUTimer | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADFA0 | runtime | kernel | SetOsdConfigParam2 | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADFB0 | runtime | kernel | GetOsdConfigParam2 | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 111 NOT handled) |
| 005ADFC0 | runtime | gif_gs | GsGetIMR | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADFD0 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005ADFE0 | runtime | gif_gs | GsGetIMR_iGsPutIMR (pcsx2) / GsPutIMR (ps2sd | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 113 handled) |
| 005ADFF0 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005AE000 | runtime | kernel | SetPgifHandler | asm_functions.txt; direct syscall instruction | unresolved |
| 005AE010 | runtime | gif_gs | SetVSyncFlag | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 115 handled) |
| 005AE020 | runtime | kernel | SetSyscall | asm_functions.txt; direct syscall instruction | unresolved |
| 005AE030 | runtime | kernel | print | asm_functions.txt; direct syscall instruction | unresolved |
| 005AE040 | runtime | sif_iop | sceSifDmaStat | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 118 handled) |
| 005AE050 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005AE060 | runtime | sif_iop | sceSifSetDma | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 119 handled) |
| 005AE070 | runtime | sif_iop | isceSifSetDma | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall -119 handled) |
| 005AE080 | runtime | sif_iop | sceSifSetDChain | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 120 handled) |
| 005AE090 | runtime | sif_iop | isceSifSetDChain | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall -120 handled) |
| 005AE0A0 | runtime | sif_iop | sceSifSetReg | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 121 handled) |
| 005AE0B0 | runtime | sif_iop | sceSifGetReg | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 122 handled) |
| 005AE0C0 | runtime | kernel | ExecOSD | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 123 NOT handled) |
| 005AE0D0 | runtime | sif_iop | Deci2Call | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 124 NOT handled) |
| 005AE0E0 | runtime | kernel | PSMode | asm_functions.txt; direct syscall instruction | unresolved |
| 005AE0F0 | runtime | kernel | MachineType | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 126 handled) |
| 005AE100 | runtime | kernel | GetMemorySize | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 127 handled) |
| 005AE110 | runtime | kernel | _InitTLB | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 130 NOT handled) |
| 005AE130 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AE1C0 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AE388 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | link-stub |
| 005AE3A0 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AE4C8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AE4F0 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | link-stub |
| 005AE598 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | runtime-native |
| 005AE630 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | runtime-native |
| 005AE6D8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compile-failed->stub |
| 005AE770 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | runtime-native |
| 005AE780 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AE7E8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AE850 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AE8B8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AEB68 | runtime | unclassified |  | direct syscall instruction | runtime-native |
| 005AEC00 | runtime | unclassified |  | direct syscall instruction | compiled-as-is |
| 005AED18 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AEF58 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005AF1C0 | runtime | sif_iop | sceTtyWrit | sce name in decomp attempts.jsonl | runtime-native |
| 005AF4C8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005B08C8 | runtime | dma |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | override |
| 005B0BB0 | runtime | sif_iop | sceSifAddCmdHandler | sce name in src/game/runtime/sif_native.c | runtime-native |
| 005B0E30 | runtime | sif_iop | _sceSifCmdIntrHdlr | sce name in own source comment | compiled-as-is |
| 005B0F78 | runtime | sif_iop | sceSifWriteBackDCache | asm_functions.txt; sce name in asm_functions.txt | link-stub |
| 005B17D0 | runtime | sif_iop | sceSifBindRpc | sce name in src/game/runtime/sif_native.c | runtime-native |
| 005B19B0 | runtime | sif_iop | sceSifCallRpc, sceSifCall | sce name in decomp attempts.jsonl; sce name in src/game/runtime/sif_na | runtime-native |
| 005B1ED8 | runtime | sif_iop | sceSifExec | sce name in decomp attempts.jsonl | compiled-as-is |
| 005B23B8 | runtime | sif_iop | _sceFs_Rcv_Intr | sce name in own source comment | compiled-as-is |
| 005B27F8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005B28A8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | link-stub |
| 005B2BC0 | runtime | sif_iop | sceFsSetIopBuf | sce name in own source comment | compiled-as-is |
| 005B4500 | runtime | sif_iop | sceFsAddDrv | sce name in own source comment | compiled-as-is |
| 005B7198 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005B72F8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | runtime-native |
| 005B7380 | runtime | kernel | iReferEventFlagStatus (pcsx2) / Copy (ps2sdk | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 90 NOT handled) |
| 005B7408 | runtime | kernel | FindAddress | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 131 handled) |
| 005B7550 | runtime | kernel | SetSyscall | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 116 handled) |
| 005B75B8 | runtime | kernel | SetSyscall | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 116 handled) |
| 005B75C8 | runtime | kernel | iReferEventFlagStatus (pcsx2) / Copy (ps2sdk | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 90 NOT handled) |
| 005B7610 | runtime | kernel | GetEntryAddress | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 91 NOT handled) |
| 005B7738 | runtime | kernel | iReferEventFlagStatus (pcsx2) / Copy (ps2sdk | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 90 NOT handled) |
| 005B7778 | runtime | kernel | SetSyscall | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 116 handled) |
| 005B79D8 | runtime | kernel | SetSyscall | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 116 handled) |
| 005B79E8 | runtime | kernel | iReferEventFlagStatus (pcsx2) / Copy (ps2sdk | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 90 NOT handled) |
| 005B7A30 | runtime | kernel | GetEntryAddress | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 91 NOT handled) |
| 005B7A40 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005B7B18 | runtime | kernel |  | asm_functions.txt | link-stub |
| 005B7BB8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005B7DF8 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005B7E88 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005B7F08 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | override |
| 005B8120 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005B8158 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | link-stub |
| 005B98C0 | runtime | kernel | iReferEventFlagStatus (pcsx2) / Copy (ps2sdk | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 90 NOT handled) |
| 005B9908 | runtime | kernel | GetEntryAddress | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 91 NOT handled) |
| 005B9918 | runtime | kernel | SetSyscall | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 116 handled) |
| 005B99F0 | runtime | kernel | iClearEventFlag (pcsx2) / PutTLBEntry (ps2sd | asm_functions.txt; direct syscall instruction | unresolved |
| 005B9A00 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005B9A10 | runtime | kernel | WaitEventFlag (pcsx2) / _SetTLBEntry (ps2sdk | asm_functions.txt; direct syscall instruction; link stub -> gt4_syscal | hal-native (syscall 86 NOT handled) |
| 005B9A50 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005B9A60 | runtime | kernel | PollEventFlag (pcsx2) / GetTLBEntry (ps2sdk) | asm_functions.txt; direct syscall instruction | unresolved |
| 005B9A70 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005B9A80 | runtime | kernel | iPollEventFlag (pcsx2) / ProbeTLBEntry (ps2s | asm_functions.txt; direct syscall instruction | unresolved |
| 005B9A90 | runtime | unclassified |  | asm_functions.txt; direct syscall instruction | unresolved |
| 005B9AA0 | runtime | kernel | ReferEventFlagStatus (pcsx2) / ExpandScratch | asm_functions.txt; direct syscall instruction | unresolved |
| 005B9AB0 | runtime | kernel |  | SDK band (0x00581980-0x005C1D28) function touching hardware directly | compiled-as-is |
| 005B9D00 | runtime | kernel |  | asm_functions.txt; direct syscall instruction | link-stub |
| 005C1CE0 | runtime | kernel | Exit (pcsx2) / KExit (ps2sdk) | asm_functions.txt | recompiled-from-asm |
| 005C1CE8 | runtime | kernel | ResumeIntrDispatch | asm_functions.txt | recompiled-from-asm |
| 005C1CF0 | runtime | kernel | LoadExecPS2 | asm_functions.txt | recompiled-from-asm |
| 005C1CF8 | runtime | kernel | ExecPS2 | asm_functions.txt | recompiled-from-asm |
| 005C1D00 | runtime | kernel | ResumeT3IntrDispatch | asm_functions.txt | recompiled-from-asm |
| 005C1D08 | runtime | kernel | RFU009 | asm_functions.txt | recompiled-from-asm |
| 005C1D10 | runtime | kernel | AddSbusIntcHandler | asm_functions.txt | recompiled-from-asm |
| 005C1D18 | runtime | kernel | RemoveSbusIntcHandler | asm_functions.txt | recompiled-from-asm |
| 005C1D20 | runtime | kernel | Interrupt2Iop | asm_functions.txt | recompiled-from-asm |
| 005C1D28 | runtime | kernel | SetVTLBRefillHandler, SetVCommonHandler | asm_functions.txt | recompiled-from-asm |

Game functions that call an SDK function (top 40 by SDK targets; all in JSON `callers`):

| addr | subsys | source | sdk callees | groups | resolution |
|---|---|---|---|---|---|
| 0054C8F0 | network | network/unit_00494578/func_0054C8F0.cpp | 13 | dma,kernel | compiled-as-is |
| 00587C08 | libstream | libstream/unit_0057A128/func_00587C08.c | 12 | kernel | compiled-as-is |
| 003D6480 | race | race/unit_003D5FC0/func_003D6480.cpp | 8 | vif_vu | compiled-as-is |
| 00455708 | engine |  | 8 | vif_vu | unresolved |
| 00156AA0 | gamedata | gamedata/mCarModelPS2/func_00156AA0.cpp | 7 | vif_vu | compiled-as-is |
| 0037D5B0 | race | race/unit_00378778/func_0037D5B0.cpp | 7 | vif_vu | compiled-as-is |
| 0037DBF8 | race | race/unit_00378778/func_0037DBF8.cpp | 7 | vif_vu | recompiled-from-asm |
| 003FCEA8 | race | race/unit_003F7150/func_003FCEA8.cpp | 7 | vif_vu | compiled-as-is |
| 003FDD30 | race | race/unit_003F7150/func_003FDD30.cpp | 7 | vif_vu | compiled-as-is |
| 0044EF18 | engine | engine/unit_0044D510/func_0044EF18.cpp | 7 | vif_vu | compiled-as-is |
| 0037C118 | race | race/unit_00378778/func_0037C118.cpp | 6 | vif_vu | compiled-as-is |
| 0037EA08 | race | race/unit_00378778/func_0037EA08.cpp | 6 | vif_vu | recompiled-from-asm |
| 0037FF48 | race | race/unit_00378778/func_0037FF48.cpp | 6 | vif_vu | compiled-as-is |
| 00381428 | race | race/unit_00378778/func_00381428.c | 6 | vif_vu | recompiled-from-asm |
| 00381D88 | race | race/unit_00378778/func_00381D88.cpp | 6 | vif_vu | compiled-as-is |
| 003821F0 | race | race/unit_00378778/func_003821F0.cpp | 6 | vif_vu | compiled-as-is |
| 00382708 | race | race/unit_00378778/func_00382708.cpp | 6 | vif_vu | compiled-as-is |
| 00382D40 | race | race/unit_00378778/func_00382D40.cpp | 6 | vif_vu | override |
| 00383498 | race | race/unit_00378778/func_00383498.cpp | 6 | vif_vu | compiled-as-is |
| 00384200 | race | race/unit_00378778/func_00384200.cpp | 6 | vif_vu | compiled-as-is |
| 00384440 | race | race/unit_00378778/func_00384440.cpp | 6 | vif_vu | compiled-as-is |
| 003D1BA0 | race | race/unit_003CCAE0/func_003D1BA0.cpp | 6 | vif_vu | compiled-as-is |
| 003FD0A0 | race | race/unit_003F7150/func_003FD0A0.cpp | 6 | vif_vu | compiled-as-is |
| 003FD260 | race | race/unit_003F7150/func_003FD260.cpp | 6 | vif_vu | compiled-as-is |
| 005804B0 | libstream | libstream/unit_0057A128/func_005804B0.c | 6 | cdvd,kernel,sif_iop | compiled-as-is |
| 00580FC0 | libstream | libstream/unit_0057A128/func_00580FC0.c | 6 | kernel,sif_iop | compiled-as-is |
| 005811D8 | libstream | libstream/unit_0057A128/func_005811D8.c | 6 | kernel,sif_iop | compiled-as-is |
| 00583BA0 | libstream | libstream/unit_0057A128/func_00583BA0.c | 6 | kernel | compiled-as-is |
| 00583C88 | libstream | libstream/unit_0057A128/func_00583C88.c | 6 | kernel | compiled-as-is |
| 005878F8 | libstream | libstream/unit_0057A128/func_005878F8.c | 6 | kernel | compiled-as-is |
| 0058D4C8 | libstream | libstream/unit_0057A128/func_0058D4C8.c | 6 | kernel,sif_iop | compiled-as-is |
| 005B3080 | runtime | runtime/unit_0059BE80/func_005B3080.c | 6 | kernel,sif_iop | compiled-as-is |
| 005B5B38 | runtime | runtime/unit_0059BE80/func_005B5B38.c | 6 | kernel,sif_iop | compiled-as-is |
| 001025E8 | startup | startup/unit_00101400/func_001025E8.cpp | 5 | vif_vu | compiled-as-is |
| 00216660 | ui | ui/mRenderContextPS2/func_00216660.cpp | 5 | vif_vu | compiled-as-is |
| 0021AA30 | ui | ui/MModel/MModel__virtual_02.cpp | 5 | vif_vu | compiled-as-is |
| 0037CCA8 | race | race/unit_00378778/func_0037CCA8.cpp | 5 | vif_vu | compiled-as-is |
| 00384820 | race | race/unit_00378778/func_00384820.cpp | 5 | vif_vu | compiled-as-is |
| 00393CF0 | race | race/unit_00391970/func_00393CF0.cpp | 5 | vif_vu | recompiled-from-asm |
| 003B12E8 | race | race/unit_003B1070/func_003B12E8.cpp | 5 | vif_vu | compiled-as-is |

## (b) MIPS assembly

### Asm-only functions (`config/asm_functions.txt`)

| note | resolution | count |
|---|---|---|
| SDK debug break stubs (break 0,1 + code 0xC-0x13) | link-stub | 1 |
| SDK hand assembly: one routine of ... | link-stub | 1 |
| SDK hand assembly: one routine of ... | unresolved | 7 |
| VU0 helper library (hand asm) | runtime-native | 2 |
| VU0 helper library (hand asm): $ra saved with sq, VU ops int | runtime-native | 1 |
| VU0 helper library (hand asm): $t0-$t2 by hand | runtime-native | 1 |
| VU0 helper library (hand asm): $t0/$t1 by hand, li.s built b | recompiled-from-asm | 1 |
| VU0 helper library (hand asm): $t0/$t1, bnel, branch into th | runtime-native | 1 |
| VU0 helper library (hand asm): alignment dispatch, $t0/$t1 b | runtime-native | 2 |
| VU0 helper library (hand asm): ld $ra above vcallms | runtime-native | 3 |
| VU0 helper library (hand asm): mfc1 into a0-a2 up front, sto | runtime-native | 1 |
| VU0 helper library (hand asm): no return, falls through into | unresolved | 1 |
| VU0 helper library (hand asm): one store's lui/sb split arou | runtime-native | 1 |
| VU0 helper library (hand asm): qmfc2 into $t0-$t3 by hand, s | recompiled-from-asm | 1 |
| VU0 helper library (hand asm): store split around VU ops | runtime-native | 1 |
| VU0 helper library (hand asm): store split around VU ops, VU | runtime-native | 1 |
| VU0 helper library (hand asm): store split around a VU op | runtime-native | 1 |
| VU0 microprogram call: keeps $ra in $t2 and returns through  | recompiled-from-asm | 1 |
| VU0 sine/cosine (hand asm): $t0-$t9 by hand, cvt.w.s as a ra | link-stub | 1 |
| VU0 sine/cosine (hand asm): second entry of the routine at 0 | link-stub | 1 |
| VU0 vector operation, ... ... | recompiled-from-asm | 8 |
| VU0 vector operation, ... ... | unresolved | 2 |
| crt0 entry: sets $gp/$sp, clears .bss, kernel calls (syscall | unresolved | 1 |
| exception handler: COP0 save/restore, syscall, eret | link-stub | 1 |
| hand assembly: accumulates in $at, reads $t4-$t7 (o3 and o5) | link-stub | 1 |
| hand-written assembly (trapping addi, pref of a zeroed regis | runtime-native | 1 |
| kernel-call stub | recompiled-from-asm | 29 |
| kernel-call stub | unresolved | 6 |
| kernel-call stub (syscall), SDK assembly macro | hal-native | 78 |
| kernel-call stub (syscall), SDK assembly macro | unresolved | 84 |
| kernel-call stub table (break 0,1 / addiu $zero,$zero,N entr | recompiled-from-asm | 3 |
| kernel-mode switch: mtc0 ErrorEPC then eret | link-stub | 1 |
| libgcc soft-float compare | runtime-native | 1 |
| longjmp: hand assembly (lq s0-s7/fp/sp/ra), no C form | runtime-native | 1 |
| memchr: newlib libc/machine/r5900/memchr.S, identical | runtime-native | 1 |
| memcpy: newlib r5900 memcpy.S (5 words differ: the assembler | runtime-native | 1 |
| memmove: newlib r5900 memmove.S (the assembler's short-loop  | runtime-native | 1 |
| memset: newlib R5900 C with inline asm (pcpyh/pcpyld), built | runtime-native | 1 |
| privileged-instruction stub (sync ei daddu), SDK assembly | compiled-as-is | 1 |
| sceSifWriteBackDCache: hand asm (labelled instruction in a d | link-stub | 1 |
| setjmp: hand assembly (sq s0-s7/fp/sp/ra into the buffer), t | unresolved | 1 |
| strcat: newlib r5900 strcat.S (sq saves of $ra/$s0) | runtime-native | 1 |
| strchr: newlib r5900 strchr.S (1 word differs) | runtime-native | 1 |
| strcmp, hand-written assembly in SDK libstream (lbu/nop/bne/ | runtime-native | 1 |
| strcpy: newlib r5900 strcpy.S (4 words differ) | runtime-native | 1 |
| strlen, hand-written with 128-bit MMI instructions (lq/pceqb | runtime-native | 1 |
| strncpy: newlib r5900 strncpy.S (6 words differ) | runtime-native | 1 |
| vector/MMI code, ... ... | recompiled-from-asm | 13 |
| vector/MMI code, ... ... | runtime-native | 11 |
| vector/MMI code, ... ... | unresolved | 5 |

### Inline asm in sources (excluding `__asm__("symbol")` labels)

| subsystem | sources | abi_gp | alu64 | cop0 | cop2 | fpu | irq | mmi | other | sync | syscall |
|---|---|---|---|---|---|---|---|---|---|---|---|
| race | 198 | 0 | 2 | 0 | 23 | 253 | 0 | 30 | 14 | 0 | 0 |
| engine | 37 | 0 | 0 | 0 | 0 | 49 | 0 | 0 | 3 | 0 | 0 |
| ui | 6 | 0 | 0 | 0 | 0 | 4 | 0 | 2 | 0 | 0 | 0 |
| gamedata | 3 | 0 | 0 | 0 | 0 | 1 | 0 | 2 | 0 | 0 | 0 |
| startup | 14 | 0 | 0 | 0 | 0 | 26 | 0 | 0 | 0 | 0 | 0 |
| media | 19 | 0 | 0 | 0 | 0 | 1 | 9 | 26 | 0 | 0 | 0 |
| libstream | 53 | 10 | 0 | 7 | 0 | 8 | 12 | 3 | 5 | 37 | 2 |
| runtime | 30 | 4 | 0 | 11 | 0 | 0 | 6 | 7 | 0 | 14 | 0 |
| network | 76 | 0 | 0 | 2 | 15 | 27 | 33 | 6 | 13 | 40 | 0 |
| adhoc | 4 | 0 | 0 | 0 | 0 | 0 | 4 | 0 | 0 | 0 | 0 |

Categories: cop0 (mfc0/mtc0/eret...), irq (ei/di), sync, syscall, cache, perf (mfpc...), cop2 (VU0 macro mode), fpu (min.s/sqrt.s...), alu64 (daddu/ld/sd...: plain integer ALU, not hardware), mmi (plzcw, mult1...), abi_gp (reads/writes $gp: the compiler ABI's global pointer, not hardware), other. Hardware-bound = cop0, irq, sync, syscall, cache, perf, cop2.

| resolution | sources | asm statements | hw-bound sources | statements still present in the built source |
|---|---|---|---|---|
| runtime-native | 12 | 25 | 8 | 19 |
| recompiled-from-asm | 23 | 81 | 7 | 63 |
| override | 26 | 59 | 18 | 0 |
| compiled-as-is | 364 | 524 | 96 | 6 |
| compile-failed->stub | 15 | 22 | 4 | 18 |

`port_remaining` counts statements that `port_import.py` left in the compiled source (everything else it rewrote to C or dropped, e.g. `sync`/`ei` become nothing, `min.s` becomes C). A rewritten hardware-bound statement is a silent no-op, not a routed boundary call: that is the work this audit exists to find.

Hardware-bound asm sources whose statements are rewritten away or still failing (first 60; all in JSON `asm_sources`):

| source | stmts | categories | left in built src | resolution |
|---|---|---|---|---|
| race/RaceCarModel/RaceCarModel__virtual_37.cpp | 3 | cop2,mmi,other | 1 | compile-failed->stub |
| race/unit_003B7470/func_003B7C98.cpp | 7 | cop2,mmi,other | 6 | recompiled-from-asm |
| race/unit_003E20A8/func_003E21D8.cpp | 8 | cop2,mmi,other | 6 | recompiled-from-asm |
| race/unit_003E20A8/func_003E2220.cpp | 8 | cop2,mmi,other | 6 | recompiled-from-asm |
| race/unit_003E20A8/func_003E3290.cpp | 7 | cop2,mmi,other | 6 | recompiled-from-asm |
| race/unit_003E20A8/func_003E3458.cpp | 6 | cop2,mmi,other | 6 | recompiled-from-asm |
| media/mGTShirtPS2/func_001C2E90.cpp | 1 | irq | 0 | compiled-as-is |
| media/unit_001C3958/func_001C3AA0.cpp | 1 | irq | 0 | compiled-as-is |
| media/unit_001C3958/func_001C4A90.cpp | 1 | irq | 0 | compiled-as-is |
| media/unit_001C4BE0/func_001C4BE0.cpp | 1 | irq | 0 | compiled-as-is |
| media/unit_001C4BE0/func_001C4C68.cpp | 1 | irq | 0 | compiled-as-is |
| media/unit_001C4BE0/func_001C4CD0.cpp | 1 | irq | 0 | compiled-as-is |
| media/unit_001C4BE0/func_001C4DF8.cpp | 1 | irq | 0 | compiled-as-is |
| media/unit_001C4BE0/func_001C5000.cpp | 1 | irq | 0 | compiled-as-is |
| media/unit_001C4BE0/func_001C53C8.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_0054DF90/func_0054FEC8.cpp | 1 | sync | 0 | compiled-as-is |
| libstream/unit_0054DF90/func_00550188.cpp | 1 | sync | 0 | compiled-as-is |
| libstream/unit_0054DF90/func_005504C8.cpp | 12 | sync | 0 | override |
| libstream/unit_005547E8/func_00555268.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005547E8/func_00556488.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005547E8/func_0055E6D0.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005547E8/func_005627D0.c | 2 | sync | 0 | override |
| libstream/unit_005547E8/func_00562D58.cpp | 1 | sync | 0 | override |
| libstream/unit_005547E8/func_00562D90.cpp | 1 | sync | 0 | compiled-as-is |
| libstream/unit_005547E8/func_00562E90.cpp | 1 | sync | 0 | compiled-as-is |
| libstream/unit_005547E8/func_00563028.cpp | 1 | sync | 0 | compiled-as-is |
| libstream/unit_005547E8/func_00563198.c | 1 | sync | 0 | override |
| libstream/unit_005547E8/func_00563200.c | 1 | sync | 0 | override |
| libstream/unit_005547E8/func_00563258.cpp | 1 | sync | 0 | override |
| libstream/unit_005547E8/func_00563298.c | 1 | sync | 0 | override |
| libstream/unit_005676B0/func_005684E0.cpp | 2 | sync | 0 | override |
| libstream/unit_005676B0/func_00568568.cpp | 1 | sync | 0 | override |
| libstream/unit_005676B0/func_00568610.c | 1 | sync | 0 | override |
| libstream/unit_005676B0/func_00568660.c | 1 | sync | 0 | override |
| libstream/unit_005676B0/func_00575C58.cpp | 1 | syscall | 1 | compile-failed->stub |
| libstream/unit_005676B0/func_00575C68.cpp | 1 | syscall | 1 | recompiled-from-asm |
| libstream/unit_005676B0/func_00576140.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00576418.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00576550.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00576640.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005676B0/func_005767E0.cpp | 1 | irq | 0 | override |
| libstream/unit_005676B0/func_005768D8.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00576968.cpp | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00576A48.cpp | 2 | cop0,sync | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00576AD8.cpp | 2 | cop0,sync | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00576B28.cpp | 2 | cop0,sync | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00577F10.c | 1 | irq | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00577F80.cpp | 2 | cop0,sync | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00578400.cpp | 2 | cop0,sync | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00578480.cpp | 2 | cop0,sync | 0 | compiled-as-is |
| libstream/unit_005676B0/func_00578828.cpp | 2 | cop0,sync | 0 | compiled-as-is |
| libstream/unit_0057A128/func_00583B88.cpp | 2 | irq,sync | 0 | compiled-as-is |
| runtime/unit_0059BE80/func_005AE130.c | 2 | sync | 0 | compiled-as-is |
| runtime/unit_0059BE80/func_005AE1C0.c | 2 | sync | 0 | compiled-as-is |
| runtime/unit_0059BE80/func_005AE3A0.c | 5 | cop0,irq,sync | 0 | compiled-as-is |
| runtime/unit_0059BE80/func_005AE598.c | 1 | cop0 | 1 | runtime-native |
| runtime/unit_0059BE80/func_005AE6D8.c | 1 | cop0 | 1 | compile-failed->stub |
| runtime/unit_0059BE80/func_005AE770.cpp | 1 | cop0 | 0 | runtime-native |
| runtime/unit_0059BE80/func_005AE780.c | 2 | cop0,sync | 0 | compiled-as-is |
| runtime/unit_0059BE80/func_005AE7E8.c | 2 | cop0,sync | 0 | compiled-as-is |

### COP2 (VU0 macro mode) and CPU-control functions found by disassembly

| subsystem | cop2 fns | cpu-ctl fns | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|---|---|
| race | 18 | 0 | 0 | 0 | 6 | 0 | 6 | 2 | 0 | 4 |
| engine | 20 | 0 | 0 | 0 | 12 | 0 | 5 | 0 | 0 | 3 |
| startup | 0 | 2 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 2 |
| media | 0 | 9 | 0 | 0 | 0 | 0 | 9 | 0 | 0 | 0 |
| libstream | 0 | 41 | 0 | 1 | 0 | 12 | 28 | 0 | 0 | 0 |
| runtime | 0 | 195 | 78 | 5 | 0 | 0 | 22 | 1 | 6 | 83 |
| network | 61 | 63 | 0 | 38 | 14 | 8 | 55 | 2 | 3 | 4 |
| adhoc | 0 | 4 | 0 | 0 | 0 | 0 | 4 | 0 | 0 | 0 |

## (c) Hardware-window addresses dereferenced

### From decomp source literals

| window | group | context | literals (first 20 per file) |
|---|---|---|---|
| ee_io | dma | deref | 147 |
| ee_io | gif_gs | deref | 3 |
| ee_io | ipu | bare | 2 |
| ee_io | ipu | deref | 35 |
| ee_io | kernel | bare | 33 |
| ee_io | kernel | deref | 19 |
| ee_io | vif_vu | deref | 5 |
| gs_priv | gif_gs | deref | 14 |
| spr | spr | bare | 18 |
| spr | spr | deref | 18 |
| vu_mem | vif_vu | bare | 9 |

`deref` = the literal is cast to a pointer / wrapped in `REG(...)` (a real poke); `bare` = a hardware-range constant that may be data. Files with at least one `deref` literal:

| source | deref | bare | groups | resolution |
|---|---|---|---|---|
| libstream/unit_0054DF90/func_0054FEC8.cpp | 7 | 0 | dma | compiled-as-is |
| libstream/unit_0054DF90/func_00550188.cpp | 11 | 0 | dma | compiled-as-is |
| libstream/unit_0054DF90/func_005504C8.cpp | 14 | 0 | dma,ipu | override |
| libstream/unit_005547E8/func_005627D0.c | 3 | 0 | dma | override |
| libstream/unit_005547E8/func_00562D20.cpp | 1 | 0 | ipu | override |
| libstream/unit_005547E8/func_00562D58.cpp | 1 | 0 | ipu | override |
| libstream/unit_005547E8/func_00562D90.cpp | 7 | 0 | dma | compiled-as-is |
| libstream/unit_005547E8/func_00562E90.cpp | 20 | 0 | dma,ipu | compiled-as-is |
| libstream/unit_005547E8/func_00563028.cpp | 17 | 0 | dma | compiled-as-is |
| libstream/unit_005547E8/func_00563198.c | 1 | 0 | ipu | override |
| libstream/unit_005547E8/func_00563200.c | 2 | 0 | ipu | override |
| libstream/unit_005547E8/func_00563258.cpp | 1 | 0 | ipu | override |
| libstream/unit_005547E8/func_00563298.c | 1 | 0 | ipu | override |
| libstream/unit_005547E8/func_00563F98.cpp | 1 | 0 | spr | compiled-as-is |
| libstream/unit_005676B0/func_005684E0.cpp | 4 | 0 | ipu | override |
| libstream/unit_005676B0/func_00568568.cpp | 2 | 0 | ipu | override |
| libstream/unit_0057A128/func_0057FD08.c | 1 | 0 | gif_gs | compiled-as-is |
| runtime/unit_0059BE80/func_005AE130.c | 3 | 0 | kernel | compiled-as-is |
| runtime/unit_0059BE80/func_005AE1C0.c | 3 | 0 | kernel | compiled-as-is |
| runtime/unit_0059BE80/func_005AF4C8.c | 2 | 0 | kernel | compiled-as-is |
| runtime/unit_0059BE80/func_005B08C8.c | 3 | 0 | dma | override |
| runtime/unit_0059BE80/func_005B7A40.c | 1 | 0 | kernel | compiled-as-is |
| runtime/unit_0059BE80/func_005B7BB8.c | 1 | 0 | kernel | compiled-as-is |
| runtime/unit_0059BE80/func_005B7DC8.c | 1 | 0 | kernel | compiled-as-is |
| runtime/unit_0059BE80/func_005B7DF8.c | 1 | 0 | kernel | compiled-as-is |
| runtime/unit_0059BE80/func_005B7E88.c | 1 | 0 | kernel | compiled-as-is |
| runtime/unit_0059BE80/func_005B7F08.c | 2 | 0 | kernel | override |
| network/unit_00494578/func_0049CC38.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_0049FEE8.cpp | 1 | 0 | gif_gs | compiled-as-is |
| network/unit_00494578/func_004A0738.cpp | 1 | 0 | gif_gs | compile-failed->stub |
| network/unit_00494578/func_004A07F8.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A0808.cpp | 1 | 0 | gif_gs | compiled-as-is |
| network/unit_00494578/func_004A0910.cpp | 2 | 0 | gif_gs | compiled-as-is |
| network/unit_00494578/func_004A0C10.cpp | 7 | 0 | gif_gs | compiled-as-is |
| network/unit_00494578/func_004A0D98.cpp | 3 | 0 | dma | compiled-as-is |
| network/unit_00494578/func_004A1A88.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A1A98.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A20C8.cpp | 5 | 0 | gif_gs,vif_vu | override |
| network/unit_00494578/func_004A3078.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A5BE0.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A60B0.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A60E0.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A7B40.cpp | 2 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A7B50.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A7C00.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A7C38.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A7CA0.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004A7CD0.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004AB030.cpp | 1 | 0 | spr | compiled-as-is |
| network/unit_00494578/func_004AB548.c | 4 | 0 | dma,vif_vu | compiled-as-is |
| network/unit_00494578/func_004AB668.c | 1 | 0 | gif_gs | compiled-as-is |
| network/unit_00494578/func_00539718.cpp | 4 | 0 | kernel | compiled-as-is |
| network/unit_00494578/func_0054C8F0.cpp | 36 | 0 | dma | compiled-as-is |
| network/unit_00494578/func_0054CDF0.cpp | 19 | 0 | dma | compiled-as-is |
| network/unit_00494578/func_0054CFA8.c | 5 | 0 | dma | compiled-as-is |
| network/unit_00494578/func_0054D070.c | 1 | 0 | ipu | runtime-native |
| network/unit_00494578/func_0054D248.cpp | 3 | 0 | ipu | override |
| network/unit_00494578/func_0054D2F8.cpp | 3 | 0 | ipu | override |
| network/unit_00494578/func_0054D3A8.cpp | 3 | 0 | ipu | override |
| network/unit_00494578/func_0054D470.cpp | 3 | 0 | ipu | override |
| network/unit_00494578/func_0054D530.cpp | 2 | 1 | ipu,kernel | override |
| network/unit_00494578/func_0054D5C8.cpp | 2 | 0 | ipu | override |
| network/unit_00494578/func_0054D638.cpp | 2 | 0 | dma | override |
| network/unit_00494578/func_0054D730.cpp | 9 | 0 | dma | compiled-as-is |
| network/unit_00494578/func_0054D888.cpp | 1 | 0 | ipu | override |
| network/unit_00494578/func_0054D9A0.cpp | 3 | 0 | dma | compiled-as-is |
| network/unit_00494578/func_0054DA18.cpp | 7 | 0 | dma | compiled-as-is |
| network/unit_00494578/pglGetColor1ui.cpp | 1 | 0 | spr | compiled-as-is |

### From disassembly (constant-built base register)

| group | functions | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|---|
| kernel | 11 | 0 | 0 | 0 | 1 | 9 | 0 | 1 | 0 |
| dma | 22 | 0 | 1 | 1 | 4 | 15 | 0 | 0 | 1 |
| gif_gs | 13 | 0 | 3 | 1 | 1 | 6 | 1 | 0 | 1 |
| vif_vu | 6 | 0 | 2 | 1 | 1 | 1 | 0 | 0 | 1 |
| ipu | 23 | 0 | 1 | 0 | 17 | 5 | 0 | 0 | 0 |

### Which register pages the HAL itself reads or writes

`src/hal/memory.cpp:107-109` says the EE-register, VU and GS-privileged windows are plain mapped memory and that a native device thread acts on what the game writes there. The file it names, `src/hal/devices.cpp`,  does NOT exist in this checkout (`ls src/hal`): the HAL device code is dmac.cpp, gif.cpp, gs.cpp, ipu.cpp and kernel.cpp. So whether a compiled-as-is poke does anything must be checked per register page. Below, every 4 KB page of a hardware window that some `src/hal` file names with an address literal (grep of `0x10xxxxxx`-`0x1200xxxx`, `ps2_hw.h` excluded); a compiled-as-is toucher whose register lies in one of these pages MAY be acted on by that HAL code (UNVERIFIED which registers and whether polled or trapped: read the listed lines).

| page | HAL references (first 4) |
|---|---|
| 10002000 | src/hal/ipu.cpp:34 |
| 10003000 | src/hal/dmac.cpp:106, src/hal/dmac.cpp:247, src/hal/gif.cpp:131 |
| 10007000 | src/hal/ipu.cpp:34 |
| 10008000 | src/hal/dmac.cpp:28 |
| 10009000 | src/hal/dmac.cpp:28 |
| 1000A000 | src/hal/dmac.cpp:28, src/hal/gif.cpp:151 |
| 1000B000 | src/hal/dmac.cpp:28, src/hal/ipu.cpp:34, src/hal/ipu.cpp:35 |
| 1000C000 | src/hal/dmac.cpp:29 |
| 1000D000 | src/hal/dmac.cpp:29 |
| 1000E000 | src/hal/ipu.cpp:34 |
| 11000000 | src/hal/vu0.cpp:20 |
| 11004000 | src/hal/vu0.cpp:20 |
| 12000000 | src/hal/gs.cpp:421 |
| 12001000 | src/hal/gs.cpp:326, src/hal/gs.cpp:327, src/hal/kernel.cpp:347, src/hal/kernel.cpp:844 |

Compiled-as-is functions that touch a register window by disassembly: 31; of those, 22 touch a register in a page the HAL names (list in JSON `compiled_as_is_hal_page_hits`), 9 touch only pages no HAL file names (those pokes reach nothing). Functions reaching a page by a pointer passed in as an argument are not seen.

## Per-subsystem tables

| subsystem | SDK fns | callers | asm sources | asm stmts | hw-literal sources | reg-window fns | scratchpad fns | cop2 fns |
|---|---|---|---|---|---|---|---|---|
| race | 0 | 126 | 198 | 322 | 1 | 0 | 0 | 18 |
| engine | 0 | 42 | 37 | 52 | 0 | 0 | 0 | 20 |
| ui | 0 | 8 | 6 | 6 | 0 | 0 | 0 | 0 |
| gamedata | 0 | 13 | 3 | 3 | 0 | 0 | 0 | 0 |
| startup | 1 | 13 | 14 | 26 | 0 | 0 | 0 | 0 |
| media | 0 | 13 | 19 | 36 | 0 | 0 | 0 | 0 |
| libstream | 53 | 254 | 53 | 84 | 21 | 19 | 0 | 0 |
| runtime | 215 | 130 | 30 | 42 | 14 | 11 | 0 | 0 |
| network | 18 | 64 | 76 | 136 | 74 | 32 | 118 | 61 |
| adhoc | 0 | 0 | 4 | 4 | 0 | 0 | 0 | 0 |

### race

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| callers of SDK | 0 | 0 | 6 | 2 | 113 | 2 | 0 | 3 |
| register-window touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| scratchpad touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cop2 users | 0 | 0 | 6 | 0 | 6 | 2 | 0 | 4 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

### engine

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| callers of SDK | 0 | 0 | 0 | 0 | 41 | 0 | 0 | 1 |
| register-window touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| scratchpad touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cop2 users | 0 | 0 | 12 | 0 | 5 | 0 | 0 | 3 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

### ui

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| callers of SDK | 0 | 0 | 0 | 1 | 6 | 0 | 0 | 1 |
| register-window touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| scratchpad touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cop2 users | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

### gamedata

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| callers of SDK | 0 | 0 | 0 | 0 | 13 | 0 | 0 | 0 |
| register-window touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| scratchpad touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cop2 users | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

### startup

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 1 |
| callers of SDK | 0 | 0 | 0 | 0 | 12 | 0 | 0 | 1 |
| register-window touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| scratchpad touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cop2 users | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 2 |

### media

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| callers of SDK | 0 | 0 | 0 | 0 | 13 | 0 | 0 | 0 |
| register-window touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| scratchpad touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cop2 users | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 0 | 0 | 0 | 0 | 9 | 0 | 0 | 0 |

### libstream

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 0 | 0 | 22 | 0 | 17 | 0 | 1 | 13 |
| callers of SDK | 0 | 1 | 0 | 6 | 241 | 5 | 1 | 0 |
| register-window touchers | 0 | 0 | 0 | 11 | 8 | 0 | 0 | 0 |
| scratchpad touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cop2 users | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 0 | 1 | 0 | 12 | 28 | 0 | 0 | 0 |

### runtime

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 78 | 9 | 10 | 2 | 25 | 1 | 7 | 83 |
| callers of SDK | 0 | 0 | 0 | 3 | 125 | 2 | 0 | 0 |
| register-window touchers | 0 | 0 | 0 | 2 | 8 | 0 | 1 | 0 |
| scratchpad touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cop2 users | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 78 | 5 | 0 | 0 | 22 | 1 | 6 | 83 |

### network

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 0 | 15 | 2 | 0 | 0 | 0 | 0 | 1 |
| callers of SDK | 0 | 7 | 1 | 1 | 54 | 1 | 0 | 0 |
| register-window touchers | 0 | 5 | 1 | 9 | 15 | 1 | 0 | 1 |
| scratchpad touchers | 0 | 16 | 3 | 10 | 87 | 0 | 0 | 2 |
| cop2 users | 0 | 34 | 13 | 1 | 7 | 1 | 2 | 3 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 0 | 4 | 1 | 7 | 48 | 1 | 1 | 1 |

### adhoc

| class | hal-native | runtime-native | recompiled-from-asm | override | compiled-as-is | compile-failed->stub | link-stub | unresolved |
|---|---|---|---|---|---|---|---|---|
| SDK functions | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| callers of SDK | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| register-window touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| scratchpad touchers | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cop2 users | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| cpu control (cop0/ei/di/cache/sync/syscall) | 0 | 0 | 0 | 0 | 4 | 0 | 0 | 0 |

## Compiled-as-is hardware touchers (race-relevant subsystems first)

224 functions. Kinds: reg:<group> (register-window load/store by disassembly), cop2, cpu-ctl, spr (scratchpad, mapped by memory.cpp so harmless on PC but a 32-bit-pointer assumption), asm:<categories>, src-literal (deref literal in source).

| addr | subsys | source | kind |
|---|---|---|---|
| 003B8460 | race | race/unit_003B7470/func_003B8460.cpp | cop2 |
| 003B8DD8 | race | race/unit_003B7470/func_003B8DD8.cpp | cop2 |
| 003E26D0 | race | race/unit_003E20A8/func_003E26D0.c | cop2 |
| 003E3748 | race | race/unit_003E20A8/func_003E3748.cpp | cop2 |
| 003E7CC8 | race | race/unit_003E4DD0/func_003E7CC8.cpp | cop2 |
| 003E8728 | race | race/unit_003E4DD0/func_003E8728.cpp | cop2 |
| 0044DC90 | engine | engine/unit_0044D510/func_0044DC90.c | cop2 |
| 00451200 | engine | engine/unit_00450248/func_00451200.c | cop2 |
| 00452188 | engine | engine/unit_00450248/func_00452188.c | cop2 |
| 00454EF8 | engine | engine/unit_00450248/func_00454EF8.c | cop2 |
| 004568F0 | engine | gine/unit_00450248/ModelSet2__registerExternalTexSet.cpp | cop2 |
| 001C2E90 | media | media/mGTShirtPS2/func_001C2E90.cpp | cpu-ctl |
| 001C3AA0 | media | media/unit_001C3958/func_001C3AA0.cpp | cpu-ctl |
| 001C4A90 | media | media/unit_001C3958/func_001C4A90.cpp | cpu-ctl |
| 001C4BE0 | media | media/unit_001C4BE0/func_001C4BE0.cpp | cpu-ctl |
| 001C4C68 | media | media/unit_001C4BE0/func_001C4C68.cpp | cpu-ctl |
| 001C4CD0 | media | media/unit_001C4BE0/func_001C4CD0.cpp | cpu-ctl |
| 001C4DF8 | media | media/unit_001C4BE0/func_001C4DF8.cpp | cpu-ctl |
| 001C5000 | media | media/unit_001C4BE0/func_001C5000.cpp | cpu-ctl |
| 001C53C8 | media | media/unit_001C4BE0/func_001C53C8.cpp | cpu-ctl |
| 0054FEC8 | libstream | libstream/unit_0054DF90/func_0054FEC8.cpp | reg:dma |
| 00550188 | libstream | libstream/unit_0054DF90/func_00550188.cpp | reg:dma |
| 00555268 | libstream | libstream/unit_005547E8/func_00555268.cpp | cpu-ctl |
| 00555290 | libstream | libstream/unit_005547E8/func_00555290.c | cpu-ctl |
| 00556488 | libstream | libstream/unit_005547E8/func_00556488.cpp | cpu-ctl |
| 00557AF0 | libstream | libstream/unit_005547E8/func_00557AF0.c | cpu-ctl |
| 0055E6D0 | libstream | libstream/unit_005547E8/func_0055E6D0.cpp | cpu-ctl |
| 0055EB08 | libstream | libstream/unit_005547E8/func_0055EB08.c | cpu-ctl |
| 00562A70 | libstream | libstream/unit_005547E8/func_00562A70.cpp | reg:dma/ipu |
| 00562D90 | libstream | libstream/unit_005547E8/func_00562D90.cpp | reg:dma |
| 00562E90 | libstream | libstream/unit_005547E8/func_00562E90.cpp | reg:dma/ipu |
| 00563028 | libstream | libstream/unit_005547E8/func_00563028.cpp | reg:dma |
| 00563F98 | libstream | libstream/unit_005547E8/func_00563F98.cpp | src-literal |
| 00568230 | libstream | libstream/unit_005676B0/func_00568230.c | reg:dma/ipu,cpu-ctl |
| 00576140 | libstream | libstream/unit_005676B0/func_00576140.cpp | cpu-ctl |
| 00576418 | libstream | libstream/unit_005676B0/func_00576418.cpp | cpu-ctl |
| 00576550 | libstream | libstream/unit_005676B0/func_00576550.cpp | cpu-ctl |
| 00576640 | libstream | libstream/unit_005676B0/func_00576640.cpp | cpu-ctl |
| 005768D8 | libstream | libstream/unit_005676B0/func_005768D8.cpp | cpu-ctl |
| 00576968 | libstream | libstream/unit_005676B0/func_00576968.cpp | cpu-ctl |
| 00576A48 | libstream | libstream/unit_005676B0/func_00576A48.cpp | cpu-ctl |
| 00576AD8 | libstream | libstream/unit_005676B0/func_00576AD8.cpp | cpu-ctl |
| 00576B28 | libstream | libstream/unit_005676B0/func_00576B28.cpp | cpu-ctl |
| 00577F10 | libstream | libstream/unit_005676B0/func_00577F10.c | cpu-ctl |
| 00577F80 | libstream | libstream/unit_005676B0/func_00577F80.cpp | cpu-ctl |
| 00578400 | libstream | libstream/unit_005676B0/func_00578400.cpp | cpu-ctl |
| 00578480 | libstream | libstream/unit_005676B0/func_00578480.cpp | cpu-ctl |
| 00578828 | libstream | libstream/unit_005676B0/func_00578828.cpp | cpu-ctl |
| 0057FD08 | libstream | libstream/unit_0057A128/func_0057FD08.c | reg:gif_gs |
| 00583B88 | libstream | libstream/unit_0057A128/func_00583B88.cpp | cpu-ctl |
| 005AE130 | runtime | runtime/unit_0059BE80/func_005AE130.c | reg:kernel |
| 005AE1C0 | runtime | runtime/unit_0059BE80/func_005AE1C0.c | reg:kernel |
| 005AE3A0 | runtime | runtime/unit_0059BE80/func_005AE3A0.c | cpu-ctl |
| 005AE4C8 | runtime | runtime/unit_0059BE80/func_005AE4C8.c | cpu-ctl |
| 005AE780 | runtime | runtime/unit_0059BE80/func_005AE780.c | cpu-ctl |
| 005AE7E8 | runtime | runtime/unit_0059BE80/func_005AE7E8.c | cpu-ctl |
| 005AE850 | runtime | runtime/unit_0059BE80/func_005AE850.c | cpu-ctl |
| 005AE8B8 | runtime | runtime/unit_0059BE80/func_005AE8B8.c | cpu-ctl |
| 005AE920 | runtime | runtime/unit_0059BE80/func_005AE920.cpp | asm:sync |
| 005AE940 | runtime | runtime/unit_0059BE80/func_005AE940.cpp | asm:sync |
| 005AE960 | runtime | runtime/unit_0059BE80/func_005AE960.cpp | asm:sync |
| 005AE980 | runtime | runtime/unit_0059BE80/func_005AE980.cpp | asm:sync |
| 005AEC00 | runtime | runtime/unit_0059BE80/func_005AEC00.c | cpu-ctl |
| 005AED18 | runtime | runtime/unit_0059BE80/func_005AED18.c | cpu-ctl |
| 005AEF58 | runtime | runtime/unit_0059BE80/func_005AEF58.cpp | cpu-ctl |
| 005AF4C8 | runtime | runtime/unit_0059BE80/func_005AF4C8.c | reg:kernel |
| 005B0E30 | runtime | runtime/unit_0059BE80/func_005B0E30.c | cpu-ctl |
| 005B27F8 | runtime | runtime/unit_0059BE80/func_005B27F8.c | cpu-ctl |
| 005B7198 | runtime | runtime/unit_0059BE80/func_005B7198.c | cpu-ctl |
| 005B7A40 | runtime | runtime/unit_0059BE80/func_005B7A40.c | reg:kernel |
| 005B7BB8 | runtime | runtime/unit_0059BE80/func_005B7BB8.c | reg:kernel |
| 005B7DC8 | runtime | runtime/unit_0059BE80/func_005B7DC8.c | src-literal |
| 005B7DF8 | runtime | runtime/unit_0059BE80/func_005B7DF8.c | reg:kernel |
| 005B7E88 | runtime | runtime/unit_0059BE80/func_005B7E88.c | reg:kernel |
| 005B8120 | runtime | runtime/unit_0059BE80/func_005B8120.cpp | reg:kernel,cpu-ctl |
| 005B9AB0 | runtime | runtime/unit_0059BE80/func_005B9AB0.c | cpu-ctl |
| 0060FD48 | runtime | runtime/unit_005FF878/func_0060FD48.cpp | cpu-ctl |
| 006120C0 | runtime | runtime/unit_005FF878/func_006120C0.cpp | cpu-ctl |
| 004960E0 | network | network/unit_00494578/func_004960E0.c | cop2,spr |
| 004965D8 | network | network/unit_00494578/func_004965D8.c | cop2,spr |
| 00499C38 | network | network/unit_00494578/func_00499C38.cpp | cop2,spr |
| 0049C0D8 | network | network/unit_00494578/func_0049C0D8.cpp | cop2,spr |
| 0049D328 | network | network/unit_00494578/func_0049D328.cpp | cop2 |
| 0049FEE8 | network | network/unit_00494578/func_0049FEE8.cpp | reg:gif_gs |
| 004A07F8 | network | network/unit_00494578/func_004A07F8.cpp | src-literal |
| 004A0808 | network | network/unit_00494578/func_004A0808.cpp | reg:gif_gs,spr |
| 004A0910 | network | network/unit_00494578/func_004A0910.cpp | reg:gif_gs,spr |
| 004A0C10 | network | network/unit_00494578/func_004A0C10.cpp | reg:gif_gs,spr |
| 004A0D98 | network | network/unit_00494578/func_004A0D98.cpp | reg:dma |
| 004A1140 | network | network/unit_00494578/func_004A1140.cpp | asm:sync |
| 004A12B8 | network | network/unit_00494578/func_004A12B8.cpp | asm:sync |
| 004A1A88 | network | network/unit_00494578/func_004A1A88.cpp | src-literal |
| 004A1C98 | network | network/unit_00494578/func_004A1C98.cpp | asm:sync |
| 004A3078 | network | network/unit_00494578/func_004A3078.cpp | src-literal |
| 004A50C0 | network | network/unit_00494578/func_004A50C0.cpp | asm:sync |
| 004A6668 | network | network/unit_00494578/func_004A6668.cpp | cop2,spr |
| 004A6F50 | network | network/unit_00494578/func_004A6F50.cpp | cop2,spr |
| 004A7B40 | network | network/unit_00494578/func_004A7B40.cpp | src-literal |
| 004A7B50 | network | network/unit_00494578/func_004A7B40.cpp | src-literal |
| 004A7C28 | network | network/unit_00494578/pglGetColor1ui.cpp | src-literal |
| 004A7CD0 | network | network/unit_00494578/func_004A7CD0.cpp | src-literal |
| 004AB030 | network | network/unit_00494578/func_004AB030.cpp | src-literal |
| 004AB548 | network | network/unit_00494578/func_004AB548.c | reg:dma/vif_vu,cpu-ctl |
| 004AB668 | network | network/unit_00494578/func_004AB668.c | reg:gif_gs,cpu-ctl,spr |
| 004ABA50 | network | network/unit_00494578/func_004ABA50.cpp | asm:sync |
| 004EEF48 | network | network/unit_00494578/func_004EEF48.cpp | cpu-ctl |
| 004EF080 | network | network/unit_00494578/func_004EF080.cpp | cpu-ctl |
| 004EFA68 | network | network/unit_00494578/func_004EFA68.cpp | cpu-ctl |
| 004EFAA8 | network | network/unit_00494578/func_004EFAA8.cpp | cpu-ctl |
| 005035E0 | network | network/unit_00494578/func_005035E0.cpp | cpu-ctl |
| 00503630 | network | network/unit_00494578/func_00503630.cpp | cpu-ctl |
| 005036D8 | network | network/unit_00494578/func_005036D8.c | cpu-ctl |
| 00539718 | network | network/unit_00494578/func_00539718.cpp | reg:kernel |
| 00548178 | network | network/unit_00494578/func_00548178.cpp | cpu-ctl |
| 00548228 | network | network/unit_00494578/func_00548228.cpp | cpu-ctl |
| 00549808 | network | network/unit_00494578/func_00549808.cpp | cpu-ctl |
| 00549858 | network | network/unit_00494578/func_00549858.cpp | cpu-ctl |
| 00549900 | network | network/unit_00494578/func_00549900.cpp | cpu-ctl |
| 005499E0 | network | network/unit_00494578/func_005499E0.cpp | cpu-ctl |
| 00549B48 | network | network/unit_00494578/func_00549B48.cpp | cpu-ctl |
| 00549CA8 | network | network/unit_00494578/func_00549CA8.cpp | cpu-ctl |
| 00549D98 | network | network/unit_00494578/func_00549D98.cpp | cpu-ctl |
| 0054A1D8 | network | network/unit_00494578/func_0054A1D8.c | cpu-ctl |
| 0054A230 | network | network/unit_00494578/func_0054A230.cpp | cpu-ctl |
| 0054A370 | network | network/unit_00494578/func_0054A370.cpp | cpu-ctl |
| 0054A4A0 | network | network/unit_00494578/func_0054A4A0.c | cpu-ctl |
| 0054A530 | network | network/unit_00494578/func_0054A530.cpp | cpu-ctl |
| 0054A5E0 | network | network/unit_00494578/func_0054A5E0.cpp | cpu-ctl |
| 0054A690 | network | network/unit_00494578/func_0054A690.cpp | cpu-ctl |
| 0054A740 | network | network/unit_00494578/func_0054A740.cpp | cpu-ctl |
| 0054A7F0 | network | network/unit_00494578/func_0054A7F0.cpp | cpu-ctl |
| 0054C240 | network | network/unit_00494578/func_0054C240.cpp | cpu-ctl |
| 0054C2D0 | network | network/unit_00494578/func_0054C2D0.cpp | cpu-ctl |
| 0054C380 | network | network/unit_00494578/func_0054C380.cpp | cpu-ctl |
| 0054C6E8 | network | network/unit_00494578/func_0054C6E8.cpp | cpu-ctl |
| 0054C8F0 | network | network/unit_00494578/func_0054C8F0.cpp | reg:dma/ipu |
| 0054CDF0 | network | network/unit_00494578/func_0054CDF0.cpp | reg:dma |
| 0054CFA8 | network | network/unit_00494578/func_0054CFA8.c | reg:dma,cpu-ctl |
| 0054D0B8 | network | network/unit_00494578/func_0054D0B8.cpp | reg:ipu,cpu-ctl |
| 0054D730 | network | network/unit_00494578/func_0054D730.cpp | reg:dma |
| 0054D960 | network | network/unit_00494578/func_0054D960.cpp | cpu-ctl |
| 0054D9A0 | network | network/unit_00494578/func_0054D9A0.cpp | reg:dma,cpu-ctl |
| 0054DA18 | network | network/unit_00494578/func_0054DA18.cpp | reg:dma |
| 003285A8 | adhoc | adhoc/mModelMotion/func_003285A8.cpp | cpu-ctl |
| 003285F8 | adhoc | adhoc/mModelMotion/func_003285F8.cpp | cpu-ctl |
| 00328660 | adhoc | adhoc/unit_00328660/func_00328660.cpp | cpu-ctl |
| 003286B8 | adhoc | adhoc/unit_00328660/func_003286B8.cpp | cpu-ctl |

Scratchpad-only compiled-as-is functions: 77 (listed in JSON).

## Stubs and syscalls logged in the run, then every other stub

Source of reach evidence: `port_arc4/gt4.log` (present).

Logged `unimplemented PS2 function` (time = first log line; under 0.1 s is boot/init, not the race):

| addr | name | subsys | resolution | sdk | hw touch | asm note | first logged |
|---|---|---|---|---|---|---|---|
| 005A31F0 | fclose | runtime | link-stub |  |  |  | boot/init (first t=0.02s); post-boot (1 line, t=35.78s..35.78s; menu/movie/race, log has no race marker) |

Syscalls the kernel HAL does not implement, as logged in the same run, with the log time of the first occurrence (a time under 0.1 s is boot/init, before `main` ran; the log has no race-start marker, so later ones are only 'post-boot'):

| syscall | name (pcsx2 bios[] / ps2sdk) | hal case present in kernel.cpp | first logged |
|---|---|---|---|
| 90 | iReferEventFlagStatus (pcsx2) / Copy (ps2sdk) | no case 0x5A in hal::Dispatch (logged not implemented) | boot/init (first t=0.02s) |
| 91 | GetEntryAddress | no case 0x5B in hal::Dispatch (logged not implemented) | boot/init (first t=0.02s) |
| 107 | sceSifStopDma | no case 0x6B in hal::Dispatch (logged not implemented) | boot/init (first t=0.03s) |
| 111 | GetOsdConfigParam2 | no case 0x6F in hal::Dispatch (logged not implemented) | boot/init (first t=0.03s) |
| 252 | SetAlarm | no case 0xFC in hal::Dispatch (logged not implemented) | post-boot (1 line, t=3.24s..3.24s; menu/movie/race, log has no race marker) |
| 253 | iSetAlarm | no case 0xFD in hal::Dispatch (logged not implemented) | post-boot (1 line, t=3.25s..3.25s; menu/movie/race, log has no race marker) |

Syscalls logged hot (more than 1000 calls) in the same run. The log prints `number & 0xFF` (kernel.cpp `g_syscallCount[number & 0xFF]`), so an i-variant (negative number, folded by `Dispatch` to `c = -n`) is logged as 256+n; a logged value is shown as the negative number when the link stubs (`build/game/gen/stubs.c`) call `gt4_syscall` with that negative number:

| syscall | name | calls | case in hal::Dispatch |
|---|---|---|---|
| -67 | iSignalSema | 68965 | yes |
| -27 | _iDisableIntc | 1036 | yes |
| 20 | _EnableIntc | 1043 | yes |
| 41 | ChangeThreadPriority | 444047 | yes |
| 47 | GetThreadId | 3002939 | yes |
| 50 | SleepThread | 37024 | yes |
| 51 | WakeupThread | 19840 | yes |
| 52 | _iWakeupThread | 17346 | yes |
| 53 | CancelWakeupThread | 8725 | yes |
| 66 | SignalSema | 47184 | yes |
| 68 | WaitSema | 113848 | yes |
| 69 | PollSema | 2317 | yes |
| 100 | FlushCache | 7381 | yes |

All other link-stubs (55; `link-stub` and `compile-failed->stub`), hardware-touching first:

| addr | name | subsys | resolution | sdk | hw touch | asm note |
|---|---|---|---|---|---|---|
| 0058A4A8 | func_0058A4A8 | libstream | link-stub | yes |  | SDK hand assembly: one routine of 8 entr |
| 005AE388 | close | runtime | link-stub | yes | cpu-ctl |  |
| 005B28A8 | func_005B28A8 | runtime | link-stub | yes |  |  |
| 005B8158 | func_005B8158 | runtime | link-stub | yes | kernel |  |
| 005B9D00 | func_005B9D00 | runtime | link-stub | yes | cpu-ctl | exception handler: COP0 save/restore, sy |
| 004A0738 | func_004A0738 | network | compile-failed->stub |  | cpu-ctl,gif_gs |  |
| 004AC260 | func_004AC260 | network | link-stub |  | cop2 | VU0 sine/cosine (hand asm): $t0-$t9 by h |
| 004AC334 | func_004AC334 | network | link-stub |  | cop2 | VU0 sine/cosine (hand asm): second entry |
| 00539688 | func_00539688 | network | link-stub |  | cpu-ctl | hand assembly: accumulates in $at, reads |
| 00349418 | func_00349418 | race | link-stub |  |  |  |
| 0040FC78 | func_0040FC78 | race | link-stub |  |  |  |
| 00469918 | func_00469918 | engine | link-stub |  |  |  |
| 0046FA10 | func_0046FA10 | engine | link-stub |  |  |  |
| 00470DF0 | func_00470DF0 | engine | link-stub |  |  |  |
| 00490D08 | func_00490D08 | engine | link-stub |  |  |  |
| 00492EF0 | func_00492EF0 | engine | link-stub |  |  |  |
| 0056DE38 | func_0056DE38 | libstream | link-stub |  |  |  |
| 0056DF58 | func_0056DF58 | libstream | link-stub |  |  |  |
| 0056E170 | func_0056E170 | libstream | link-stub |  |  |  |
| 0056E2C0 | func_0056E2C0 | libstream | link-stub |  |  |  |
| 0057F360 | func_0057F360 | libstream | link-stub |  |  |  |
| 0057F418 | func_0057F418 | libstream | link-stub |  |  |  |
| 005803E0 | func_005803E0 | libstream | link-stub |  |  |  |
| 00587F88 | func_00587F88 | libstream | link-stub |  |  |  |
| 00588468 | func_00588468 | libstream | link-stub |  |  |  |
| 005898C0 | func_005898C0 | libstream | link-stub |  |  |  |
| 00590FD8 | func_00590FD8 | libstream | compile-failed->stub |  |  |  |
| 00593B08 | func_00593B08 | libstream | link-stub |  |  |  |
| 005A3AB8 | fseek | runtime | link-stub |  |  |  |
| 005B8B68 | func_005B8B68 | runtime | compile-failed->stub |  |  |  |
| 005B9390 | func_005B9390 | runtime | compile-failed->stub |  |  |  |
| 005B9AF0 | func_005B9AF0 | runtime | link-stub |  |  |  |
| 005B9F40 | func_005B9F40 | runtime | link-stub |  |  |  |
| 005BD650 | __throw | runtime | compile-failed->stub |  |  |  |
| 005BD7A0 | __rethrow | runtime | compile-failed->stub |  |  |  |
| 005C19D0 | bad_exception__structor_0 | runtime | compile-failed->stub |  |  |  |
| 005C1B98 | bad_cast__structor_0 | runtime | compile-failed->stub |  |  |  |
| 005C1C00 | bad_typeid__structor_0 | runtime | link-stub |  |  |  |
| 005F45E0 | func_005F45E0 | runtime | link-stub |  |  |  |
| 00498E48 | func_00498E48 | network | link-stub |  |  |  |
| 0049DA60 | func_0049DA60 | network | link-stub |  |  |  |
| 004AC034 | func_004AC034 | network | link-stub |  |  |  |
| 004D0000 | func_004D0000 | network | link-stub |  |  |  |
| 004D22F0 | func_004D22F0 | network | link-stub |  |  |  |
| 004D7830 | func_004D7830 | network | link-stub |  |  |  |
| 004DA388 | func_004DA388 | network | link-stub |  |  |  |
| 004DE638 | func_004DE638 | network | link-stub |  |  |  |
| 004E25C0 | func_004E25C0 | network | link-stub |  |  |  |
| 005024B0 | func_005024B0 | network | link-stub |  |  |  |
| 00514D90 | func_00514D90 | network | link-stub |  |  |  |
| 00516B40 | func_00516B40 | network | link-stub |  |  |  |
| 00530630 | func_00530630 | network | link-stub |  |  |  |
| 005319A8 | func_005319A8 | network | link-stub |  |  |  |
| 005464B0 | func_005464B0 | network | link-stub |  |  |  |
| 00546668 | func_00546668 | network | link-stub |  |  |  |

No-op stubs (port_link.py NOOPS; an SDK call silently dropped):

| addr | note |
|---|---|
| 0058B320 | SDK debug break stubs |
| 005AE4F0 |  |
| 005B0F78 | sceSifWriteBackDCache |
| 005B7B18 | kernel-mode switch |

## Proposed boundary API grouping

Each group names where its routed functions should live. The group of an SDK function is decided by (1) its sce name prefix, (2) the syscall name, (3) the hardware family it touches, else `unclassified`. Counts are the functions of the inventory per group (SDK functions / callers / register-window touchers / cop2 users).

| group | sdk fns | callers | reg-window fns | cop2 fns | lives in | spec to follow |
|---|---|---|---|---|---|---|
| kernel | 175 | 370 | 11 | 0 | src/hal/kernel.cpp (+ kernel.h) | ps2sdk ee/kernel/include/kernel.h; pcsx2 R5900OpcodeImpl.cpp bios[] table |
| dma | 12 | 11 | 22 | 0 | src/hal/dmac.cpp (+ dmac.h) | ps2tek 'DMAC I/O'; pcsx2 Dmac.h |
| gif_gs | 8 | 1 | 13 | 0 | src/hal/gif.cpp, src/hal/gs.cpp | ps2tek 'GIF I/O', 'Privileged GS registers'; ps2sdk ee/libgraph |
| vif_vu | 17 | 210 | 6 | 99 | src/hal/vu0.cpp, src/hal/vu1.cpp (+ src/vumath for the math core) | ps2tek 'VIF Commands', 'VU0 macro mode'; pcsx2 VUops.cpp |
| ipu | 0 | 0 | 23 | 0 | src/hal/ipu.cpp (+ ipu_core.cpp) | ps2tek 'IPU I/O Registers'; pcsx2 IPU/IPU.h |
| sif_iop | 30 | 140 | 0 | 0 | src/hal/iop.cpp | ps2sdk ee/kernel/src/sifrpc.c, sifcmd.c; ps2tek 'SIF Registers' |
| pad | 0 | 0 | 0 | 0 | src/hal/iop_pad.cpp | ps2sdk iop/ and ee/libpad (RPC ids) |
| mc | 0 | 0 | 0 | 0 | src/hal/iop_mc.cpp | ps2sdk ee/libmc |
| cdvd | 5 | 3 | 0 | 0 | src/hal/iop_cdvd.cpp | ps2sdk ee/cdvd; pcsx2 CDVD/ |
| sound | 0 | 0 | 0 | 0 | src/hal/ (new iop_sd.cpp; none exists yet) | ps2sdk iop/sound/sd |
| unclassified | 40 | 10 | 0 | 0 | (decide per function) | n/a |

**kernel** -> `src/hal/kernel.cpp (+ kernel.h)`. hal::kernel::*: threads, semaphores, intc/dmac handlers, alarms, cache ops, cop0 Status/Count, di/ei, syscall dispatch (already gt4_syscall).
  Known SDK entry points to route: AddIntcHandler, AddSbusIntcHandler, CancelWakeupThread, ChangeThreadPriority, ClearEventFlag (pcsx2) / xlaunch (ps2sdk), CpuConfig, CreateEventFlag, CreateSema, CreateThread, DeleteEventFlag, DeleteSema, DeleteThread, DisableCache, DisableDispatchThread, DisableIntcHandler, EnableCache, EnableDispatchThread, EnableIntcHandler, EndOfHeap, ExecOSD, ExecPS2, Exit (pcsx2) / KExit (ps2sdk), ExitDeleteThread, ExitThread, FindAddress, FlushCache, FullReset, GetCop0, GetEntryAddress, GetMemorySize, GetOsdConfigParam, GetOsdConfigParam2, GetThreadId, Interrupt2Iop, JoinThread (pcsx2) / RFU059 (ps2sdk), KSeg0, LoadExecPS2, MachineType, PSMode, PollEventFlag (pcsx2) / GetTLBEntry (ps2sdk) ....
  Registers touched by game functions (disasm, exact addresses): 10000000 PS2_T0_COUNT (src/hal/ps2_hw.h:65) x1; 10000800 PS2_T1_COUNT (src/hal/ps2_hw.h:69) x1; 10001000 PS2_T2_COUNT (src/hal/ps2_hw.h:73) x3; 10001010 PS2_T2_MODE (src/hal/ps2_hw.h:74) x6; 10001800 PS2_T3_COUNT (src/hal/ps2_hw.h:76) x1; 10001810 PS2_T3_MODE (src/hal/ps2_hw.h:77) x1; 1000F000 PS2_INTC_STAT (src/hal/ps2_hw.h:344) x2; 1000F130 UNVERIFIED: no cited register at this exact address x1.

**dma** -> `src/hal/dmac.cpp (+ dmac.h)`. hal::dmac::{Start(ch, tag/madr, qwc, chcr), Wait(ch), Stat(), Enable/Disable} replacing REG(0x1000Bxxx)-style pokes and the sceDma* wrappers.
  Known SDK entry points to route: AddDmacHandler, DisableDmacHandler, EnableDmacHandler, RemoveDmacHandler, _DisableDmac, _EnableDmac, _ReleaseAlarm, _SetAlarm, _iDisableDmac, _iEnableDmac.
  Registers touched by game functions (disasm, exact addresses): 10009000 PS2_D1_CHCR (src/hal/ps2_hw.h:226) x2; 10009010 PS2_D1_MADR (src/hal/ps2_hw.h:227) x1; 10009020 PS2_D1_QWC (src/hal/ps2_hw.h:228) x2; 10009030 PS2_D1_TADR (src/hal/ps2_hw.h:229) x1; 1000A000 PS2_D2_CHCR (src/hal/ps2_hw.h:233) x3; 1000A020 PS2_D2_QWC (src/hal/ps2_hw.h:235) x3; 1000B000 PS2_D3_CHCR (src/hal/ps2_hw.h:240) x8; 1000B010 PS2_D3_MADR (src/hal/ps2_hw.h:241) x7; 1000B020 PS2_D3_QWC (src/hal/ps2_hw.h:242) x8; 1000B400 PS2_D4_CHCR (src/hal/ps2_hw.h:244) x6; 1000B410 PS2_D4_MADR (src/hal/ps2_hw.h:245) x8; 1000B420 PS2_D4_QWC (src/hal/ps2_hw.h:246) x7; 1000B430 PS2_D4_TADR (src/hal/ps2_hw.h:247) x5; 1000C000 PS2_D5_CHCR (src/hal/ps2_hw.h:249) x1; 1000D010 PS2_D8_MADR (src/hal/ps2_hw.h:263) x1; 1000D020 PS2_D8_QWC (src/hal/ps2_hw.h:264) x1; 1000D410 PS2_D9_MADR (src/hal/ps2_hw.h:268) x1; 1000D420 PS2_D9_QWC (src/hal/ps2_hw.h:269) x1; 1000D480 PS2_D9_SADR (src/hal/ps2_hw.h:271) x1; 1000E000 PS2_D_CTRL (src/hal/ps2_hw.h:297) x1; 1000E010 PS2_D_STAT (src/hal/ps2_hw.h:298) x10; 1000E020 PS2_D_PCR (src/hal/ps2_hw.h:299) x3; 1000E030 PS2_D_SQWC (src/hal/ps2_hw.h:300) x1; 1000F520 PS2_D_ENABLER (src/hal/ps2_hw.h:304) x9 ....

**gif_gs** -> `src/hal/gif.cpp, src/hal/gs.cpp`. hal::gif::SendPacket(qwc, data), hal::gs::{SetCrt, ReadCsr, WriteImr, SyncV, Reset} replacing GS-privileged (0x1200xxxx) and GIF (0x1000300x) register pokes and libgraph/libdma GIF wrappers.
  Known SDK entry points to route: GetGsHParam, GetGsVParam, GsGetIMR, GsGetIMR_iGsPutIMR (pcsx2) / GsPutIMR (ps2sdk), SetGsCrt, SetGsHParam, SetGsVParam, SetVSyncFlag.
  Registers touched by game functions (disasm, exact addresses): 10003000 PS2_GIF_CTRL (src/hal/ps2_hw.h:116) x2; 10003010 PS2_GIF_MODE (src/hal/ps2_hw.h:117) x2; 10003020 PS2_GIF_STAT (src/hal/ps2_hw.h:118) x1; 12000000 PS2_GS_PMODE (src/hal/ps2_hw.h:381) x2; 12000020 PS2_GS_SMODE2 (src/hal/ps2_hw.h:383) x1; 12000070 PS2_GS_DISPFB1 (src/hal/ps2_hw.h:388) x1; 12000080 PS2_GS_DISPLAY1 (src/hal/ps2_hw.h:389) x1; 12000090 PS2_GS_DISPFB2 (src/hal/ps2_hw.h:390) x1; 120000A0 PS2_GS_DISPLAY2 (src/hal/ps2_hw.h:391) x1; 120000E0 PS2_GS_BGCOLOR (src/hal/ps2_hw.h:395) x1; 12001000 PS2_GS_CSR (src/hal/ps2_hw.h:396) x5; 12001010 PS2_GS_IMR (src/hal/ps2_hw.h:397) x3; 12001040 PS2_GS_BUSDIR (src/hal/ps2_hw.h:398) x2.

**vif_vu** -> `src/hal/vu0.cpp, src/hal/vu1.cpp (+ src/vumath for the math core)`. hal::vu0::{Run(microprogram pc), LoadRegs/StoreRegs} for COP2 macro mode, hal::vif::{UploadMicro, Mscal, Flush, Direct} for VIF1; the 119 COP2-using functions call these, never raw lqc2/sqc2.
  Registers touched by game functions (disasm, exact addresses): 10003810 PS2_VIF0_FBRST (src/hal/ps2_hw.h:148) x1; 10003820 PS2_VIF0_ERR (src/hal/ps2_hw.h:149) x1; 10003C00 PS2_VIF1_STAT (src/hal/ps2_hw.h:166) x4; 10003C10 PS2_VIF1_FBRST (src/hal/ps2_hw.h:167) x4.

**ipu** -> `src/hal/ipu.cpp (+ ipu_core.cpp)`. hal::ipu::{Reset, SetOutput, Command(cmd), ReadStatus, FeedBits(buf, n)} replacing gt4_ipu_rd/wr/rd64/wr128 in the movie decoders.
  Registers touched by game functions (disasm, exact addresses): 10002000 PS2_IPU_CMD (src/hal/ps2_hw.h:92) x17; 10002010 PS2_IPU_CTRL (src/hal/ps2_hw.h:93) x14; 10002020 PS2_IPU_BP (src/hal/ps2_hw.h:94) x7; 10007010 PS2_IPU_IN_FIFO (src/hal/ps2_hw.h:97) x3.

**sif_iop** -> `src/hal/iop.cpp`. hal::iop::{Bind(client, sid), Call(client, fno, send, recv), SifDma*, SifReg} (sceSif*/sceFs*/sceErx*/sceDbc* wrappers all reduce to RPC).
  Known SDK entry points to route: Deci2Call, _sceErxGetSysMemoryInfo, _sceErxReferModuleStatus, _sceErxReleaseModule, _sceErxSelfStopUnloadLoadStartModuleFile, _sceErxSync, _sceErxUnLinkLibraryClients, _sceFs_Rcv_Intr, _sceSifCmdIntrHdlr, isceSifSetDChain, isceSifSetDma, sceDbcCrea, sceDbcSRData, sceDbcSendData, sceDbcSendData3, sceFsAddDrv, sceFsSetIopBuf, sceSifAddCmdHandler, sceSifBindRpc, sceSifCall, sceSifCallRpc, sceSifDmaStat, sceSifExec, sceSifGetReg, sceSifSetDChain, sceSifSetDma, sceSifSetReg, sceSifStopDma, sceSifWriteBackDCache, sceTtyWrit.

**pad** -> `src/hal/iop_pad.cpp`. hal::pad::{Open, Read, SetActuator, State} (scePad/scePad2/libpad over SIF RPC).

**mc** -> `src/hal/iop_mc.cpp`. hal::mc::{Init, Open, Read, Write, GetDir, Format, ...} (sceMc*).

**cdvd** -> `src/hal/iop_cdvd.cpp`. hal::cdvd::{Init, Read(lsn, n, buf), SearchFile, Sync, StRead*, Clock} (sceCd*).
  Known SDK entry points to route: sceCdRead, sceCdReadIOPm, sceCdSync, sceCddaStRead.

**sound** -> `src/hal/ (new iop_sd.cpp; none exists yet)`. hal::sd::{Init, SetParam, TransMem, KeyOn, ...} (libsd/sceSd* over SIF RPC); stub to silence first (no sound yet).

**unclassified** -> `(decide per function)`. SDK functions with no name/syscall/hw evidence; classify from disassembly before routing.

Scratchpad (`0x70000000`): not a boundary group; it is ordinary memory on PC (`src/hal/memory.h`). The 32-bit assumption, not the hardware, is what needs fixing there.

Ordering suggestion: kernel and sif_iop first (every other group sits on them), then dma + gif_gs + vif_vu (the render path and the black 3D world), then ipu/cdvd/pad/mc/sound.

## SPOTCHECK
<!-- BEGIN SPOTCHECK -->
Hand check #1: `py -3 tools/check_hw_isolation.py --spot 25 11`, every entry compared with the decomp source / build copy / `py -3 tools/ee_dis.py`. Result: 25 of 25 entries confirmed (100%); one has a coarse category label (row 8).

| # / kind | entry | tool claim | checked against | verdict |
|---|---|---|---|---|
| 1 asm src | race/RaceReplayModeDisplay/..__render_main.cpp | 1 fpu stmt, port_remaining 0 | decomp line 36 has `min.s`; build/game/src copy has 0 `min.s` | ok |
| 2 caller | 005B40A8 | calls SDK 5ADCA0 5ADCB0 5ADCE0 5B27F8 | ee_dis.py shows jal to all four (syscall 64/65/68 stubs) | ok |
| 3 cop2 | 0049F4C8 | 30 cop2 insns, recompiled-from-asm | ee_dis.py: vnop, vmove.xyzw ... (45 matching lines); recomp_gen_7.c holds the block | ok |
| 4 cpu-ctl | 00551728 | sync+ei, runtime-native rt_archive_load | ee_dis.py 00551740 sync, 00551744 ei; nm_cache: rt_archive_load.o defines _func_00551728 | ok |
| 5 lit src | network/.../func_004A7B40.cpp | 0x70002000 deref (spr) | source line 10 `(volatile Regs *)0x70002000` | ok |
| 6 reg-win | 005B08C8 | reads 1000E010 (D_STAT) and 1000C000 (D5_CHCR), override | ee_dis.py 005B0A04 lui 0x1000/ori 0xE010/lw, 005B0A24 lui/ori 0xC000/lw; override file exists | ok |
| 7 sdk | 005ADA10 | syscall 23 _DisableDmac, hal-native | ee_dis.py addiu v1,0x17; syscall; pcsx2 bios[0x17]=_DisableDmac; kernel.cpp case 0x17 | ok |
| 8 asm src | libstream/.../func_005861D0.c | 2 stmts (mmi_alu), still present, compile-failed | source lines 7-8 `daddu %0,$28,$0`; build copy unchanged; in triage.json | ok (the $gp swap is not hardware, category label is coarse) |
| 9 caller | 005901A0 | calls 5ADCC0/5ADCE0/5B19B0 | ee_dis.py jal 5ADCE0 (68), 5B19B0, 5ADCC0 (66) | ok |
| 10 cop2 | 0049F658 | 30 cop2 insns | ee_dis.py: 54 matching vector lines | ok |
| 11 cpu-ctl | 00578828 | mfc0 $12 + sync | ee_dis.py 00578850 sync.p, 00578854 mfc0 Status | ok |
| 12 lit src | network/.../func_00539718.cpp | 0x10000000.. deref ee_io | source lines 8-14 `*(volatile int *)0x10000000/0x10000800/0x10001000/0x10001800` | ok |
| 13 reg-win | 0057FD08 | 12001000 | ee_dis.py 0057FD7C lui 0x1200, ori 0x1000, sd/ld 0($v1) = GS_CSR (ps2_hw.h PS2_GS_CSR) | ok |
| 14 sdk | 005AD9F0 | syscall 21 _DisableIntc | ee_dis.py addiu v1,0x15; syscall | ok |
| 15 asm src | libstream/.../func_00555268.cpp | 1 irq stmt, port_remaining 0 | decomp line 14 `__asm__ volatile("ei")`; build copy has no asm | ok |
| 16 caller | 00587330 | calls SDK 0058B200 | ee_dis.py 0058735C jal 58B200 | ok |
| 17 cop2 | 004960E0 | 60 cop2, scratchpad, compiled-as-is | ee_dis.py 67 matching vector lines (broader grep), lui 0x7000 at 00496240 | ok |
| 18 cpu-ctl | 004AB668 | GS reg 12001000, spr, sync, ei | ee_dis.py 004AB668 lui 0x1200, 004AB67C lui 0x7000, 004AB6BC sync, 004AB6C0 ei | ok |
| 19 lit src | libstream/.../func_00563258.cpp | 0x10002000 deref, override | source line 8 `*(volatile u32 *)0x10002000 = ...`; override/libstream/unit_005547E8/func_00563258.cpp exists | ok |
| 20 reg-win | 005504C8 | IPU_CTRL, D3/D4 regs, override | decomp source lines 106-140 write 0x1000B010..0x1000B430, 0x1000F520/590, 0x10002010; ee_dis.py lui 0x1000 x6 | ok |
| 21 sdk | 00581B60 | name sceCdReadIOPm, cdvd | decomp source line 21 `/* sceCdReadIOPm */` | ok |
| 22 asm src | race/unit_003CCAE0/func_003CE288.cpp | 1 fpu stmt, port_remaining 0 | decomp line 20 `max.s`; build copy has 0 | ok |
| 23 caller | 005813F8 | calls 5ADCC0/5B0F78/5B19B0 | ee_dis.py jal 5B0F78, 5B19B0, 5ADCC0 (66) | ok |
| 24 cop2 | 0049F038 | runtime-native rt_model_render | nm_cache: rt_model_render.o defines _func_0049F038; asm_functions note 20 asm statements | ok |
| 25 cpu-ctl | 005AE3A0 | mfc0 Status, 3 ei/di, SDK band | ee_dis.py 005AE3B4 mfc0 Status, 005AE3C8 di, 005AE418/430 ei | ok |

First-run findings that were fixed in the tool before this check: the SDK band started at the crt0 entry (0x100008) because crt0 executes `syscall`; `sce*` identifiers in game sources were SDK *type* names (sceMcIconSys, sceIoDirent, sceGsMiptbp1) not functions; the attempt-log hint parser attached a callee name to the caller; `sceCdCLOCK` is a constant; `kernel_handled` was empty because the case-label scan was cut at the first nested `default:`. Automated rabbitizer re-checks (the decoder `tools/ee_dis.py` uses): `--verify 80 3` 80/80, `--verify 100 1` 99/100, `--verify 100 2` 98/100 (the two misses were a verifier that ignored `sync`, fixed), `--verify 150 5` 150/150.

Known weak points (UNVERIFIED as a class): SDK wrappers with no name, syscall or direct-hardware evidence are not detected; the `family` of an address in a gap between cited registers is the nearest cited register below it; calls through `jalr`/vtables are not seen; 'reached on the race path' exists only for stubs/syscalls the run log printed.
<!-- END SPOTCHECK -->

## Reproduce

```
py -3 tools/check_hw_isolation.py            # writes docs/audit/hw_isolation.md and .json
py -3 tools/check_hw_isolation.py --spot 25 7   # 25 random entries with raw evidence for hand checks
py -3 tools/check_hw_isolation.py --verify 40 1 # automatic re-check against rabbitizer
```

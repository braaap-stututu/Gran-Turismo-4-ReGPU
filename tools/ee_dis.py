#!/usr/bin/env python3
"""Disassemble PS2 (R5900) code from build/core/ram.bin (tools/core_dump.py) with rabbitizer
(pip install rabbitizer). Calls are annotated with what the native build has for the target
(a source, a stub, a syscall).
Usage: py -3 tools/ee_dis.py ADDR [END|+BYTES]   (default: to the first `jr ra` and its delay slot)"""
import struct, sys
from pathlib import Path
import rabbitizer

ROOT = Path(__file__).resolve().parent.parent
ram = (ROOT / "build" / "core" / "ram.bin").read_bytes()
syscalls = {}
p = ROOT / "build" / "core" / "syscalls.txt"
if p.exists():
    for line in p.read_text().splitlines():
        a, n = line.split()[:2]
        syscalls[int(a, 16)] = n
stubs = set()
p = ROOT / "build" / "game" / "gen" / "stubs.c"
if p.exists():
    import re
    stubs = {int(m, 16) for m in re.findall(r"gt4_unimplemented\(0x([0-9A-F]{8})u", p.read_text())}

start = int(sys.argv[1], 16)
if len(sys.argv) > 2:
    a = sys.argv[2]
    end = start + int(a[1:], 16) if a.startswith("+") else int(a, 16)
else:
    end = start
    while end < start + 0x8000:
        w = struct.unpack_from("<I", ram, end)[0]
        end += 4
        if w == 0x03E00008:
            end += 4
            break
for addr in range(start, end, 4):
    w = struct.unpack_from("<I", ram, addr)[0]
    ins = rabbitizer.Instruction(w, vram=addr, category=rabbitizer.InstrCategory.R5900)
    text = ins.disassemble()
    note = ""
    if ins.isJumpWithAddress():
        t = ins.getInstrIndexAsVram()
        note = f"   ; syscall {syscalls[t]}" if t in syscalls else "   ; STUB" if t in stubs else ""
    print(f"{addr:08X}: {text}{note}")

"""Shared helpers for the Spec II tools: image loading, disassembly."""
import struct, os
import rabbitizer

SPECII = os.environ.get("GT4_SPECII_DIR", "D:/GT4_specii")
ELF = SPECII + "/specii/SCUS_974.36"
BUILD = os.environ.get("GT4_SPECII_BUILD", "D:/GT4/build/specii")
CODE_LO, CODE_HI = 0x100000, 0x65FBBC     # game code
HOOK_LO, HOOK_HI = 0x68A480, 0x68D14C     # hook module code
DATA_LO, DATA_HI = 0x65FC00, 0x7341FC
BSS_HI = 0x8D0FAC
GP = 0x73C1F0
MEMSZ = 32 * 1024 * 1024


def load_elf(path=ELF):
    d = open(path, "rb").read()
    entry, = struct.unpack_from("<I", d, 24)
    phoff, = struct.unpack_from("<I", d, 28)
    phent, phnum = struct.unpack_from("<HH", d, 42)
    ram = bytearray(MEMSZ)
    segs = []
    for i in range(phnum):
        t, off, va, pa, fsz, msz, fl, al = struct.unpack_from("<8I", d, phoff + i * phent)
        if t == 1:
            ram[va:va + msz] = bytes(msz)           # zero bss, later segment wins
            ram[va:va + fsz] = d[off:off + fsz]
            segs.append((va, fsz, msz, fl))
    return ram, entry, segs


def ins(w, a):
    return rabbitizer.Instruction(w, vram=a, category=rabbitizer.InstrCategory.R5900)


def dis1(w, a):
    return ins(w, a).disassemble()

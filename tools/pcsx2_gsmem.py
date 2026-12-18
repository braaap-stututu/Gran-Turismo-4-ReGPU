#!/usr/bin/env python3
"""GS local memory from a PCSX2 save state (tools/pcsx2_drive.py --state), for comparing a render
target with the port's (GT4_SHOT_FBP=<fbp> captures the port's target as frame_<t>.png).

    py -3 -P tools/pcsx2_gsmem.py STATE.p2s BP BW W H out.png [--alpha]    (-P: no script here shadows the stdlib, tools/dis.py once did)
    py -3 -P tools/pcsx2_gsmem.py STATE.p2s 6720 10 640 448 scene.png   # GT4's race scene, before its colour curve

BP is the base in 64-word blocks (GT4_PRIMLOG's "fbp"), BW the buffer width in 64-pixel units.
PSMCT32/PSMCT24 only (24: the alpha byte is left out). Use the software renderer (PCSX2.ini
Renderer = 13): the hardware renderer keeps targets on the GPU. GS.bin holds the 4 MB of GS
memory 429 bytes in (PCSX2 savestate version 36); --find-offset checks it against the state's
screenshot when a later version moves it.

The port's targets hold two rows per GS line (ScaleY): compare its capture's even rows.
"""
import sys
import zipfile

import numpy as np
from PIL import Image

OFFSET = 429
BLOCK32 = [[0, 1, 4, 5, 16, 17, 20, 21], [2, 3, 6, 7, 18, 19, 22, 23], [8, 9, 12, 13, 24, 25, 28, 29], [10, 11, 14, 15, 26, 27, 30, 31]]
COLUMN32 = [[0, 1, 4, 5, 8, 9, 12, 13], [2, 3, 6, 7, 10, 11, 14, 15], [16, 17, 20, 21, 24, 25, 28, 29], [18, 19, 22, 23, 26, 27, 30, 31],
            [32, 33, 36, 37, 40, 41, 44, 45], [34, 35, 38, 39, 42, 43, 46, 47], [48, 49, 52, 53, 56, 57, 60, 61], [50, 51, 54, 55, 58, 59, 62, 63]]


def gs_memory(state, offset=OFFSET):
    """the GS's 4 MB as 32-bit words"""
    g = zipfile.ZipFile(state).read('GS.bin')
    return np.frombuffer(g[offset:offset + 4 * 1024 * 1024], dtype=np.uint32)


def read32(mem, bp, bw, w, h):
    """a PSMCT32 rectangle (src/hal/gs_mem.h Addr32) as an h x w array of words"""
    y, x = np.mgrid[0:h, 0:w]
    page = (y // 32) * max(bw, 1) + x // 64
    block = np.array(BLOCK32)[(y // 8) & 3, (x // 8) & 7]
    column = np.array(COLUMN32)[y & 7, x & 7]
    return mem[(bp * 64 + page * 2048 + block * 64 + column) & 0xFFFFF]


def rgb(words):
    return np.stack([words & 255, (words >> 8) & 255, (words >> 16) & 255], -1).astype(np.uint8)


def main():
    if '--find-offset' in sys.argv:
        state = sys.argv[1]
        shot = np.asarray(Image.open(zipfile.ZipFile(state).open('Screenshot.png')).convert('L').resize((640, 224)), dtype=float)
        g = zipfile.ZipFile(state).read('GS.bin')
        best = []
        for off in range(0, len(g) - 4 * 1024 * 1024 + 1):
            m = np.frombuffer(g[off:off + 4 * 1024 * 1024], dtype=np.uint32)
            for bp in (0, 4480):  # GT4's field buffers
                v = rgb(read32(m, bp, 10, 640, 224)).astype(float).mean(-1)
                best.append((np.corrcoef(v.ravel(), shot.ravel())[0, 1], off, bp))
        print(sorted(best, reverse=True)[:5])
        return
    state, bp, bw, w, h, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5]), sys.argv[6]
    words = read32(gs_memory(state), bp, bw, w, h)
    if '--alpha' in sys.argv:
        Image.fromarray((words >> 24).astype(np.uint8)).save(out)
    else:
        Image.fromarray(rgb(words)).save(out)
    print(f'{out}: mean RGB {rgb(words).reshape(-1, 3).mean(0).round(2).tolist()}, alpha values {np.unique(words >> 24)[:8].tolist()}')


if __name__ == '__main__':
    main()

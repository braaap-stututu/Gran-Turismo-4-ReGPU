#!/usr/bin/env python3
"""GS local memory from a PCSX2 save state (tools/pcsx2_drive.py --state), for comparing a render
target with the port's (GT4_SHOT_FBP=<fbp> captures the port's target as frame_<t>.png).

    py -3 -P tools/pcsx2_gsmem.py STATE.p2s BP BW W H out.png [--alpha]    (-P: no script here shadows the stdlib, tools/dis.py once did)
    py -3 -P tools/pcsx2_gsmem.py STATE.p2s 6720 10 640 448 scene.png   # GT4's race scene, before its colour curve

BP is the base in 64-word blocks (GT4_PRIMLOG's "fbp"), BW the buffer width in 64-pixel units.
Use --depth24 with the Z buffer base and a .npy output for raw PSMZ24 samples.
Otherwise export PSMCT32/PSMCT24 colour or --alpha. Use the software renderer (PCSX2.ini
Renderer = 13): the hardware renderer keeps targets on the GPU. GS.bin holds the 4 MB of GS
memory 429 bytes in (PCSX2 savestate version 36); --find-offset checks it against the state's
screenshot when a later version moves it. Pass --offset BYTES to override the layout.

The port's targets hold two rows per GS line (ScaleY): compare its capture's even rows.
"""
import argparse
import sys
import zipfile

import numpy as np
from PIL import Image

OFFSET = 429
BLOCK32 = [[0, 1, 4, 5, 16, 17, 20, 21], [2, 3, 6, 7, 18, 19, 22, 23], [8, 9, 12, 13, 24, 25, 28, 29], [10, 11, 14, 15, 26, 27, 30, 31]]
COLUMN32 = [[0, 1, 4, 5, 8, 9, 12, 13], [2, 3, 6, 7, 10, 11, 14, 15], [16, 17, 20, 21, 24, 25, 28, 29], [18, 19, 22, 23, 26, 27, 30, 31],
            [32, 33, 36, 37, 40, 41, 44, 45], [34, 35, 38, 39, 42, 43, 46, 47], [48, 49, 52, 53, 56, 57, 60, 61], [50, 51, 54, 55, 58, 59, 62, 63]]


def gs_memory(state, offset=None):
    """The GS's 4 MiB as 32-bit words."""
    with zipfile.ZipFile(state) as z:
        g = z.read('GS.bin')
        if offset is None:
            offset = OFFSET
            # Verified with a 2x2 PSMCT32 upload on this build. The GS
            # serialization version alone does not identify a PCSX2 release.
            if 'PCSX2 Savestate Version.id' in z.namelist():
                version = z.read('PCSX2 Savestate Version.id')[4:].split(b'\0', 1)[0]
                if version == b'v2.7.191' and g[:4] == b'\x09\0\0\0' and len(g) == 4194813:
                    offset = 425
    if offset < 0 or offset + (4 << 20) > len(g):
        raise ValueError(f'GS.bin does not contain 4 MiB at offset {offset}')
    return np.frombuffer(g, dtype='<u4', count=1 << 20, offset=offset)


def read32(mem, bp, bw, w, h, *, depth=False):
    """A PSMCT32 or PSMZ24 rectangle as an h x w array of words."""
    y, x = np.mgrid[0:h, 0:w]
    page = (y // 32) * max(bw, 1) + x // 64
    block = np.array(BLOCK32)[(y // 8) & 3, (x // 8) & 7]
    if depth:
        block ^= 24  # PSMZ24 flips the two high block bits within a page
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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('state')
    for arg in ('bp', 'bw', 'width', 'height'):
        parser.add_argument(arg, type=int)
    parser.add_argument('out')
    parser.add_argument('--offset', type=int)
    group = parser.add_mutually_exclusive_group()
    group.add_argument('--alpha', action='store_true')
    group.add_argument('--depth24', action='store_true')
    args = parser.parse_args()
    out = args.out
    words = read32(gs_memory(args.state, args.offset), args.bp, args.bw, args.width, args.height, depth=args.depth24)
    if args.depth24:
        if not out.endswith('.npy'):
            parser.error('--depth24 requires a .npy output')
        np.save(out, words & 0xFFFFFF)
        return
    if args.alpha:
        Image.fromarray((words >> 24).astype(np.uint8)).save(out)
    else:
        Image.fromarray(rgb(words)).save(out)
    print(f'{out}: mean RGB {rgb(words).reshape(-1, 3).mean(0).round(2).tolist()}, alpha values {np.unique(words >> 24)[:8].tolist()}')


if __name__ == '__main__':
    main()

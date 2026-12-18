#!/usr/bin/env python3
"""Exports GT4's save icon model for the launcher, which draws it turning with WebGL (wwwroot/app.js, Mark).

  ps2icon_export.py <icon.ico> <out.js>

Writes a script that sets window.GT4_ICON = {pos, nrm, uv, tex}: per vertex triangle lists (first shape only,
PS2 icon space, y down) and the 128x128 texture as a PNG data URL. A script rather than JSON so the page
loads it with a plain <script> tag. Needs numpy and Pillow.
"""
import base64
import importlib.util
import io
import json
import os
import sys

import numpy as np
from PIL import Image

# loaded by path: tools/ on sys.path once let tools/dis.py shadow the standard library's dis
_spec = importlib.util.spec_from_file_location('ps2icon_render', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'ps2icon_render.py'))
_mod = importlib.util.module_from_spec(_spec); _spec.loader.exec_module(_mod)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    verts, tex = _mod.parse(open(src, 'rb').read())
    if any(v[3][:3] != (255, 255, 255) for v in verts):
        raise SystemExit('vertex colours are not plain white: the launcher shader ignores them')
    png = io.BytesIO()
    Image.fromarray(tex.astype(np.uint8)).save(png, 'PNG', optimize=True)
    r = lambda xs: [round(x, 4) for x in xs]
    model = {
        'pos': [c for v in verts for c in r(v[0])],
        'nrm': [c for v in verts for c in r(v[1])],
        'uv': [c for v in verts for c in r(v[2])],
        'tex': 'data:image/png;base64,' + base64.b64encode(png.getvalue()).decode(),
    }
    with open(dst, 'w', newline='\n') as f:
        f.write('// GT4\'s save icon model, from tools/ps2icon_export.py. Drawn by Mark in app.js.\n')
        f.write('window.GT4_ICON = ' + json.dumps(model, separators=(',', ':')) + ';\n')
    print('wrote', dst, len(verts), 'vertices', os.path.getsize(dst), 'bytes')


if __name__ == '__main__':
    main()

"""Small GS fixtures. No save states or game assets required."""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
from zipfile import ZipFile

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import pcsx2_gsmem as gs


class TestGS(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.state = self.root / "sample.p2s"
        blob = bytearray((4 << 20) + 509)
        blob[0] = 9
        blob[425:433] = bytes(range(1, 9))
        # PSMZ24 at page 1, top-left pixel, sharing the high byte with other data.
        z = 425 + 8192 + 24 * 256
        blob[z:z + 4] = bytes.fromhex("563412ff")
        with ZipFile(self.state, "w") as archive:
            archive.writestr("GS.bin", blob)
            archive.writestr("PCSX2 Savestate Version.id", b"\0" * 4 + b"v2.7.191\0")

    def test_offsets(self):
        self.assertEqual(gs.gs_memory(self.state)[0], 0x04030201)
        self.assertEqual(gs.gs_memory(self.state, 429)[0], 0x08070605)
        for offset in (-1, 510):
            with self.assertRaises(ValueError):
                gs.gs_memory(self.state, offset)
        with ZipFile(self.state, "w") as archive:
            archive.writestr("GS.bin", bytes(429) + b"\x01" + bytes((4 << 20) - 1))
        self.assertEqual(gs.gs_memory(self.state)[0], 1)

    def test_export(self):
        def export(bp, name, *flags):
            out = self.root / name
            argv = ["pcsx2_gsmem", str(self.state), str(bp), "1", "1", "1", str(out), *flags]
            with patch.object(sys, "argv", argv):
                gs.main()
            return out

        with Image.open(export(0, "colour.png")) as im:
            self.assertEqual(im.getpixel((0, 0)), (1, 2, 3))
        with Image.open(export(0, "alpha.png", "--offset", "429", "--alpha")) as im:
            self.assertEqual(im.getpixel((0, 0)), 8)
        depth = np.load(export(32, "z.npy", "--depth24"))
        self.assertEqual(depth.tolist(), [[0x123456]])


if __name__ == "__main__":
    unittest.main()

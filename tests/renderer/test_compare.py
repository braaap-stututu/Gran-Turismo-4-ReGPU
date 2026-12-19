import sys
import tempfile
import unittest
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from render_compare import compare


class TestImages(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        base = Path(tmp.name)
        self.a, self.b, self.out = base / "a", base / "b", base / "diff"
        for folder in (self.a, self.b):
            folder.mkdir()
            Image.new("RGB", (4, 4)).save(folder / "001.png")

    def test_exact_and_thresholds(self):
        self.assertTrue(compare(self.a, self.b, self.out)[0]["passed"])
        changed = Image.new("RGB", (4, 4))
        changed.putpixel((0, 1), (0, 20, 1))
        changed.save(self.b / "001.png")
        result = compare(self.a, self.b, self.out)[0]
        self.assertFalse(result["passed"])
        self.assertEqual(result["maximum"], 20)
        self.assertEqual(result["changed"], 1 / 16)
        self.assertTrue(compare(self.a, self.b, self.out, fraction=1 / 16)[0]["passed"])
        self.assertTrue(compare(self.a, self.b, self.out, tolerance=20)[0]["passed"])
        with Image.open(self.out / "x8_001.png") as diff:
            self.assertEqual(diff.getpixel((0, 1)), (0, 160, 8))

    def test_no_resizing_or_phase_selection(self):
        taller = Image.new("RGB", (4, 8))
        taller.putpixel((0, 1), (1, 0, 0))
        taller.save(self.b / "001.png")
        with self.assertRaises(ValueError):
            compare(self.a, self.b, self.out)
        self.assertTrue(compare(self.a, self.b, self.out, field=0)[0]["passed"])
        self.assertFalse(compare(self.a, self.b, self.out, field=1)[0]["passed"])

    def test_missing_frame_or_unsafe_output(self):
        with self.assertRaises(ValueError):
            compare(self.a, self.b, self.a)
        (self.b / "001.png").rename(self.b / "002.png")
        with self.assertRaises(ValueError):
            compare(self.a, self.b, self.out)


if __name__ == "__main__":
    unittest.main()

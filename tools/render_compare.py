"""Compare two PNGs or matching directories of step-indexed PNGs. Requires numpy and Pillow."""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image


def pairs(reference, candidate):
    if reference.is_file() and candidate.is_file():
        return [(reference, candidate)]
    if not reference.is_dir() or not candidate.is_dir():
        raise ValueError("expected two files or two directories")
    names = {p.name for p in reference.glob("*.png")}
    other = {p.name for p in candidate.glob("*.png")}
    if not names or names != other:
        raise ValueError(f"empty or mismatched capture sets {sorted(names ^ other)}")
    return [(reference / n, candidate / n) for n in sorted(names)]


def compare(reference, candidate, out, *, tolerance=0, fraction=0, field=None):
    if not (0 <= tolerance <= 255 and 0 <= fraction <= 1):
        raise ValueError("expected a channel tolerance of 0..255 and a fraction of 0..1")
    files = pairs(reference, candidate)
    if out.resolve() in (reference.resolve(), candidate.resolve(), files[0][0].parent.resolve(),
                         files[0][1].parent.resolve()):
        raise ValueError("put the difference images in a separate directory")
    out.mkdir(parents=True, exist_ok=True)
    stats = []
    for src, dst in files:
        with Image.open(src) as a, Image.open(dst) as b:
            x = np.asarray(a.convert("RGB"), dtype=np.int16)
            y = np.asarray(b.convert("RGB"), dtype=np.int16)
        if field is not None:
            y = y[field::2]
        if x.shape != y.shape:
            raise ValueError(f"{src.name} incompatible sizes {x.shape} and {y.shape}")
        diff = np.abs(x - y)
        peak = diff.max(axis=2)
        failed = (peak > tolerance).mean()
        Image.fromarray(diff.astype(np.uint8)).save(out / src.name)
        Image.fromarray(np.minimum(255, diff * 8).astype(np.uint8)).save(out / ("x8_" + src.name))
        stats.append(dict(frame=src.name, maximum=int(peak.max()), mean=float(diff.mean()),
                          changed=float((peak > 0).mean()), over=float(failed), passed=bool(failed <= fraction)))
    (out / "metrics.json").write_text(json.dumps(stats, indent=2) + "\n")
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--tolerance", type=int, default=0, help="maximum error per RGB channel")
    parser.add_argument("--fraction", type=float, default=0, help="allowed pixel fraction above tolerance per frame")
    parser.add_argument("--field", type=int, choices=[0, 1], help="use even or odd candidate rows for GS comparisons")
    try:
        stats = compare(**vars(parser.parse_args()))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print(json.dumps(stats, indent=2))
    return int(any(not row["passed"] for row in stats))


if __name__ == "__main__":
    raise SystemExit(main())

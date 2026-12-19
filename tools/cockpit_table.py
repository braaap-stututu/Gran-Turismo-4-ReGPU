"""The cockpit view's table of cars (src/game/include/cockpit_cars.inl) from one test run of every car.

    py -3 tools/cockpit_table.py eyes <folder>    the eye's height, from a picture of each car's cockpit
    py -3 tools/cockpit_table.py glass <folder>   the windscreens, from each run's log (GT4_GLASS_LOG=1)

<folder> has <car>_k.jpg, the cockpit on a straight (16:9, GT4_MOUNT=21, cockpit_dash = false), and <car>.txt, its gt4.log
(GT4_COCKPIT_LOG=1). Heights already in the table are kept and corrected.
"""
import glob
import os
import re
import sys

TABLE = os.path.join(os.path.dirname(__file__), "..", "src", "game", "include", "cockpit_cars.inl")
SEAT = re.compile(r"cockpit: seat \S+ (\S+) (\S+) wheel \S+ (\S+) (\S+) ")
GLASS = re.compile(r"windscreen (\S+) m ahead at eye level, (\S+) m at its foot")
ROW = re.compile(r"COCKPIT_CAR\((.*)\)")


def load():
    text = open(TABLE, encoding="utf8").read()
    rows = {}
    for m in ROW.finditer(text):
        v = [float(x.strip().rstrip("f")) for x in m[1].split(",")]
        rows[tuple(v[:4])] = v[4:]
    return text[: text.index("COCKPIT_CAR(")], rows


def save(head, rows):
    num = lambda v, d: f"{v:.{d}f}f"
    with open(TABLE, "w", encoding="utf8", newline="\n") as f:
        f.write(head)
        for key, v in sorted(rows.items()):
            f.write("COCKPIT_CAR(" + ", ".join([num(k, 3) for k in key] + [num(x, 2) for x in v]) + ")\n")


def key_of(log):
    m = SEAT.search(log)
    return tuple(float(x) for x in m.groups()) if m else None


def opening(path):
    """Points (of 360) of view over and under the horizon, straight ahead."""
    import numpy as np
    from PIL import Image

    black = np.asarray(Image.open(path).convert("RGB").resize((640, 360)), float).max(2) < 22
    up, down = [], []
    for x in range(240, 401, 8):
        c = black[:, x]
        up.append(next((180 - i for i in range(180, 60, -1) if c[max(i - 3, 0) : i + 1].all()), 120))
        down.append(next((i - 180 for i in range(180, 330) if c[i : i + 4].all()), 150))
    return float(np.median(up)), float(np.median(down))


def height(up, down):
    """How much higher the eye would see the road best, in cm. The roof's edge is about 0.45 m ahead, the dashboard's 0.75."""
    best = min((max(0, 46 - (up - 5.4 * h)) ** 2 + 2 * max(0, 32 - (down + 3.2 * h)) ** 2 + 2 * abs(h), abs(h), h) for h in range(-9, 13))
    return best[2] if abs(best[2]) >= 2 else 0


def main():
    what, folder = sys.argv[1:]
    head, rows = load()
    seen = {}
    for log in glob.glob(os.path.join(folder, "*.txt")):
        car, text = os.path.basename(log)[:-4], open(log, encoding="utf8", errors="replace").read()
        key = key_of(text)
        if not key:
            continue
        if what == "eyes":
            picture = os.path.join(folder, car + "_k.jpg")
            if os.path.exists(picture):
                up, down = opening(picture)
                h = height(up, down)
                seen.setdefault(key, []).append((h, car, up, down))
        else:
            m = GLASS.search(text)
            seen.setdefault(key, []).append((float(m[1]), float(m[2])) if m else (-1.0, 0.0))
    for key, all_ in seen.items():
        row = rows.setdefault(key, [0.0, -1.0, 0.0])
        all_.sort()
        mid = all_[len(all_) // 2]
        if what == "eyes":
            if mid[0]:
                print(f"{mid[1]:32} over {mid[2]:4.0f} under {mid[3]:4.0f}: {mid[0]:+d} cm" + (f" ({len(all_)} cars, {all_[0][0]:+d} .. {all_[-1][0]:+d})" if len(all_) > 1 else ""))
            row[0] = round(row[0] + mid[0] / 100, 2)
        else:
            row[1], row[2] = mid
    rows = {k: v for k, v in rows.items() if v[0] or v[1] >= 0}
    save(head, rows)
    print(f"{len(seen)} kinds of seat, {sum(v[0] != 0 for v in rows.values())} eyes moved, {sum(v[1] > 0 for v in rows.values())} windscreens")


main()

"""Live controller test. Uses isolated GT4Instance saves and a locally supplied game."""
import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from gt4_auto import GT4Instance


def drive(args, profile, rx):
    # Hold the simulation rate constant so the positive control changes only
    # the camera input within each pair of runs.
    with GT4Instance.launch(exe=args.exe, disc=args.disc, clock_seed=42, profile=profile,
                            autodrive=True, direct_race={"course": "tsukuba", "skip_countdown": True},
                            extra_env={"GT4_PHYS_DIV": "1"}) as game:
        game.wait_for_race()
        n = game.pause()["race_step"]
        if n >= 120 or game.step(120 - n)["race_step"] != 120:
            raise RuntimeError("missed the input start at step 120")
        game.set_input(rx=rx, ry=0.0, replace=True, frames=100)
        if game.step(60)["race_step"] != 180:
            raise RuntimeError("missed the camera sample at step 180")
        camera = game.get_camera()
        if not camera["has_view"]:
            raise RuntimeError("no race camera")
        return camera["view"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--disc", type=Path)
    parser.add_argument("--exe", type=Path)
    args = parser.parse_args()
    for profile in ("original_hd", "original", "enhanced"):
        neutral = drive(args, profile, 0)
        right = drive(args, profile, 1)
        change = max(abs(x - y) for x, y in zip(neutral, right, strict=True))
        if (change < 0.1 if profile == "enhanced" else change != 0):
            raise RuntimeError(f"{profile} unexpected right-stick response, camera delta {change}")
        print(f"{profile} right-stick check passed", flush=True)


if __name__ == "__main__":
    main()

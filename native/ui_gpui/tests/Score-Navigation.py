"""Score the orange navigation marker in a verified Windows Graphics Capture stripe."""
import argparse
import csv
import json
import sys
from pathlib import Path
from typing import NamedTuple


class Frame(NamedTuple):
    time: float
    center: float
    height: float
    groups: int


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def measure(folder, expected_shell):
    result = read_json(folder / "result.json")
    checks = {}

    def check(name, passed, observed):
        checks[name] = {"pass": bool(passed), "observed": observed}

    check("player and probe exited cleanly", not result["error"] and
          result["exit"] == result["captureExit"] == 0,
          [result["error"], result["exit"], result["captureExit"]])
    if expected_shell:
        check("requested shell", result["shell"].lower() == expected_shell.lower(), result["shell"])
    mode = result["mode"]
    scale = result["dpi"] / 96
    centers = {name: (r[1] + r[3] / 2 - .5) / scale for name, r in result["rows"].items()}
    with (folder / "capture.csv").open() as file:
        capture = next(csv.DictReader(file))
    expected_width = {"Wide": 1230, "Rail": 760, "Drawer": 460}[mode]
    check("owned client geometry", all(int(capture[k]) == result[k] for k in ("pid", "hwnd", "dpi", "frequency"))
          and abs(int(capture["width"]) - expected_width * scale) <= .51
          and abs(int(capture["height"]) - 620 * scale) <= .51,
          {k: int(capture[k]) for k in ("pid", "hwnd", "dpi", "width", "height")})
    frames = []
    with (folder / "segments.csv").open() as file:
        for row in csv.DictReader(file):
            lo, hi = int(row["y0"]), int(row["y1"])
            frames.append(Frame(int(row["stamp100ns"]) / 1e7,
                                (lo + hi) / (2 * scale), (hi - lo + 1) / scale, int(row["groups"])))
    events = result["events"]
    targets = [event["target"] for event in events]
    expected = (["Music library", "Navigation", "Video library", "Navigation", "Home", "Navigation"]
                if mode == "Drawer" else ["Music library", "Video library", "Home", "Video library", "Home"])
    check("complete command sequence", targets == expected, targets)
    check("chronological captured frames", frames and all(a.time < b.time for a, b in zip(frames, frames[1:])),
          len(frames))
    if frames and targets == expected:
        times = [event["before"] / result["frequency"] for event in events] + [float("inf")]
        parts = [[f for f in frames if begin <= f.time < end] for begin, end in zip(times, times[1:])]
        baseline = [f for f in frames if f.time < times[0]]

        def at_rest(f, target):
            return f and f.groups == 1 and abs(f.center - centers[target]) <= 1.5 and abs(f.height - 16) <= 2

        first = baseline[-1] if baseline else None
        check("resting Home", at_rest(first, "Home"), first[1:] if first else None)
        if mode == "Drawer":
            for i in (1, 3, 5):
                target = targets[i - 1]
                # The compact drawer closes on selection. Begin at the first ink on reopen.
                first_visible = next((j for j, f in enumerate(parts[i]) if f.groups), len(parts[i]))
                open_frames = parts[i][first_visible:]
                final = open_frames[-1] if open_frames else None
                check("reopened " + target, at_rest(final, target) and all(f.groups == 1 for f in open_frames),
                      {"visibleFrames": len(open_frames), "distinctCenters": len({f.center for f in open_frames}),
                       "end": final[1:] if final else None})
        else:
            samples = [f for part in parts for f in part]
            failures = sum(f.groups != 1 for f in samples)
            check("one continuous marker", samples and not failures, {"frames": len(samples), "splitOrAbsent": failures})
            heights = [f.height for f in samples]
            check("bounded stretch", heights and min(heights) >= 13 and max(heights) <= 29,
                  [min(heights), max(heights)] if heights else None)
            for i in (0, 1, 3, 4):
                final = parts[i][-1] if parts[i] else None
                check(f"settled {i+1} {targets[i]}", at_rest(final, targets[i]), final[1:] if final else None)
            travel = centers["Video library"] - centers["Home"]
            if result["animations"]:
                for i, origin in [(0, "Home"), (1, "Music library"), (4, "Video library")]:
                    low, high = sorted((centers[origin], centers[targets[i]]))
                    intermediate = [f.center for f in parts[i] if low + 3 < f.center < high - 3]
                    distinct = len(set(intermediate))
                    check(f"intermediate positions {i+1}", distinct >= 3,
                          {"frames": len(intermediate), "distinctCenters": distinct})
                jumps = []
                for i, part in enumerate(parts):
                    distance = travel if i >= 2 else travel / 2
                    previous = parts[i - 1][-1:] if i else baseline[-1:]
                    ordered = previous + part
                    for a, b in zip(ordered, ordered[1:]):
                        dt, step = b.time - a.time, abs(b.center - a.center)
                        if 0 < dt <= .075 and step > 1.75 + 8.5 * distance * dt:
                            jumps.append({"event": i + 1, "ms": round(dt * 1000, 2), "stepDip": round(step, 2)})
                check("no sampled discontinuity", not jumps, jumps)
                nearest = min((f.center for f in parts[2] + parts[3]), default=None)
                check("reversal turns between rows", nearest is not None and
                      centers["Home"] + .08 * travel < nearest < centers["Video library"] - .10 * travel, nearest)
            else:
                off = sum(min(abs(f.center - y) for y in centers.values()) > 1.5 for f in samples)
                check("reduced motion goes directly to rows", not off, off)
    return {"shell": result["shell"], "mode": mode, "dpi": result["dpi"], "animations": result["animations"],
            "frames": len(frames), "checks": checks}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--shell-sha256", help="Published SHA-256 of the test shell")
    parser.add_argument("--output", type=Path, help="Defaults to motion.json in the take directory")
    args = parser.parse_args()
    out = measure(args.folder, args.shell_sha256)
    (args.output or args.folder / "motion.json").write_text(json.dumps(out, indent=2) + "\n", encoding="utf-8")
    failures = {key: value["observed"] for key, value in out["checks"].items() if not value["pass"]}
    print(out["mode"], out["frames"], "frames", len(out["checks"]) - len(failures), "checks passed", failures)
    return int(bool(failures))


if __name__ == "__main__":
    sys.exit(main())

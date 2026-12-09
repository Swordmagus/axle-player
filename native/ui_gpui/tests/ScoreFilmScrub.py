"""Summarize held-seek timings from a two-engine real-player run."""
import argparse
import json
import math
from pathlib import Path


def score_engine(result):
    if result["exit"] != 0 or result["error"] or result["issues"]:
        raise ValueError(f"{result['engine']} has a failed interaction")
    rows = result["seeks"]
    out = {"engine": result["engine"]}
    for mode in ("paused", "playing"):
        base = [r for r in rows if r["mode"] == mode]
        reversal = [r for r in rows if r["mode"] == f"{mode}-reversal"]
        continuous = [r for r in rows if r["mode"] == f"{mode}-continuous"]
        release = [r for r in rows if r["mode"] == f"{mode}-release"]
        if list(map(len, (base, reversal, continuous, release))) != [4, 1, 1, 1]:
            raise ValueError(f"Incomplete {mode} measurements")
        held = base + reversal
        for row in held:
            if row["held"] is not True:
                raise ValueError("The pointer was released before the scene match")
            for field in ("firstThumbMs", "firstMatchingMs"):
                value = row[field]
                if type(value) not in (int, float) or not math.isfinite(value) or value < 0:
                    raise ValueError(f"Invalid {field}")
        changed = continuous[0]["changedScenes"]
        delta = release[0]["delta"]
        if type(changed) is not int or changed < 3 or type(delta) not in (int, float) or not math.isfinite(delta):
            raise ValueError("Missing continuous or release evidence")
        out[mode] = {
            "thumb_ms": [r["firstThumbMs"] for r in held],
            "matching_ms": [r["firstMatchingMs"] for r in held],
            "last_reversal_ms": reversal[0]["firstMatchingMs"],
            "observed_scene_changes": changed,
            "post_release_delta_seconds": delta,
        }
    return out


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result", type=Path)
    args = parser.parse_args()
    report = json.loads(args.result.read_text(encoding="utf-8-sig"))
    engines = [score_engine(result) for result in report["results"]]
    if sorted(e["engine"] for e in engines) != ["mpc-native", "vlc"]:
        raise SystemExit("Expected exactly one observation for each engine")
    print(json.dumps({"shell": report["shellSha256"], "engines": engines}, indent=2))

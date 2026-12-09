"""Verify the floating-window evidence for a specified background interval."""
import argparse
import base64
import json
import math
from pathlib import Path


HEADINGS = {"Media", "Playback", "Audio", "Video", "Subtitle", "View"}


def verify_menu_paint(samples, main):
    if len(samples) != 6 or {m["heading"] for m in samples} != HEADINGS:
        raise ValueError("Missing or duplicated painted title menu")
    differences = []
    for sample in samples:
        heading = sample["heading"]
        if (not isinstance(sample["row"], str) or not sample["row"].strip() or
                type(sample["opened"]) is not int or sample["opened"] <= 0 or sample["dismissed"] != main):
            raise ValueError(f"Invalid row or window identity for {heading}")
        bounds = sample["bounds"]
        if len(bounds) != 4 or not all(type(v) is int for v in bounds) or bounds[2] < 12 or bounds[3] < 6:
            raise ValueError(f"Invalid sample bounds for {heading}")
        opened = base64.b64decode(sample["openRgb"], validate=True)
        closed = base64.b64decode(sample["closedRgb"], validate=True)
        if len(opened) != 24 * 14 * 3 or len(closed) != len(opened):
            raise ValueError(f"Incomplete RGB sample for {heading}")
        delta = sum(abs(a - b) for a, b in zip(opened, closed)) / len(opened)
        if delta < 3 or not math.isclose(delta, sample["difference"], rel_tol=0, abs_tol=.001):
            raise ValueError(f"{heading} did not show the recorded change on screen")
        light = [round(.2126 * r + .7152 * g + .0722 * b) for r, g, b in
                 zip(opened[::3], opened[1::3], opened[2::3])]
        span = max(light) - min(light)
        if span < 18 or not math.isclose(span, sample["inkRange"], rel_tol=0, abs_tol=1):
            raise ValueError(f"No measurable row detail inside {heading}")
        differences.append(delta)
    return round(min(differences), 3)


def validate_return(row, expected_engine, seconds, require_cover=False, require_paint=False):
    if row["exit"] != 0 or row["engine"] != expected_engine or row["error"] or row["issues"]:
        raise ValueError("The interaction run failed")
    away = row["away"]
    if (away["requestedSeconds"] != seconds or away["elapsedSeconds"] < seconds or
            away["engine"] != expected_engine or away["state"] != "paused" or
            away["responsive"] is not True or away["samples"] < 1 or
            (require_cover and away["coveredCenter"] <= 0)):
        raise ValueError("The paused background interval was incomplete")
    required = {f"{h} opened and dismissed after the background dwell" for h in HEADINGS}
    required.update((
        "Paused position and drawn Play glyph survived the floating-window background interval",
        "Physical Play changed the painted glyph",
        "Physical Pause restored the painted Play glyph",
        "The elapsed clock visibly changed on both physical skips",
        "Both thumb and decoded movie changed during the held drag after the background dwell",
        "Physical Back returned to the library and navigation responded",
    ))
    missing = required.difference(row["checks"])
    if missing:
        raise ValueError(f"Missing observed interaction: {sorted(missing)}")
    clicked = {c["name"] for c in row["clicks"] if c["ownedClick"] is True and
               c["foreground"] is True and c["maximized"] is False}
    if not (HEADINGS | {"Back", "Play", "Pause", "Skip back 10 seconds", "Skip forward 30 seconds"}) <= clicked:
        raise ValueError("Missing physical foreground click on a floating player control")
    result = {"engine": expected_engine, "requestedSeconds": seconds, "elapsedSeconds": away["elapsedSeconds"],
              "restarts": away["restarts"], "coveredSamples": away["coveredCenter"], "checks": len(row["checks"])}
    if require_paint or "menuPaint" in row:
        result["minimumMenuPixelChange"] = verify_menu_paint(row.get("menuPaint", []), away["hwnd"])
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result", type=Path)
    parser.add_argument("engine", choices=["vlc", "mpc-native"])
    parser.add_argument("--seconds", type=int, default=3600)
    parser.add_argument("--require-cover", action="store_true", help="require a sampled overlap by another process")
    parser.add_argument("--require-painted-menus", action="store_true", help="check actual open and dismissed row pixels")
    args = parser.parse_args()
    report = json.loads(args.result.read_text(encoding="utf-8-sig"))
    matches = [row for row in report["results"] if row["engine"] == args.engine]
    if len(matches) != 1:
        raise SystemExit("Expected one result for the selected engine")
    print(json.dumps(dict(shell=report["shellSha256"], **validate_return(
        matches[0], args.engine, args.seconds, args.require_cover, args.require_painted_menus))))

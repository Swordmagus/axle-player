"""Verify the floating-window evidence for a specified background interval."""
import argparse
import json
from pathlib import Path


def validate_return(row, expected_engine, seconds, require_cover=False):
    if row["exit"] != 0 or row["engine"] != expected_engine or row["error"] or row["issues"]:
        raise ValueError("The interaction run failed")
    away = row["away"]
    if (away["requestedSeconds"] != seconds or away["elapsedSeconds"] < seconds or
            away["engine"] != expected_engine or away["state"] != "paused" or
            away["responsive"] is not True or away["samples"] < 1 or
            (require_cover and away["coveredCenter"] <= 0)):
        raise ValueError("The paused background interval was incomplete")
    headings = {"Media", "Playback", "Audio", "Video", "Subtitle", "View"}
    required = {f"{h} opened and dismissed after the background dwell" for h in headings}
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
    if not (headings | {"Back", "Play", "Pause", "Skip back 10 seconds", "Skip forward 30 seconds"}) <= clicked:
        raise ValueError("Missing physical foreground click on a floating player control")
    return {"engine": expected_engine, "requestedSeconds": seconds, "elapsedSeconds": away["elapsedSeconds"],
            "restarts": away["restarts"], "coveredSamples": away["coveredCenter"], "checks": len(row["checks"])}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("result", type=Path)
    parser.add_argument("engine", choices=["vlc", "mpc-native"])
    parser.add_argument("--seconds", type=int, default=3600)
    parser.add_argument("--require-cover", action="store_true", help="require a sampled overlap by another process")
    args = parser.parse_args()
    report = json.loads(args.result.read_text(encoding="utf-8-sig"))
    matches = [row for row in report["results"] if row["engine"] == args.engine]
    if len(matches) != 1:
        raise SystemExit("Expected one result for the selected engine")
    print(json.dumps(dict(shell=report["shellSha256"], **validate_return(matches[0], args.engine, args.seconds, args.require_cover))))

"""Score first retained title-menu material and the open-heading replacements."""
import argparse
import hashlib
import json
import runpy
from pathlib import Path

import numpy as np


MOTION = Path(__file__).resolve().parents[1] / "Score-MenuMotion.py"
common = runpy.run_path(str(MOTION))
roi = common["roi"]
register = common["glyph_displacement"]
read_csv = common["read_csv"]


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest().upper()


def delta(a, b):
    return np.abs(a - b).max(axis=2)


def matte(ground, end, frame, dy, tone, inset):
    # Select uniform settled body pixels only, then translate them by the
    # independently registered glyph position. Exclude undistinguishable video,
    # rounded outer edges, text, delimiters, hover rows and divider antialiasing.
    h, w = frame.shape[:2]
    start, stop = max(inset, -dy), min(h - inset, h - dy)
    if stop <= start or w <= 2 * inset:
        return 0, 0.0
    src = end[start:stop, inset:-inset]
    dst = frame[start+dy:stop+dy, inset:-inset]
    under = ground[start+dy:stop+dy, inset:-inset]
    visible = (delta(src, tone) <= 2) & (delta(under, tone) > 15)
    valid = int(visible.sum())
    matched = int(((delta(dst, tone) <= 4) & visible).sum())
    return valid, matched / max(valid, 1)


def settled_reference(directory, proof, run, name, rect, same_execution):
    receipt = directory/"result.json"
    source = json.loads(receipt.read_text(encoding="utf-8-sig"))
    for field in ("shellSha256", "bridgeSha256", "fixtureSha256", "frameToolSha256"):
        if not proof.get(field) or source[field] != proof[field]:
            raise ValueError(f"Reference {field} differs")
    for other in source["results"]:
        if same_execution and other["engine"] == run["engine"]:
            continue
        if (other["error"] or other["exit"] != 0 or other["menuClient"] != run["menuClient"]
                or other["menuDpiScale"] != run["menuDpiScale"]):
            continue
        for switch in other.get("titleSwitches", []):
            if switch["case"] != name or switch["popup"] != rect:
                continue
            base = directory/other["engine"]
            marks = {r["label"]:int(r["qpc"]) for r in read_csv(base/"capture-marks.csv")}
            fq = source["qpcFrequency"]
            for row in reversed(read_csv(base/"wgc-frames/frames.csv")):
                stamp = int(row["system100ns"]) * fq // 10_000_000
                elapsed = (stamp-switch["before"]) * 1000/fq
                if (300 <= elapsed and stamp <= marks[name+"-settled"] and int(row["pixels"])
                        and [int(row["contentWidth"]),int(row["contentHeight"])] == run["menuClient"]):
                    archive = base/"wgc-frames"/f"f{row['n']}.xpress"
                    return roi(archive,*run["menuClient"],rect), dict(
                        engine=other["engine"], frame=int(row["n"]), ms=round(elapsed,3),
                        receiptSha256=digest(receipt), frameSha256=digest(archive))
    raise ValueError(f"{name}: no independent matching capture after the full reveal interval")


def observe(directory, run, name, rect, start, stop, frequency, fresh, reference):
    folder = directory/run["engine"]/"wgc-frames"
    w, h = run["menuClient"]
    scale = run["menuDpiScale"]
    frames = read_csv(folder/"frames.csv")
    rows = []
    for frame in frames:
        stamp = int(frame["system100ns"]) * frequency // 10_000_000
        if stamp > stop:
            break
        if (int(frame["contentWidth"]), int(frame["contentHeight"])) != (w, h):
            continue
        rows.append((stamp, frame))
    saved_before = [(s, r) for s, r in rows if s < start and int(r["pixels"])]
    after = [(s, r) for s, r in rows if s >= start]
    saved = [(s, r) for s, r in after if int(r["pixels"])]
    if not saved_before or len(saved) < (1 if reference else 2):
        raise ValueError(f"{name}: missing before/after window frames")

    def sample(row):
        return roi(folder/f"f{row['n']}.xpress", w, h, rect)

    def ms(stamp):
        return round((stamp - start) * 1000 / frequency, 3)

    previous_stamp, previous_row = saved_before[-1]
    before = sample(previous_row)
    end = reference[0] if reference else sample(saved[-1][1])
    inset = max(2, round(8 * scale))
    interior = end[inset:-inset, inset:-inset]
    tone = np.median(interior.reshape(-1, 3), axis=0)
    plateau = float((delta(interior, tone) <= 2).mean())
    cutoff = max(140, 0.78 * np.percentile(end.min(axis=2), 99.75))
    ink = end.min(axis=2) >= cutoff
    distinct = delta(end, before) > 18
    if min(float(ink.sum()), float(distinct.sum())) < 100 * scale**2:
        raise ValueError(f"{name}: no distinguishable previous/target template")
    results = []
    for stamp, row in saved:
        current = sample(row)
        old = float((delta(current, before)[distinct] <= 4).mean())
        same = float((delta(current, end)[distinct] <= 4).mean())
        evidence = dict(frame=int(row["n"]), ms=ms(stamp), oldMatch=round(old, 4),
                        settledMatch=round(same, 4))
        if old >= .985:
            evidence["state"] = "previous"
        else:
            dy, quality = register(ink, current.min(axis=2) >= cutoff, scale)
            evidence["glyphDice"] = round(float(quality), 4)
            if quality < .72:
                evidence["state"] = "unregistered-change"
            else:
                count, coverage = matte(before, end, current, dy, tone, inset)
                evidence.update(state="target", inkOffsetPx=int(dy), matteProbes=count,
                                matteMatch=round(coverage, 5))
        results.append(evidence)
    visible = [r for r in results if r["state"] == "target"]
    first = visible[0] if visible else None
    checks = dict(visible=bool(first),
                  distinctMatte=plateau >= .50,
                  completeChanges=all(r["state"] != "unregistered-change" for r in results),
                  noOldSceneAfterTarget=not first or not any(
                      r["state"] == "previous" and r["frame"] > first["frame"] for r in results),
                  materialFollowsInk=bool(visible) and all(
                      r["matteProbes"] >= 160 * scale**2 and r["matteMatch"] >= .94
                      for r in visible))
    if not fresh:
        # A real 233-ms replay starts around 96 DIP and still has 15 DIP left
        # after 117 ms. A later sample alone cannot exclude that failure.
        checks["earlyObservation"] = bool(first) and first["ms"] <= 85
        checks["alreadyPlaced"] = bool(visible) and all(
            abs(r["inkOffsetPx"]) <= max(1, round(scale)) for r in visible)
    if reference:
        checks["independentSettledShapeAndInk"] = bool(visible) and all(
            r["glyphDice"] >= .88 and r["settledMatch"] >= .94 for r in visible)
    storage = read_csv(folder/"storage.csv")[-1]
    checks["captureStorage"] = storage["limitReached"] == "0" and storage["ioFailed"] == "0"
    gaps = np.diff([previous_stamp, *[s for s, _ in saved]]) * 1000/frequency
    return dict(case=name, popupClientPhysicalXYWH=rect, checks=checks,
                passed=all(checks.values()), firstTargetMs=first["ms"] if first else None,
                initialSampleGapMs=round(float(gaps[0]), 3),
                maximumSavedFrameGapMs=round(float(max(gaps)), 3),
                acquired=len(after), archived=len(saved), settledBodyBgr8=tone.tolist(),
                settledUniformInteriorFraction=round(plateau, 4),
                precedingFrame=int(previous_row["n"]),
                independentSettledReference=reference[1] if reference else None, samples=results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--fresh-only", action="store_true",
                        help="Evaluate a legacy receipt that has no sibling-switch input marks.")
    parser.add_argument("--settled-reference", type=Path,
                        help="Use a separate exact-build capture at least 300 ms after each sibling input.")
    parser.add_argument("--output", type=Path,
                        help="Defaults to title-optics.json in the capture directory.")
    args = parser.parse_args()
    directory = args.capture
    same_execution = args.settled_reference and args.settled_reference.resolve() == directory.resolve()
    receipt = directory/"result.json"
    proof = json.loads(receipt.read_text(encoding="utf-8-sig"))
    if not proof.get("menus") or not proof.get("frameToolSha256"):
        raise ValueError("A completed exact-build -Menus WGC receipt is required")
    output = dict(shellSha256=proof["shellSha256"], driverSha256=proof["testSha256"],
                  samplerSha256=proof["frameToolSha256"], receiptSha256=digest(receipt),
                  scoreSha256=digest(Path(__file__)), motionLibrarySha256=digest(MOTION),
                  colorMeasurement="BGR8 of the composed HWND from WGC", runs=[])
    for run in proof["results"]:
        if run["error"] or run["exit"] != 0:
            raise ValueError(f"{run['engine']}: incomplete UI workflow")
        base = directory/run["engine"]
        marks = {r["label"]:int(r["qpc"]) for r in read_csv(base/"capture-marks.csv")}
        cases = [("view-fresh", run["viewPopup"], marks["view-open"], marks["view-settled"], True)]
        if not args.fresh_only:
            switches = run.get("titleSwitches", [])
            if [s["case"] for s in switches] != ["audio-hover", "playback-hover", "audio-key"]:
                raise ValueError("Missing one or more owned sibling-switch inputs")
            for s in switches:
                if not marks[s["case"]+"-before"] <= s["before"] <= s["after"] <= marks[s["case"]+"-settled"]:
                    raise ValueError("Invalid input brackets")
                cases.append((s["case"], s["popup"], s["before"], marks[s["case"]+"-settled"], False))
        results = []
        for n, rect, start, stop, first in cases:
            reference = settled_reference(args.settled_reference, proof, run, n, rect, same_execution) if (
                args.settled_reference and not first) else None
            results.append(observe(directory, run, n, rect, start, stop, proof["qpcFrequency"],
                                   first, reference))
        output["runs"].append(dict(engine=run["engine"], dpiScale=run["menuDpiScale"],
                                   hashes={p.name:digest(p) for p in (base/"capture-marks.csv",
                                          base/"wgc-frames/frames.csv",base/"wgc-frames/storage.csv")},
                                   cases=results))
    output["passed"] = all(c["passed"] for r in output["runs"] for c in r["cases"])
    destination = args.output or directory/"title-optics.json"
    destination.write_text(json.dumps(output, indent=2)+"\n", encoding="utf-8")
    for r in output["runs"]:
        print(r["engine"], [(c["case"], c["passed"], c["firstTargetMs"],
                             c["checks"]) for c in r["cases"]])
    return 0 if output["passed"] else 2


if __name__ == "__main__":
    raise SystemExit(main())

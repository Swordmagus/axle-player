"""Measure an owned command menu on two contrasting videos from DXGI FP16 samples."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
from statistics import median

N = 32
# Interior points on five inactive row bands, clear of the outer border and shadow.
BODY = [row * 4 + column for row in range(1, 6) for column in range(1, 4)]


def table(path):
    with path.open(encoding="utf-8-sig", newline="") as f:
        return list(csv.DictReader(f))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def pixel(frame, index):
    return tuple(float(frame[c + str(index)]) for c in "rgb")


def typical(frames, index):
    colors = [pixel(row, index) for row in frames]
    colors = [color for color in colors if all(map(math.isfinite, color))]
    if not colors:
        return (math.nan,) * 3
    return tuple(median(channel) for channel in zip(*colors))


def difference(a, b):
    return max(abs(x - y) for x, y in zip(a, b))


def measure(root, case):
    folder = root / case["color"]
    frames = table(folder / "menu-frames.csv")
    config = table(folder / "menu-clock.csv")[0]
    if digest(folder / "menu-frames.csv") != case["framesSha256"]:
        raise ValueError("Capture differs from its run receipt")
    if int(config["format"]) != 10:
        raise ValueError("Optical HDR material check requires a linear FP16 desktop capture")
    trigger, hz = int(config["trigger"]), int(config["hz"])
    ms = lambda row: (int(row["present"]) - trigger) * 1000 / hz
    before = [r for r in frames if ms(r) < 0]
    stable = [r for r in frames if ms(r) >= 350 and int(r["owned_popup"]) >= 24]
    if len(before) < 2 or len(stable) < 3:
        raise ValueError("Insufficient owned before/open samples")
    old = [typical(before, i) for i in range(N)]
    new = [typical(stable, i) for i in range(N)]
    eligible = [i for i in range(N) if all(map(math.isfinite, old[i] + new[i])) and difference(old[i], new[i]) >= 4]
    if len(eligible) < N // 2:
        raise ValueError("Too few owned probes distinguish the panel from the pre-open scene")
    timeline = []
    for row in frames:
        if ms(row) < 0:
            continue
        seen = [i for i in eligible if all(map(math.isfinite, pixel(row, i)))]
        fill = [i for i in seen if difference(pixel(row, i), old[i]) >= 2.4
                and difference(pixel(row, i), new[i]) <= max(1, .15*difference(old[i], new[i]))]
        timeline.append(dict(ms=round(ms(row), 3), comparable=len(seen), matte=len(fill),
                             hwnd=int(row["owned_popup"]), accumulated=int(row["accumulated"])))
    first = next((i for i,r in enumerate(timeline) if r["matte"] >= 3), None)
    full = next((i for i,r in enumerate(timeline) if r["matte"] >= .9 * len(eligible)), None)
    if first is None or full is None:
        raise ValueError("The new menu surface was not observed")
    drop = [s["ms"] for s in timeline[full:] if s["comparable"] >= .9*len(eligible)
            and s["hwnd"] >= 24 and s["matte"] < .75*len(eligible)]
    summary = dict(color=case["color"], dpi=case["dpi"], eligible=len(eligible),
                   firstVisibleMs=timeline[first]["ms"], first90PercentMs=timeline[full]["ms"],
                   earlierUnpaintedPopupSamples=[s["ms"] for s in timeline[:first]
                      if s["hwnd"]>=24 and s["comparable"]>=.9*len(eligible) and s["matte"]==0],
                   dropsAfterSettled=drop,
                   openBodyChannelNits=[round(median(new[i][k] for i in BODY),4) for k in range(3)],
                   timeline=timeline)
    return old, new, summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--check", action="store_true", help="Require the recorded dark theme surface and no post-settle blanking")
    args = parser.parse_args()
    proof = json.loads((args.folder/"result.json").read_text(encoding="utf-8-sig"))
    if [c["color"] for c in proof["cases"]] != ["blue","orange"]:
        raise ValueError("Requires two complete menu exposures")
    data = [measure(args.folder, c) for c in proof["cases"]]
    old_a,new_a,_ = data[0]
    old_b,new_b,_ = data[1]
    # Only score paired interior sites shown over genuinely different owned video.
    sites = [i for i in BODY if all(map(math.isfinite, old_a[i]+old_b[i]+new_a[i]+new_b[i]))
             and old_a[i][2]-old_a[i][0] > 12 and old_b[i][0]-old_b[i][2] > 12]
    if len(sites) < 9:
        raise ValueError("The paired videos provided insufficient independent contrast")
    residuals = [difference(new_a[i],new_b[i]) for i in sites]
    reference = [i for i in sites if all(6.4<=v<=9.3 for v in new_a[i]+new_b[i])]
    summary = dict(shell=proof["shellSha256"],engine=proof["engine"], format="linear FP16 scRGB; 80 nits per unit",
        scorerSha256=digest(Path(__file__)), runSha256=digest(args.folder/"result.json"),
        measuredSites=sites, registeredToRecordingSites=reference, maxVideoInfluenceNits=round(max(residuals),4),
        passed=max(residuals)<=.6 and len(reference)>=.75*len(sites)
                and all(not summary["dropsAfterSettled"] for _,_,summary in data),
        cases=[summary for _,_,summary in data])
    (args.folder/"menu-presentation.json").write_text(json.dumps(summary,indent=2,allow_nan=False),encoding="utf-8")
    print(proof["engine"],summary["passed"],len(sites),"paired sites;",summary["maxVideoInfluenceNits"],
          "nits max video influence;", [(c["color"],c["firstVisibleMs"],c["first90PercentMs"]) for c in summary["cases"]])
    if args.check and not summary["passed"]: raise SystemExit(1)


if __name__=="__main__":
    main()

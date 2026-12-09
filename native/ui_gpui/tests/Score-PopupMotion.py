"""Register the moving More matte, first icon and label against its settled physical pixels."""
import argparse
import csv
import hashlib
import json
from pathlib import Path

import numpy as np
from PIL import Image


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def measure(images, times, first_post, dpi, animations):
    scale = dpi / 96
    # Native crops begin four DIPs inside the left edge and three above the top.
    def x(dip):
        return round(dip * scale) - round(4 * scale)

    def y(dip):
        return round(dip * scale) + round(3 * scale)

    closed = images[first_post - 1].astype(float)
    settled = images[-1].astype(float)
    body = float(np.median(settled[y(8):y(23), x(33):x(38)]))
    body_tolerance = max(4, abs(body) * .025)
    stroke_threshold = max(14, abs(body) * .055)
    last_shift = round(100 * scale)

    def ink_matcher(left, top, right, bottom):
        xa, xb, ya, yb = x(left), x(right), y(top), y(bottom)
        area = settled[ya:yb, xa:xb]
        high, low = np.quantile(area, [.97, .03])
        sign = 1 if high - body >= body - low else -1
        contrast = max(high - body, body - low)
        if contrast <= 2 * body_tolerance:
            raise ValueError("The settled glyph lacks optical contrast")
        threshold = contrast * .43
        template = sign * (area - body) > threshold
        if template.sum() < 10 or template.mean() > .65:
            raise ValueError("Invalid settled glyph template")

        def match(img):
            candidates = sign * (img[ya:yb+last_shift, xa:xb].astype(float) - body) > threshold
            windows = np.lib.stride_tricks.sliding_window_view(candidates, (yb-ya, xb-xa))[:, 0]
            support = (windows & template).sum(axis=(1, 2))
            scores = 2 * support / np.maximum(1, windows.sum(axis=(1, 2)) + template.sum())
            index = int(np.argmax(scores))
            return (index, round(float(scores[index]), 4))
        return match

    label_at = ink_matcher(40, 10, 106, 26)
    icon_at = ink_matcher(13, 8, 32, 27)
    edge = slice(x(12), x(102))
    body_x = slice(x(33), x(38))
    timeline = []
    for t, img in zip(times[first_post:], images[first_post:]):
        label, icon = label_at(img), icon_at(img)
        valid = label[1] >= .75 and icon[1] >= .75
        delta = img[:, edge].astype(float) - closed[:, edge]
        span = max(2, round(2 * scale))
        # A parked DWM border is a sharp, full-width band. A moving shadow
        # has a broad gradient, and the pre-open plate is subtracted by site.
        strength = max(float(np.mean(np.abs(delta[j] - .5 * (delta[j-span] + delta[j+span])) > stroke_threshold))
                       for j in range(y(0)-1, y(0)+2))
        line = np.mean(np.abs(img[:, body_x].astype(float) - body) <= body_tolerance, axis=1) >= .65
        run = max(3, round(3 * scale))
        starts = np.flatnonzero(np.convolve(line.astype(int), np.ones(run, int), mode="valid") == run)
        matte_y = int(starts[0] - y(0)) if len(starts) else None
        timeline.append(dict(ms=round(float(t), 3), label=list(label), icon=list(icon),
                             registered=bool(valid), matteFromFinalPx=matte_y,
                             finalBorderFraction=round(strength, 3)))
    registered = [row for row in timeline if row["registered"]]
    if not registered or registered[-1]["label"][0] != 0:
        raise ValueError("A settled icon and first label were not registered")
    settled_inset = registered[-1]["matteFromFinalPx"]
    if settled_inset is None or not 0 <= settled_inset <= round(4*scale):
        raise ValueError("Could not register the settled interior immediately inside the physical border")
    for row in timeline:
        if row["matteFromFinalPx"] is not None:
            row["matteFromFinalPx"] -= settled_inset
    first = registered[0]
    zero = next((r for r in registered if r["label"][0] == 0 and r["icon"][0] == 0), None)
    if zero is None:
        raise ValueError("A mutually settled icon and first label were not acquired")
    first_body = next((r for r in timeline if r["matteFromFinalPx"] is not None), None)
    premature = [r["ms"] for r in timeline if r["finalBorderFraction"] >= .62 and
                 ((r["registered"] and r["label"][0] >= max(5, round(6*scale)))
                  or (not r["registered"] and r["ms"] <= first["ms"]))]
    separated = [r["ms"] for r in registered if abs(r["icon"][0]-r["label"][0]) > 1
                 or r["matteFromFinalPx"] is None
                 or abs(r["matteFromFinalPx"]-r["label"][0]) > max(2, round(scale))]
    poses = []
    for row in registered:
        if not poses or row["label"][0] != poses[-1]["label"][0]:
            poses.append(row)
    pose_intervals = np.diff([r["ms"] for r in poses])
    middle_ms = float(np.median(pose_intervals)) if len(pose_intervals) else None
    duration = zero["ms"]-first["ms"]
    monotone = all(b["label"][0] <= a["label"][0]+1 for a,b in zip(poses, poses[1:]))
    if animations:
        cadence_ok = (len(poses) >= 10 and middle_ms is not None and middle_ms < 25
                      and first["label"][0] >= 45*scale and 145 <= duration <= 310)
    else:
        cadence_ok = all(r["label"][0] <= 1 and r["icon"][0] <= 1 for r in registered)
    return dict(passed=bool(not premature and not separated and monotone and cadence_ok),
                elapsedFromFirstInkToSettlementMs=round(duration, 3), firstInkMs=first["ms"],
                firstMatteMs=first_body["ms"] if first_body else None, finalMs=zero["ms"],
                nativeBorderLeadMs=premature, matteOrGlyphMismatchMs=separated,
                distinctOpticalPoses=len(poses), medianPoseIntervalMs=middle_ms,
                cadencePassed=bool(cadence_ok), baselineMatte=body,
                firstDisplacementPx=first["label"][0], timeline=timeline)


def candidate(folder):
    proof=json.loads((folder/"result.json").read_text(encoding="utf-8-sig"))
    if digest(Path(__file__)) != proof["scorerSha256"]:
        raise ValueError("Scorer differs from the run receipt")
    if [case["color"] for case in proof["cases"]] != ["blue","orange"]:
        raise ValueError("Two independently calibrated scenes are required")
    scores=[]
    for case in proof["cases"]:
        run=folder / case["color"]
        if case.get("error") or case.get("forcedClose") or case["exit"] != 0 or not case["closePosted"]:
            raise ValueError("The test-owned player did not exit naturally")
        for file, pin in case["fileHashes"].items():
            if digest(run/file) != pin:
                raise ValueError(f"Capture changed: {file}")
        native=json.loads((run/"native.json").read_text())
        if native["dpi"] != proof["expectedDpi"] or native["owner"] != case["owner"] or native["popup"] != case["popup"]:
            raise ValueError("The native DPI or owner/popup identity changed")
        rows=list(csv.DictReader((run/"frames.csv").read_text().splitlines()))
        images=[np.asarray(Image.open(run/row["file"])).astype(np.float32) for row in rows]
        t=[int(r["present100ns"])/10000-case["triggerQpc"]*1000/native["hz"] for r in rows]
        if any(b <= a for a,b in zip(t,t[1:])):
            raise ValueError("Nonmonotonic WGC presentation samples")
        first=next((i for i,ms in enumerate(t) if ms>=0), 0)
        if not 0 < first < len(images):
            raise ValueError("Missing pre-input and post-input acquisitions on the same QPC clock")
        score=measure(images,t,first,native["dpi"],native["animationEnabled"])
        score.update(color=case["color"],dpi=native["dpi"],highContrast=native["highContrast"],
                     animations=native["animationEnabled"],source=native["source"],acquisitions=len(t),
                     closedSample=float(np.median(images[first-1][:round(8*native["dpi"]/96),:])))
        scores.append(score)
    pair_distinct=abs(scores[0]["closedSample"]-scores[1]["closedSample"])>=12
    result={"shell":proof["shellSha256"],"engine":proof["engine"],"pairedClosedScenesDistinguishable":pair_distinct,
            "passed":pair_distinct and all(s["passed"] for s in scores),"cases":scores}
    (folder/"popup-motion.json").write_text(json.dumps(result,indent=2,allow_nan=False),encoding="utf-8")
    for c in scores:
        print(c["color"],c["dpi"],"DPI",c["distinctOpticalPoses"],"poses;",len(c["nativeBorderLeadMs"]),
              "early-border acquisitions;",len(c["matteOrGlyphMismatchMs"]),"misregistered acquisitions;",
              c["elapsedFromFirstInkToSettlementMs"],"ms to settle")
    return result["passed"]


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder",type=Path)
    raise SystemExit(0 if candidate(parser.parse_args().folder) else 1)

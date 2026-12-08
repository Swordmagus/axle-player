"""Compare each composed display update with independently settled F11 states."""
import argparse
import csv
import json
import math
import re
from collections import Counter
from pathlib import Path
from statistics import median


def rows(path):
    with path.open(newline="", encoding="utf-8-sig") as stream:
        return list(csv.DictReader(stream))


def rgb(code):
    return tuple(int(n, 16) for n in code) if "-" not in code else None


def distance(a, b):
    return max(abs(i-j) for i, j in zip(a, b))


def score(directory):
    proof = json.loads((directory/"proof.json").read_text(encoding="utf-8-sig"))
    keys = rows(directory/"keys.csv")
    rate = int(keys[0]["hz"])
    requests = [int(k["qpc"]) for k in keys]
    frames = rows(directory/"desktop.csv")
    for f in frames:
        sample = f.pop("samples")
        f["pixels"] = [rgb(sample[i:i+3]) for i in range(0, len(sample), 3)]
        for k in ("present", "observed", "accumulated", "width", "height"):
            f[k] = int(f[k])
        f["step"] = sum(post <= f["present"] for post in requests)
    assert frames and len(keys) == 2*proof["cycles"] and proof["driverExit"] == 0
    settled = [[], []]
    held_calibrations=[]
    for f in frames:
        step = f["step"]
        elapsed = f["present"] - (requests[step-1] if step else frames[0]["present"])
        if elapsed > .14*rate:
            settled[step%2].append(f)
    # A paused picture can produce no new desktop updates after the first
    # correct scan. That acquired image stayed on screen until the next
    # update. Use it for calibration when an independently timed key bounds
    # at least 140 ms of silence. It still gets scored as a transition frame.
    for step,end in enumerate(requests):
        span=[f for f in frames if f["step"]==step]
        if span and end-span[-1]["present"] > .14*rate and span[-1] not in settled[step%2]:
            settled[step%2].append(span[-1])
            held_calibrations.append(step)

    # Include every probe with a stable and distinct reference in BOTH modes.
    # Learn exclusively from settled frames, never from the transition frames.
    templates = {}
    for i in range(len(frames[0]["pixels"])):
        refs = []
        for samples in settled:
            values = [f["pixels"][i] for f in samples if f["pixels"][i] is not None]
            if len(values) < 3 or len(values) < .7*len(samples):
                break
            ref = Counter(values).most_common(1)[0][0]
            if sum(distance(v, ref) <= 1 for v in values) < .97*len(values):
                break
            refs.append(ref)
        if len(refs) == 2 and distance(*refs) >= 4:
            templates[i] = refs
    locations = rows(directory/"points.csv")
    groups = Counter(locations[i]["layout"] for i in templates)
    if len(templates) < 12 or min(groups["screen"], groups["window"]) < 3:
        raise ValueError(f"Insufficient stable probes for the picture and footprint: {dict(groups)}")
    trace = (directory/"gpui.log").read_text(errors="replace")
    events = [tuple(map(int, m.groups())) for m in re.finditer(
        r"geometry-trace (\d+) 71 (-?\d+) (-?\d+) (-?\d+) (-?\d+) \d+ \d+ \d+ ([01])",trace)]
    for f in frames:
        votes = Counter()
        for i, (floating, full) in templates.items():
            pix = f["pixels"][i]
            if pix is None:
                votes["unowned"] += 1
                continue
            d0,d1 = distance(pix,floating),distance(pix,full)
            if d0 <= 1: votes["floating"] += 1
            elif d1 <= 1: votes["full"] += 1
            else: votes["other"] += 1
        f["votes"] = dict(votes)
        if len(templates)-votes["unowned"] < max(12, math.ceil(.65*len(templates))): state = "occluded"
        elif votes["floating"] and votes["full"]: state = "mixed"
        elif votes["other"]: state = "unknown"
        elif votes["full"]: state = "full"
        elif votes["floating"]: state = "floating"
        else: state = "occluded"
        f["state"] = state
    transitions = []
    for step,start in enumerate(requests,1):
        target = "full" if step%2 else "floating"
        span = [f for f in frames if f["step"]==step]
        assert span
        width,height = span[-1]["width"],span[-1]["height"]
        accepted = next(q for q,x,y,r,b,full in events if start<=q and (r-x,b-y,full)==(width,height,step%2))
        first = next((f["present"] for f in span if f["state"]==target),None)
        assert first is not None
        ms=lambda q:round((q-accepted)*1000/rate,3)
        transitions.append(dict(step=step,to=target,acceptFromKeyMs=round((accepted-start)*1000/rate,3),
            firstTargetFromAcceptMs=ms(first),
            previousAfterAccept=[ms(f["present"]) for f in span if f["state"] in ("full","floating") and f["state"]!=target and f["present"]>=accepted],
            reversion=[ms(f["present"]) for f in span if f["present"]>first and f["state"]!=target],
            exceptions=[dict(ms=ms(f["present"]),state=f["state"],votes=f["votes"]) for f in span if f["state"] not in ("full","floating")],
            accumulatedAtChange=[f["accumulated"] for f in span if -20<=ms(f["present"])<=30 and f["accumulated"]>1]))
    clean = all(not t["exceptions"] and not t["reversion"] for t in transitions)
    immediate = clean and all(not t["previousAfterAccept"] for t in transitions)
    out=dict(shell=proof["sha256"],engine=proof["engine"],paused=proof["paused"],frames=len(frames),
             cleanSceneChanges=clean,firstObservedUpdateAfterAcceptanceIsTarget=immediate,probeGroups=dict(groups),
             sampleCount=len(frames[0]["pixels"]),matchingProbes=len(templates),
             settledCounts=[len(s) for s in settled],stableDuringNoUpdates=held_calibrations,
             states=dict(Counter(f["state"] for f in frames)),
             medianFirstFromAcceptMs=median(t["firstTargetFromAcceptMs"] for t in transitions),transitions=transitions)
    (directory/"score.json").write_text(json.dumps(out,indent=2))
    print(directory.name, out["matchingProbes"],out["states"],"prior after acceptance",
          sum(len(t["previousAfterAccept"]) for t in transitions),"reversions",sum(len(t["reversion"]) for t in transitions),
          "first ms",out["medianFirstFromAcceptMs"],"coalesced near switch",sum(len(t["accumulatedAtChange"]) for t in transitions))
    return out


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("dirs",type=Path,nargs="+")
    parser.add_argument("--check", action="store_true",help="Require a whole target at the first display update following native acceptance.")
    args=parser.parse_args()
    results=[score(path) for path in args.dirs]
    if args.check and not all(r["firstObservedUpdateAfterAcceptanceIsTarget"] for r in results):
        raise SystemExit(1)

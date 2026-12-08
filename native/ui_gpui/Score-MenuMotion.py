"""Measure the View popup in a completed Test-UI.ps1 -Menus -FrameTool run."""
import argparse
import csv
import ctypes
import hashlib
import json
from pathlib import Path

import numpy as np


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()


def read_csv(path):
    with path.open(encoding="utf-8-sig",newline="") as stream:
        return list(csv.DictReader(stream))


def roi(archive,width,height,rect):
    # OverlayFramesTimed writes Windows COMPRESS_ALGORITHM_XPRESS_HUFF BGRA.
    api=ctypes.WinDLL("cabinet",use_last_error=True)
    pointer=ctypes.c_void_p
    size=ctypes.c_size_t
    api.CreateDecompressor.argtypes=[ctypes.c_uint,pointer,ctypes.POINTER(pointer)]
    api.Decompress.argtypes=[pointer,pointer,size,pointer,size,ctypes.POINTER(size)]
    api.CloseDecompressor.argtypes=[pointer]
    decoder=pointer()
    if not api.CreateDecompressor(4,None,ctypes.byref(decoder)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        compressed=archive.read_bytes()
        if width<=0 or height<=0 or width>4096 or height>2160:
            raise ValueError("Capture dimensions outside recorder bounds.")
        length=width*height*4
        pixels=ctypes.create_string_buffer(length)
        used=size()
        if not api.Decompress(decoder,compressed,len(compressed),pixels,length,ctypes.byref(used)):
            raise ctypes.WinError(ctypes.get_last_error())
        if used.value!=length:
            raise ValueError("Wrong decoded frame size.")
        x,y,w,h=rect
        if not (0<=x<x+w<=width and 0<=y<y+h<=height):
            raise ValueError("Popup lies outside the captured client.")
        return np.frombuffer(pixels,np.uint8).reshape(height,width,4)[y:y+h,x:x+w,:3].astype(np.float32)
    finally:
        api.CloseDecompressor(decoder)


# Remaining travel in native 60 Hz reference frames. Opening itself lies between frames.
REFERENCE_PX = np.array([96,72,55,42,33,26,20,15,12,8,6,4,2,1,0], dtype=float)


def glyph_displacement(reference, observed, scale):
    h, w = reference.shape
    x0, x1 = round(40*scale), min(w-round(24*scale), round(174*scale))
    y0, y1 = round(h*.57), h-round(7*scale)
    limit = round(min(96*scale, 2*h/3)) + 4
    best = None
    for dy in range(-limit, limit+1):
        lo, hi = max(y0, -dy+1), min(y1, h-dy-1)
        if hi-lo < round(14*scale):
            continue
        target = reference[lo:hi, x0:x1]
        sample = observed[lo+dy:hi+dy, x0:x1]
        count = int(target.sum())
        if count < round(75*scale*scale):
            continue
        dice = 2 * np.count_nonzero(target & sample) / (count+int(sample.sum()))
        if best is None or (dice, -abs(dy)) > (best[1], -abs(best[0])):
            best = (dy, float(dice))
    return best if best is not None else (0, 0.0)


def evaluate(samples, animations, scale, height):
    tracked = [r for r in samples if r["dyPx"] is not None]
    zero = next((r for r in tracked if r["dyPx"] == 0
                 and all(abs(t["dyPx"]) <= 1 for t in tracked
                         if t["fromPostMs"] >= r["fromPostMs"])), None)
    guard = all(r["clipGuardChangedFraction"] <= .004 for r in samples)
    anchored = bool(tracked and zero and tracked[-1]["dyPx"] == 0)
    start_checks = dict(anchorEdgeClipped=guard, finalGlyphsSettled=anchored)
    if not animations:
        immediate = bool(tracked and all(abs(r["dyPx"]) <= 1 for r in tracked)
                         and not any(r["unregisteredPaint"] for r in samples))
        checks = dict(**start_checks, immediatePlacement=immediate)
        return dict(checks=checks, validated=all(checks.values()))

    near = [r for r in tracked if r["dyPx"] <= -2*scale]
    first = tracked[0] if tracked else None
    duration = zero["fromPostMs"]-first["fromPostMs"] if zero and first else None
    duration_ok = duration is not None and 95 <= duration <= 320
    monotone = all(b["dyPx"] >= a["dyPx"]-2*scale for a,b in zip(tracked, tracked[1:]))
    displacement = max((-r["dyPx"] / scale for r in tracked), default=0)
    fit = None
    if len(near) >= 3 and first and zero:
        valid = [r for r in tracked if r["fromPostMs"] <= zero["fromPostMs"]]
        times = np.array([r["fromPostMs"] for r in valid])
        measured = np.array([-r["dyPx"]/scale for r in valid])
        travel = min(96, height/scale*2/3)
        # WM posting is timestamped; compositor delivery/input latency is unknown.
        # Fit only the time origin. The travel scale, curve, sign and duration are fixed.
        for elapsed in np.arange(-4, min(first["fromPostMs"], 100)+1, .5):
            expected = travel/96 * np.interp((times-elapsed)*.060,
                                              np.arange(len(REFERENCE_PX)),REFERENCE_PX)
            residual = float(np.sqrt(np.mean((measured-expected)**2)))
            if fit is None or residual < fit[1]:
                fit = (elapsed, residual)
    checks = dict(**start_checks, downwardFromAnchor=bool(tracked and
                  all(r["dyPx"] <= scale for r in tracked)), visibleTravel=displacement>=24,
                  distinctMovingFrames=len(set(r["dyPx"] for r in near))>=3,
                  monotonic=monotone, durationInRange=duration_ok,
                  measuredCurveFits=fit is not None and fit[1] <= 5.0)
    return dict(validated=all(checks.values()),checks=checks,
                maximumObservedDisplacementDip=round(displacement,2),
                firstVisibleToZeroMs=round(duration,2) if duration is not None else None,
                curveTimingOriginFromPostMs=round(fit[0],2) if fit else None,
                curveResidualRmsDip=round(fit[1],2) if fit else None)


def key_tip_pixels(path, width, height, tips):
    if [tip["letter"] for tip in tips] != list("MPAVSW"):
        raise ValueError("The receipt has no complete six-key tip geometry.")
    checks = []
    for tip in tips:
        x, y, w, h = tip["clientXYWH"]
        image = roi(path, width, height, (x-2,y-2,w+4,h+4))
        tile = image[2:-2,2:-2]
        matte = np.median(tile[1:-1,1:-1].reshape(-1,3), axis=0)
        distance = np.max(np.abs(tile-matte),axis=2)
        glyph = int((distance[3:-3,2:-2] > 32).sum())
        surrounds = np.concatenate((image[3:-3,0], image[3:-3,-1], image[-1,3:-3]),axis=0)
        outside = float((np.max(np.abs(surrounds-matte),axis=1) > 12).mean())
        body = float((distance <= 5).mean())
        checks.append(dict(letter=tip["letter"],clientXYWH=tip["clientXYWH"],
                           glyphPixels=glyph,matteFraction=round(body,3),
                           contrastingSurround=round(outside,3),
                           passed=body>=.55 and glyph>=5 and outside>=.60))
    return checks


def measure(folder, run, frequency):
    base = folder/run["engine"]
    frames = base/"wgc-frames"
    marks = {r["label"]:int(r["qpc"]) for r in read_csv(base/"capture-marks.csv")}
    group = "view" if "viewPopup" in run else "tools"
    start, opened, end = (marks[f"{group}-{mark}"] for mark in ("baseline","open","settled"))
    if not start < opened < end:
        raise ValueError("Invalid capture marks.")
    w, h = run["menuClient"]
    x, y, pw, ph = run[f"{group}Popup"]
    scale = run.get("menuDpiScale",pw/250)
    slab = min(y,round(16*scale))
    if slab < round(8*scale):
        raise ValueError("No room above the popup to measure its clipping edge.")
    rect = (x,y-slab,pw,ph+slab)
    takes = []
    for r in read_csv(frames/"frames.csv"):
        stamp=int(r["system100ns"])*frequency//10_000_000
        if not start<=stamp<=end or not int(r["pixels"]):
            continue
        if (int(r["contentWidth"]),int(r["contentHeight"])) != (w,h):
            raise ValueError("The captured size differs from the measured client.")
        path=frames/("f"+r["n"]+".xpress")
        takes.append((int(r["n"]),round((stamp-opened)*1000/frequency,3),sha(path),
                      roi(path,w,h,rect)))
    before=[f for f in takes if f[1]<0]
    after=[f for f in takes if f[1]>=0]
    if not before or not after:
        raise ValueError("Missing pre-open or opened popup frames.")
    prev = before[-1][3]
    final = after[-1][3][slab:]
    white = float(np.percentile(final.min(axis=2),99.75))
    ink_threshold = max(140, .78*white)
    reference = final.min(axis=2) >= ink_threshold
    if np.count_nonzero(reference) < 150*scale*scale:
        raise ValueError("No settled title menu text template in the measured rectangle.")
    gx=slice(round(.60*pw),pw-round(10*scale))
    gy=slice(0,slab-round(4*scale))
    samples=[]
    for n, ms, digest, pixels in after:
        image=pixels[slab:]
        dy, dice=glyph_displacement(reference, image.min(axis=2)>=ink_threshold, scale)
        crossed=np.max(np.abs(pixels[gy,gx]-prev[gy,gx]),axis=2)>24
        changed_fraction=float((np.max(np.abs(image-prev[slab:]),axis=2)>18).mean())
        samples.append(dict(n=n,fromPostMs=ms,sha256=digest,dyPx=dy if dice>=.72 else None,
                            glyphDice=round(dice,4),clipGuardChangedFraction=round(float(crossed.mean()),5),
                            unregisteredPaint=dice<.72 and changed_fraction>.10))
    evaluation = evaluate(samples,run["clientAnimations"],scale,ph)
    actual_tips = None
    if group == "view":
        tip_frame = frames/("f"+str(before[-1][0])+".xpress")
        actual_tips = key_tip_pixels(tip_frame,w,h,run["menuKeyTips"])
        evaluation["checks"]["sixPaintedKeyTips"] = all(x["passed"] for x in actual_tips)
        evaluation["validated"] = all(evaluation["checks"].values())
    return dict(engine=run["engine"],expectedAnimations=run["clientAnimations"],
                **evaluation,paintedKeyTips=actual_tips,
                baseline=before[-1][:3],settled=after[-1][:3],dpiScale=scale,
                popupClientXYWH=run[f"{group}Popup"],inkCutoff=round(ink_threshold,1),
                measuredFrames=samples,hashes={p.name:sha(p) for p in
                    (frames/"frames.csv",frames/"storage.csv",base/"capture-marks.csv")})


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory",type=Path)
    directory=parser.parse_args().directory
    receipt=directory/"result.json"
    proof=json.loads(receipt.read_text(encoding="utf-8-sig"))
    if not proof.get("menus") or not proof.get("frameToolSha256") or any(
        r["error"] or r["exit"]!=0 for r in proof["results"]):
        raise ValueError("Requires a completed clean -Menus run with its HWND-bound capture.")
    result=dict(shellSha256=proof["shellSha256"],receiptSha256=sha(receipt),
                scorerSha256=sha(Path(__file__)),referenceRecordingSha256=
                "B86114E3CBCEF03995C66D0E0D9681AEB5D54832E93DFE5230B2F655A60453ED",
                runs=[measure(directory,r,proof["qpcFrequency"]) for r in proof["results"]])
    output=directory/"menu-reveal.json"
    output.write_text(json.dumps(result,indent=2)+"\n")
    print(output)
    print([(r["engine"],r["validated"],r["checks"]) for r in result["runs"]])
    raise SystemExit(0 if all(r["validated"] for r in result["runs"]) else 2)

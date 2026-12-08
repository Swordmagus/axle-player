"""Verify the screen-right playback command bank during a real reversing corner grip."""
import argparse
import csv
import ctypes
import hashlib
import json
import math
import os
import re
import statistics
from pathlib import Path


def load(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


class Frames:
    """XPRESS_HUFF is the Windows bounded HWND recorder's lossless format."""

    def __enter__(self):
        self.handle=ctypes.c_void_p()
        self.api=ctypes.WinDLL("cabinet",use_last_error=True) if os.name=="nt" else None
        if self.api:
            self.api.CreateDecompressor.argtypes=[ctypes.c_uint,ctypes.c_void_p,ctypes.POINTER(ctypes.c_void_p)]
            self.api.Decompress.argtypes=[ctypes.c_void_p,ctypes.c_void_p,ctypes.c_size_t,ctypes.c_void_p,ctypes.c_size_t,ctypes.POINTER(ctypes.c_size_t)]
            self.api.CloseDecompressor.argtypes=[ctypes.c_void_p]
            if not self.api.CreateDecompressor(4,None,ctypes.byref(self.handle)):
                raise ctypes.WinError(ctypes.get_last_error())
        return self

    def __exit__(self,*_):
        if self.api:
            self.api.CloseDecompressor(self.handle)

    def pixels(self,root,n,w,h):
        if not (1<=w<=8192 and 1<=h<=4320):raise ValueError("Unexpected capture extent")
        size=w*h*4
        compressed=root/f"f{n}.xpress"
        if not compressed.exists():
            raw=(root/f"f{n}.bgra").read_bytes()
            if len(raw)!=size:raise ValueError("Unexpected lossless BGRA extent")
            return raw,hashlib.sha256(raw).hexdigest()
        if not self.api:raise ValueError("Windows Cabinet must decode .xpress (or supply lossless fN.bgra)")
        blob=compressed.read_bytes()
        if not 0<len(blob)<=size+size//8+4096:raise ValueError("Unexpected compressed extent")
        dest=ctypes.create_string_buffer(size)
        written=ctypes.c_size_t()
        if not self.api.Decompress(self.handle,blob,len(blob),dest,size,ctypes.byref(written)) or written.value!=size:
            raise ValueError("Invalid captured frame")
        return memoryview(dest).cast("B"),hashlib.sha256(blob).hexdigest()


def overflow_center(raw,w,h,dpi):
    # The final 44-DIP command cell is right-aligned. Its three equal dots have a symmetric ink center.
    scale=dpi/96
    x0=w-round(22*scale)-round(12*scale)
    x1=w-round(22*scale)+round(12*scale)
    y0=h-round(42*scale)-round(5*scale)
    y1=h-round(42*scale)+round(5*scale)
    if min(x0,y0)<0 or x1>w or y1>h:return None
    strength=[0]*(x1-x0)
    for y in range(y0,y1):
        values=[sum(raw[4*(y*w+x):4*(y*w+x)+3]) for x in range(x0,x1)]
        background=statistics.median(values[:2]+values[-2:])
        strength=[max(previous,value-background) for previous,value in zip(strength,values)]
    peak=max(strength)
    if peak<180:return None
    cols=[i for i,v in enumerate(strength) if v>peak*.55]
    groups=[]
    for x in cols:
        if not groups or groups[-1][-1]+1!=x:groups.append([])
        groups[-1].append(x)
    if len(groups)!=3 or max(map(len,groups))-min(map(len,groups))>max(1,round(scale)):
        return None
    return x0+(cols[0]+cols[-1]+1)/2


def native_path(capture,pid,start,end,dpi,initial):
    sizes=[initial]
    for line in (capture/"gpui.log").read_text(encoding="utf-8-sig").splitlines():
        cols=line.split()
        if len(cols)==13 and cols[0]==str(pid) and cols[2]=="geometry-trace" and cols[4]=="71":
            tick=int(cols[3])
            if start<=tick<=end:
                size=[round(float(cols[c])*dpi/96) for c in (9,10)]
                if size!=sizes[-1]:sizes.append(size)
    signs=[]
    for old,new in zip(sizes,sizes[1:]):
        dx,dy=new[0]-old[0],new[1]-old[1]
        signs.append(((dx>0)-(dx<0),(dy>0)-(dy<0)))
    xs=[a for a,_ in signs if a]
    return dict(changes=len(signs),widthReversals=sum(a!=b for a,b in zip(xs,xs[1:])),
                allFourDirectionCombinations=all(pair in signs for pair in ((1,1),(1,-1),(-1,1),(-1,-1))))


def audit(capture,expected):
    rec=load(capture/"receipt.json");arm=load(capture/"grip-armed.json")
    status=load(capture/"grip-finished.json");driver=load(capture/"grip-driver.json")
    if rec["shellSha256"].upper()!=expected or not rec.get("liveModule") or rec.get("forcedClose") or rec.get("failure"):
        raise ValueError("Unverified shell, backend or completed capture")
    if rec["shellPid"]!=arm["pid"] or rec["hwnd"]!=arm["hwnd"] or rec["dpi"]!=arm["dpi"] or not arm["sweep"]:
        raise ValueError("Window or sweep identity differs from the run receipt")
    clean=driver["ownedModalCapture"] and driver["moves"]>=70 and not driver["externalIntervention"] and driver["releasedOwnButton"] and driver["cursorRestored"]
    if not clean or not status["observedPhysicalButtonDuringLoop"] or not status["observedMoveSizeLoop"] or status["endClient"]!=arm["requestedClient"]:
        raise ValueError("Native corner grip, release or restoration failed")
    start,stop=status["startQpc"],status["releaseQpc"]
    path=native_path(capture,rec["shellPid"],start,stop,rec["dpi"],arm["startClient"])
    root=capture/"wgc-frames"
    measured=[];missing=[]
    with Frames() as frames,(root/"frames.csv").open(encoding="utf-8-sig",newline="") as file:
        for r in csv.DictReader(file):
            n=int(r["n"]);t=round(int(r["system100ns"])*rec["qpcFrequency"]/10_000_000)
            if not start<=t<=stop:continue
            if not int(r["pixels"]):missing.append(n);continue
            w,h=int(r["contentWidth"]),int(r["contentHeight"])
            raw,digest=frames.pixels(root,n,w,h)
            x=overflow_center(raw,w,h,rec["dpi"])
            measured.append(dict(frame=n,width=w,height=h,rightInset=None if x is None else w-x,sha256=digest))
    target=22*rec["dpi"]/96
    offsets={f["rightInset"] for f in measured}
    failed=[f["frame"] for f in measured if f["rightInset"] is None or abs(f["rightInset"]-target)>.51]
    # A half-pixel lattice tie may be inherent to a single DPI. Alternation on odd/even sizes is a real shift.
    odd_even={f["width"]%2 for f in measured}=={0,1}
    passed=bool(not missing and not failed and len(offsets)==1 and odd_even and len(measured)>=12 and
                path["changes"]>=30 and path["widthReversals"]>=4 and path["allFourDirectionCombinations"])
    return dict(shellSha256=expected,engine=rec["engine"],edge=rec["gripEdge"],dpi=rec["dpi"],native=path,
                expectedRightInset=target,observedInsets=sorted(v for v in offsets if v is not None),heldFrames=measured,
                missingHeld=missing,failedFrames=failed,bothWidthParities=odd_even,passed=passed)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture",type=Path)
    parser.add_argument("--shell-sha256",required=True,help="Expected shell hash from its build receipt")
    parser.add_argument("--output",type=Path)
    args=parser.parse_args()
    pin=args.shell_sha256.upper()
    if not re.fullmatch("[0-9A-F]{64}",pin):parser.error("Expected a SHA-256 hex digest")
    result=audit(args.capture,pin)
    if args.output:args.output.write_text(json.dumps(result,indent=2)+"\n",encoding="utf-8")
    print(f"{result['engine']} {result['edge']}: {len(result['heldFrames'])} held frames, offsets {result['observedInsets']}, "
          f"missing {result['missingHeld']}, passed={result['passed']}")
    return 0 if result["passed"] else 1


if __name__=="__main__":
    raise SystemExit(main())

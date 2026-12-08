"""Score only predeclared flat regions of the verified linear FP16 player capture."""
import argparse
import hashlib
import json
import sys
from pathlib import Path

import numpy as np


def main(folder):
    data = json.loads((folder / "library-menu-states.json").read_text(encoding="utf-8-sig"))
    dark = data["theme"] == "Dark"
    values = {}
    captures = {}
    for name, state in data["states"].items():
        captures[name] = {}
        for key, sample in state["raw"].items():
            blob = (folder / sample["file"]).read_bytes()
            take = json.loads(blob.decode("utf-8-sig"))
            if hashlib.sha256(blob).hexdigest().upper() != sample["sha256"] or (
                take["pid"], take["hwnd"], take["sampleFormat"]) != (
                    data["pid"], data["hwnd"], "DXGI_FORMAT_R16G16B16A16_FLOAT"):
                raise ValueError(f"Source identity changed at {name}/{key}.")
            box = take["volumeRoi"]
            left, top, width, height = box["xywh"]
            x, y, w, h = sample["xywh"]
            if not (w == 8 and h == 4 and left <= x < x+w <= left+width
                    and top <= y < y+h <= top+height and 8 <= width <= 768 and 4 <= height <= 192):
                raise ValueError(f"Invalid FP16 crop at {name}/{key}.")
            words = np.frombuffer(bytes.fromhex(box["words"]), dtype=">f2").reshape(height, width, 4)
            rgba = words[y-top:y-top+h, x-left:x-left+w].astype(np.float64)
            if not np.isfinite(rgba).all() or np.any(rgba[:, :, 3] < .99):
                raise ValueError(f"Missing opaque FP16 pixels at {name}/{key}.")
            roi = (rgba[:, :, :3] @ np.array([.2126, .7152, .0722])) * 80
            captures[name][key] = {"clientXYWH": [x, y, w, h], "pixels": roi.size,
                                   "medianNits": float(np.median(roi)),
                                   "rowMeanNits": roi.mean(axis=1).tolist(),
                                   "rangeNits": [float(roi.min()), float(roi.max())]}
            values[name, key] = captures[name][key]["medianNits"]

    tests = {}
    def compare(label, before, after, key, signed=False):
        delta = values[after, key] - values[before, key]
        tolerance = max(.12, .0015 * max(values[after, key], values[before, key]))
        ok = (delta if dark else -delta) > .1 if signed else abs(delta) <= tolerance
        tests[label] = {"deltaNits": round(delta, 5), "pass": bool(ok)}

    compare("sort pointer changes the trigger", "sortRest", "sortHover", "sort", True)
    compare("open Sort keeps its trigger highlight", "sortHover", "sortPointer", "sort")
    compare("Home moves highlight to first row", "sortPointer", "sortKeyboard", "ascending", True)
    compare("pointer highlight leaves second row", "sortKeyboard", "sortPointer", "descending", True)
    compare("unrelated row keeps its matte", "sortPointer", "sortKeyboard", "idle")
    compare("playlist pointer changes the trigger", "playlistRest", "playlistHover", "trigger", True)
    compare("page reference is steady before opening", "playlistRest", "playlistHover", "shadowReference")
    # The button and the independent exposed page patch are under the same
    # horizontal portion of the menu shadow. Measure its transmission per row.
    placement = data["placement"]["playlistAbove"]
    left = placement["actual"][0] - placement["client"][0]
    right = left + placement["actual"][2]
    bottom = placement["actual"][1] - placement["client"][1] + placement["actual"][3]
    inset = 24 * placement["dpi"] / 96
    for name in ("playlistHover", "playlistOpen"):
        trigger = captures[name]["trigger"]["clientXYWH"]
        ref = captures[name]["shadowReference"]["clientXYWH"]
        if (ref[0] <= data["states"][name]["tileRight"] or trigger[1] != ref[1]
                or min(ref[0], trigger[0]) < left + inset or max(ref[0], trigger[0]) + 8 > right - inset
                or ref[1] < bottom):
            raise ValueError(f"Unregistered playlist shadow reference at {name}.")
    def rows(name, key):
        return np.array(captures[name][key]["rowMeanNits"])
    transmission = rows("playlistOpen", "shadowReference") / rows("playlistHover", "shadowReference")
    hover = rows("playlistHover", "trigger")
    actual = rows("playlistOpen", "trigger")
    residual = actual - hover * transmission
    tolerance = max(.12, .0015 * max(hover.max(), actual.max()))
    tests["open playlist keeps its trigger matte under the measured shadow"] = {
        "referenceTransmission": transmission.tolist(), "observedDeltaNits": (actual-hover).tolist(),
        "residualNits": residual.tolist(), "toleranceNits": float(tolerance),
        "pass": bool(np.all((transmission > 0) & (transmission <= 1.005)) and np.all(np.abs(residual) <= tolerance))}

    for name in ("cardAbove", "cardFlipped", "playlistAbove"):
        placement = data["placement"][name]
        tests[name] = {key: placement[key] for key in ("idealXYWH", "actual", "pass")}
    result = {"theme": data["theme"], "shell": data["shell"], "dpi": data["dpi"],
              "method": "Owned, UIA-registered 8x4 physical pixels; raw linear FP16 scRGB at 80 nits per unit.",
              "captures": captures, "tests": tests}
    (folder / "library-menu-optics.json").write_text(json.dumps(result, indent=2) + "\n")
    for label, item in tests.items():
        print(f"{'PASS' if item['pass'] else 'FAIL'}  {label}: {item}")
    return all(item["pass"] for item in tests.values())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("folder", type=Path)
    sys.exit(0 if main(parser.parse_args().folder) else 1)

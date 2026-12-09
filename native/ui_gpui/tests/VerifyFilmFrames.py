"""Compare the player's visible film signatures with an independent default-track decode."""
import argparse
import base64
import json
import subprocess
from pathlib import Path

import numpy as np


def sample_reference(ffmpeg, movie, seconds):
    # The optical test uses a full-client, aspect-matched window at 16:9.
    # Include adjacent frames to allow for rounding to the decoder's time base.
    crop = "crop=iw*0.68:ih*0.33:iw*0.16:ih*0.30,scale=24:14:flags=area,format=rgb24"
    command = [ffmpeg, "-v", "error", "-threads", "4", "-ss", f"{max(0, seconds-.14):.6f}",
               "-i", movie, "-map", "0:v:0", "-an", "-sn", "-frames:v", "8",
               "-vf", crop, "-f", "rawvideo", "pipe:1"]
    pixels = subprocess.run(command, check=True, capture_output=True, timeout=60).stdout
    return np.frombuffer(pixels, dtype=np.uint8).reshape(-1, 14, 24, 3)


def normalized(frame):
    # Rank luminance to compare spatial structure across HDR desktop mappings.
    luma = frame @ np.array([.2126, .7152, .0722])
    values, indices, counts = np.unique(luma.ravel(), return_inverse=True, return_counts=True)
    ranks = ((np.cumsum(counts) - .5*counts)[indices]).astype(float).flatten()
    ranks -= ranks.mean()
    return ranks / max(float(np.linalg.norm(ranks)), 1.)


def main():
    parser = argparse.ArgumentParser()
    for field in ("ffmpeg", "movie", "result", "output"):
        parser.add_argument(field, type=Path)
    args = parser.parse_args()
    run = json.loads(args.result.read_text(encoding="utf-8-sig"))
    expected = run["results"][0]["references"]
    source = [np.stack([normalized(f) for f in sample_reference(
        args.ffmpeg, args.movie, ref["targetSeconds"])]) for ref in expected]
    checks = []
    for engine in run["results"]:
        for i, shown in enumerate(engine["references"]):
            pixels = np.frombuffer(base64.b64decode(shown["rgb24x14"]), dtype=np.uint8).reshape(14, 24, 3)
            observed = normalized(pixels)
            scores = [float((frames @ observed).max()) for frames in source]
            other = max(value for j, value in enumerate(scores) if i != j)
            checks.append(dict(engine=engine["engine"], targetSeconds=shown["targetSeconds"],
                               targetCorrelation=scores[i], otherBest=other,
                               passed=scores[i] >= .65 and scores[i]-other >= .1))
    report = dict(shell=run["shellSha256"], bridge=run["bridgeSha256"], defaultVideoIndex=0,
                  mediaBytes=args.movie.stat().st_size, scored=checks)
    args.output.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(f"{sum(item['passed'] for item in checks)}/{len(checks)} independently matched film references")
    if not all(item["passed"] for item in checks):
        raise SystemExit(1)


if __name__ == "__main__":
    main()

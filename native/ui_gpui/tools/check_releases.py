"""Compare an approved local inventory with upstream version metadata. No installers."""
import argparse
import concurrent.futures
import datetime as dt
import hashlib
import json
from pathlib import Path
import re
import sys
import urllib.request as req

PROJECTS = {
    "Nevcairiel/LAVFilters": ("LAVAudio.ax", "LAVVideo.ax", "LAVSplitter.ax"),
    "Aleksoid1978/VideoRenderer": ("MpcVideoRenderer64.ax",),
    "MediaArea/MediaInfoLib": ("MediaInfo.dll",),
    "clsid2/mpc-hc": ("mpc-hc64.exe",),
    "VLC": ("libvlc.dll", "libvlccore.dll"),
}
VLC_INDEX = "https://download.videolan.org/pub/videolan/vlc/last/win64/"
VERSION = r"\d{1,6}(?:\.\d{1,6}){1,3}"


class NoRedirect(req.HTTPRedirectHandler):
    def redirect_request(self, *args):
        raise ValueError("unexpected redirect")


def numbers(version, local=False):
    suffix = r"(?:-git| \([A-Fa-f0-9]{6,40}\))?" if local else ""
    match = re.fullmatch(r"[vV]?(" + VERSION + ")" + suffix, version, re.ASCII)
    if not match:
        raise ValueError("unrecognized version")
    fields = [int(part) for part in match[1].split(".")]
    return tuple(fields + [0] * (4 - len(fields)))


def parse(project, data):
    if project == "VLC":
        versions = set(re.findall(r'href="vlc-(' + VERSION + r')-win64\.(?:exe|zip|7z)"', data, re.ASCII))
        if len(versions) != 1:
            raise ValueError("ambiguous index")
        return versions.pop()
    release = json.loads(data)
    if release["draft"] is not False or release["prerelease"] is not False:
        raise ValueError("not a stable release")
    numbers(release["tag_name"])
    return release["tag_name"]


def endpoint(project):
    if project == "VLC":
        return VLC_INDEX
    return "https://api.github.com/repos/" + project + "/releases/latest"


def fetch(project):
    request = req.Request(endpoint(project), headers={"User-Agent": "Axle-Release-Check/1"})
    try:
        with req.build_opener(NoRedirect).open(request, timeout=10) as response:
            data = response.read(524289)
            if len(data) > 524288:
                raise ValueError("oversized response")
            return parse(project, data.decode("utf-8")), None
    except (OSError, ValueError, TypeError, KeyError) as error:
        return None, type(error).__name__


def compare(local, public):
    if local is None:
        return "absent"
    if not public:
        return "unknown"
    try:
        a, b = numbers(local, True), numbers(public)
    except (ValueError, TypeError):
        return "unknown"
    if a < b:
        return "review newer release"
    if a > b or "-git" in local:
        return "review build provenance"
    return "numeric match"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--inventory", type=Path, required=True)
    p.add_argument("--sha256", required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--online", action="store_true", help="Request metadata from GitHub and VideoLAN")
    args = p.parse_args()
    buf = args.inventory.read_bytes()
    if hashlib.sha256(buf).hexdigest().upper() != args.sha256.upper():
        p.error("inventory hash mismatch")
    inventory = json.loads(buf)
    if inventory["schema"] != "player-dependencies/v1" or inventory["status"] != "matched":
        p.error("a matched v1 inventory is required")
    if args.output.exists():
        p.error("choose a new output path")
    rows = []
    if args.online:
        with concurrent.futures.ThreadPoolExecutor(3) as pool:
            results = dict(zip(PROJECTS, pool.map(fetch, PROJECTS)))
    for name, items in PROJECTS.items():
        version, issue = results[name] if args.online else (None, "offline")
        for item in items:
            installed = inventory["engineVersions"].get(item)
            rows.append(dict(component=item, observed=installed, upstream=version, source=endpoint(name),
                             result=compare(installed, version), error=issue))
    report = dict(schema="player-release-review/v1", inventory=args.sha256.upper(),
                  observedUTC=dt.datetime.now(dt.timezone.utc).isoformat(), online=args.online, rows=rows)
    with args.output.open("x", encoding="utf8") as dest:
        json.dump(report, dest, indent=2)
        dest.write("\n")
    for row in rows:
        print(row["component"], row["result"], row["error"] or "")
    if any(r["result"] == "unknown" for r in rows):
        return 2
    return int(any(r["result"] == "review newer release" for r in rows))


if __name__ == "__main__":
    sys.exit(main())

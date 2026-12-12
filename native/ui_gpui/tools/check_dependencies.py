"""Create a local dependency inventory from a v2 GPUI build receipt.

python -B tools/check_dependencies.py --receipt build-Release.json --output inventory.json
Add --baseline previous.json to detect drift, --receipt-sha256 HEX to pin the
receipt, or --cargo-home CACHE to check locally available .crate archives.
The output path must be new. No files are installed, executed or downloaded.
Requires 64-bit Windows and Python 3.11+. Signature trust uses cached data only.
"""

import argparse
from collections import Counter
import ctypes as c
from ctypes import wintypes as w
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import sys
import tomllib
import uuid


def digest(file):
    with file.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest().upper()


def local(path):
    p = Path(path).absolute()
    if p.drive.startswith("\\") or c.windll.kernel32.GetDriveTypeW(str(p.anchor)) == 4:
        raise ValueError("Network paths are unsupported")
    return p


def relative(value):
    name = PurePosixPath(value.replace("\\", "/"))
    if not name.parts or name.is_absolute() or ".." in name.parts or ":" in str(name):
        raise ValueError(f"Invalid relative dependency path {name}")
    return name.as_posix()


class FileInfo(c.Structure):
    _fields_ = [("size", w.DWORD), ("path", w.LPCWSTR), ("file", w.HANDLE), ("subject", c.c_void_p)]


class TrustData(c.Structure):
    _fields_ = [
        ("size", w.DWORD), ("policy", c.c_void_p), ("client", c.c_void_p), ("ui", w.DWORD),
        ("revoke", w.DWORD), ("choice", w.DWORD), ("info", c.POINTER(FileInfo)),
        ("action", w.DWORD), ("state", w.HANDLE), ("url", w.LPCWSTR), ("flags", w.DWORD),
        ("context", w.DWORD), ("settings", c.c_void_p),
    ]


# Only read the documented leading fields while the trust provider owns them.
class CertContext(c.Structure):
    _fields_ = [("encoding", w.DWORD), ("der", c.c_void_p), ("length", w.DWORD)]


class ProviderCertificate(c.Structure):
    _fields_ = [("size", w.DWORD), ("certificate", c.POINTER(CertContext))]


def api(lib, name, result, *args):
    function = getattr(lib, name)
    function.restype, function.argtypes = result, list(args)
    return function


def signature(file):
    # WINTRUST_ACTION_GENERIC_VERIFY_V2 with WTD_UI_NONE,
    # WTD_CACHE_ONLY_URL_RETRIEVAL and WTD_REVOCATION_CHECK_NONE.
    trust = c.WinDLL("wintrust.dll", winmode=0x800)
    verify = api(trust, "WinVerifyTrust", w.LONG, w.HWND, c.c_void_p, c.POINTER(TrustData))
    action = c.create_string_buffer(uuid.UUID("00aac56b-cd44-11d0-8cc2-00c04fc295ee").bytes_le)
    info = FileInfo(c.sizeof(FileInfo), str(file), None, None)
    data = TrustData(size=c.sizeof(TrustData), ui=2, choice=1, info=c.pointer(info), action=1, flags=0x1010)
    try:
        code = verify(w.HWND(-1), action, c.byref(data)) & 0xffffffff
        status = {0: "trusted-offline", 0x800B0100: "unsigned", 0x80096010: "bad-digest"}.get(code, "unverified-offline")
        result = dict(status=status, result=f"0x{code:08X}")
        if data.state and status != "unsigned":
            provider = api(trust, "WTHelperProvDataFromStateData", c.c_void_p, w.HANDLE)(data.state)
            if provider:
                signer = api(trust, "WTHelperGetProvSignerFromChain", c.c_void_p, c.c_void_p, w.DWORD, w.BOOL, w.DWORD)
                chain = signer(provider, 0, False, 0)
                if chain:
                    get_cert = api(trust, "WTHelperGetProvCertFromChain", c.POINTER(ProviderCertificate), c.c_void_p, w.DWORD)
                    first = get_cert(chain, 0)
                    if first and first.contents.certificate:
                        certificate = first.contents.certificate
                        der = c.string_at(certificate.contents.der, certificate.contents.length)
                        result["signerCertificateSha256"] = hashlib.sha256(der).hexdigest().upper()
                        get_name = api(c.WinDLL("crypt32.dll", winmode=0x800), "CertGetNameStringW",
                                       w.DWORD, c.c_void_p, w.DWORD, w.DWORD, c.c_void_p, w.LPWSTR, w.DWORD)
                        name = c.create_unicode_buffer(1024)
                        if get_name(certificate, 4, 0, None, name, len(name)):
                            result["signer"] = name.value
        return result
    finally:
        if data.state:
            data.action = 2  # WTD_STATEACTION_CLOSE
            verify(w.HWND(-1), action, c.byref(data))


def version(file):
    lib = c.WinDLL("version.dll", winmode=0x800)
    size = api(lib, "GetFileVersionInfoSizeW", w.DWORD, w.LPCWSTR, c.c_void_p)(str(file), None)
    if not size:
        return None
    data = c.create_string_buffer(size)
    read = api(lib, "GetFileVersionInfoW", w.BOOL, w.LPCWSTR, w.DWORD, w.DWORD, c.c_void_p)
    if not read(str(file), 0, size, data):
        return None
    query = api(lib, "VerQueryValueW", w.BOOL, c.c_void_p, w.LPCWSTR, c.POINTER(c.c_void_p), c.POINTER(w.UINT))
    ptr, length = c.c_void_p(), w.UINT()
    result = {}
    if query(data, "\\", c.byref(ptr), c.byref(length)) and length.value >= 24:
        words = c.cast(ptr, c.POINTER(w.DWORD))
        result["numeric"] = ".".join(map(str, (words[2] >> 16, words[2] & 65535, words[3] >> 16, words[3] & 65535)))
    if query(data, "\\VarFileInfo\\Translation", c.byref(ptr), c.byref(length)) and length.value >= 4:
        lang, page = c.cast(ptr, c.POINTER(w.WORD))[:2]
        for key in ("FileVersion", "ProductVersion", "CompanyName"):
            path = f"\\StringFileInfo\\{lang:04x}{page:04x}\\{key}"
            if query(data, path, c.byref(ptr), c.byref(length)) and length.value:
                result[key] = c.wstring_at(ptr, length.value).rstrip("\0")
    return result or None


def compare(previous, current):
    changes = []
    for key in sorted(previous.keys() | current.keys()):
        if key not in previous:
            changes.append(dict(item=key, change="added"))
        elif key not in current:
            changes.append(dict(item=key, change="removed"))
        elif previous[key] != current[key]:
            before, after = previous[key], current[key]
            fields = {field: [before.get(field), after.get(field)] for field in sorted(before.keys() | after.keys())
                      if before.get(field) != after.get(field)}
            changes.append(dict(item=key, change="modified", fields=fields))
    return changes


def inventory(args, report):
    receipt = local(args.receipt)
    receipt_hash = digest(receipt)
    if args.receipt_sha256 and receipt_hash != args.receipt_sha256.upper():
        raise ValueError("Build receipt SHA-256 mismatch")
    build = json.loads(receipt.read_text("utf-8-sig"))
    if build.get("sourceIdVersion") != 2 or not build.get("materials", {}).get("runtimeFiles"):
        raise ValueError("Use the repaired player's version 2 build receipt")
    report.update(receiptSha256=receipt_hash, sourceId=build["sourceId"], shellSha256=build["shellSha256"],
                  bridgeSha256=build["bridgeSha256"], workerSha256=build["workerSha256"])
    items, issues = report["items"], report["issues"]
    details = build["materials"]
    cache = local(args.cargo_home) / "registry/cache" if args.cargo_home else None
    if cache and not cache.is_dir():
        raise ValueError("Expected a populated registry/cache inside --cargo-home")
    items["toolchain"] = {k: details[k] for k in ("clang", "cargo", "rustc", "target", "runtimeReceiptSha256")}
    items["gpui"] = {"revision": build["gpuiRevision"]}
    full = local(build["cache"])
    runtime = full / "runtimes"
    if not os.path.samefile(runtime, local(details["runtimeTarget"])):
        raise ValueError("The runtime junction points to a different source")
    binaries = {}

    def record(key, file, expected=None, length=None):
        if key in items:
            raise ValueError(f"Duplicate inventory item {key}")
        if not file.is_file() or file.is_symlink():
            issues.append(f"Missing or linked file {key}")
            return False
        actual = digest(file)
        entry = items[key] = dict(sha256=actual, bytes=file.stat().st_size)
        if (expected and expected.upper() != actual) or (length is not None and entry["bytes"] != length):
            issues.append(f"Content differs from receipt for {key}")
            return False
        if file.suffix.lower() in {".exe", ".dll", ".ax"}:
            if actual not in binaries:
                binaries[actual] = dict(version=version(file), signature=signature(file))
            entry.update(binaries[actual])
            if entry["signature"]["status"] == "bad-digest":
                issues.append(f"Invalid signature digest for {key}")
        return True

    def examine_tree(label, folder, expected):
        found = set()
        for parent, dirs, files in os.walk(folder, onerror=lambda err: issues.append(f"Inventory failed at {label} ({err.errno})")):
            for name in dirs[:]:
                child = Path(parent) / name
                if child.lstat().st_file_attributes & 0x400:
                    issues.append(f"Unexpected link {label}/{child.relative_to(folder).as_posix()}")
                    dirs.remove(name)
            for name in files:
                file = Path(parent) / name
                path = file.relative_to(folder).as_posix()
                found.add(path)
                if path not in expected:
                    issues.append(f"Unexpected file {label}/{path}")
                    continue
                sha, size = expected[path]
                record(f"{label}/{path}", file, sha, size)
        issues.extend(f"Missing file {label}/{path}" for path in sorted(expected.keys() - found))

    runtime_files = {}
    for row in details["runtimeFiles"]:
        path = relative(row["relativePath"])
        if not path.startswith("runtimes/") or path[9:] in runtime_files:
            raise ValueError(f"Invalid runtime file name {path}")
        runtime_files[path[9:]] = (row["Hash"], row["Length"])
    for path, pinned in (("mpc-hc-x64/MPCVR/MpcVideoRenderer64.ax", build["mpcSha"]),
                         ("vlc-x64/plugins/video_output/libdirect3d11_plugin.dll", build["vlcSha"])):
        if path not in runtime_files or runtime_files[path][0] != pinned:
            raise ValueError(f"Renderer hash disagrees with materials for {path}")
    examine_tree("full/runtimes", runtime, runtime_files)
    outputs = {
        "MediaPlayer.GPUI.exe": (build["shellSha256"], None),
        "MediaPlayer.PlaybackBridge.dll": (build["bridgeSha256"], None),
        "MediaPlayer.VlcWorker.exe": (build["workerSha256"], None),
        "libMediaPlayer.PlaybackBridge.dll.a": (build["importLibrarySha256"], None),
    }
    package = build.get("componentPackage")
    if package:
        manifest = local(package["manifest"])
        if digest(manifest) != package["manifestSha256"]:
            raise ValueError("Inconsistent component manifest")
        data = json.loads(manifest.read_text("utf-8-sig"))
        component = {relative(f["path"]): (f["sha256"], f["length"]) for f in data["files"]}
        if len(component) != len(data["files"]):
            raise ValueError("Duplicate component input")
        component["Launch Media Player.cmd"] = (data["launcherSha256"], None)
        component["component-manifest.json"] = (package["manifestSha256"], None)
        examine_tree("mpc-components", local(package["root"]), component)
        outputs.update({path.removeprefix("artifacts/native-gpui/"): pin for path, pin in component.items()
                        if path.startswith("artifacts/native-gpui/reference-assets/")})
    else:
        for leaf in ("MediaPlayerIcons.ttf", "MediaPlayerAppList.png", "HomeGradient.png"):
            outputs["reference-assets/" + leaf] = (None, None)
    examine_tree("full/artifacts/native-gpui", full / "artifacts/native-gpui", outputs)

    locks = set()
    for row in build["inputHashes"]:
        path = relative(row["relativePath"])
        if not (path.endswith(("/Cargo.lock", "/Cargo.toml", "/player.patch")) or
                path.startswith(("zed/", "generated/", "upstream/"))):
            continue
        file = local(row["Path"])
        if not record("build/" + path, file, row["Hash"], row["Length"]) or not path.endswith("/Cargo.lock"):
            continue
        locks.add(path)
        for package in tomllib.loads(file.read_text("utf8"))["package"]:
            name, version_text = package["name"], package["version"]
            if not re.fullmatch(r"[\w-]+", name) or not re.fullmatch(r"[\w.+-]+", version_text):
                raise ValueError("Invalid lockfile package identifier")
            source = package.get("source", "workspace-or-local-path")
            key = f"cargo/{path}/{name}@{version_text} [{source}]"
            if key in items:
                raise ValueError(f"Duplicate lockfile entry {key}")
            entry = items[key] = dict(version=version_text, source=source, checksum=package.get("checksum"))
            if source.startswith("registry+") and not entry["checksum"]:
                issues.append(f"Missing registry checksum for {key}")
            if cache and entry["checksum"]:
                archives = list(cache.glob(f"*/{name}-{version_text}.crate"))
                entry["archive"] = "not-cached" if not archives else "matching"
                if any(digest(a) != entry["checksum"].upper() for a in archives):
                    entry["archive"] = "mismatch"
                    issues.append(f"Local Cargo archive differs from lockfile for {key}")
    if locks != {"native/ui_gpui/Cargo.lock", "native/playback_client/Cargo.lock"}:
        issues.append("Expected verified GPUI and playback client lockfiles")
    if digest(receipt) != receipt_hash:
        issues.append("Build receipt changed during inventory")
    report["summary"] = {
        "nativeRuntimeFiles": len(runtime_files),
        "distinctBinaries": len(binaries),
        "signaturesByDistinctBinary": dict(Counter(v["signature"]["status"] for v in binaries.values())),
        "lockedPackages": {lock: sum(key.startswith("cargo/" + lock + "/") for key in items) for lock in sorted(locks)},
        "cargoArchiveChecks": dict(Counter(v["archive"] for v in items.values() if "archive" in v)),
    }
    report["engineVersions"] = {
        Path(key).name: (value.get("version") or {}).get("FileVersion")
        for key, value in items.items() if key.startswith("full/") and
        Path(key).name in {"libvlc.dll", "libvlccore.dll", "mpc-hc64.exe", "LAVAudio.ax", "LAVVideo.ax",
                           "LAVSplitter.ax", "MpcVideoRenderer64.ax", "MediaInfo.dll", "MediaPlayer.VlcWorker.exe"}
    }
    if args.baseline:
        previous = local(args.baseline)
        old = json.loads(previous.read_text("utf-8-sig"))
        if old.get("schema") != report["schema"] or old.get("status") not in ("matched", "drift") or old.get("issues") or not old.get("items"):
            raise ValueError("Baseline must be a complete matching inventory with no integrity issues")
        if bool(old["summary"]["cargoArchiveChecks"]) != bool(cache):
            raise ValueError("Use the same --cargo-home verification mode as the baseline")
        report["baselineSha256"] = digest(previous)
        report["changes"] = compare(old["items"], items)
        report["summary"]["changes"] = len(report["changes"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--receipt", type=Path, required=True)
    parser.add_argument("--receipt-sha256")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--cargo-home", type=Path)
    args = parser.parse_args()
    if sys.platform != "win32" or c.sizeof(c.c_void_p) != 8:
        parser.error("Run on 64-bit Windows")
    report = dict(schema="player-dependencies/v1", toolSha256=digest(Path(__file__)), items={}, issues=[],
                  scope="Receipt and optional local baseline only. No public release check. Cached Authenticode trust without revocation checks. Unsigned and offline-unverified are reported separately.")
    with local(args.output).open("x", encoding="utf8") as out:
        try:
            inventory(args, report)
        except Exception as exc:
            report["issues"].append(str(exc))
        report["status"] = "failed" if report["issues"] else "drift" if report.get("changes") else "matched"
        json.dump(report, out, indent=2, sort_keys=True)
    print(report["status"], report.get("summary", {}))
    for issue in report["issues"]:
        print(issue, file=sys.stderr)
    return {"matched": 0, "failed": 1, "drift": 2}[report["status"]]


if __name__ == "__main__":
    raise SystemExit(main())

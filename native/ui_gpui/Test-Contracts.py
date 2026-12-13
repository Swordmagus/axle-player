"""Run headless Windows contracts. Use a fresh output directory for every attempt.

python -B Test-Contracts.py --scope manifest --output inventory
python -B Test-Contracts.py --scope contracts --receipt build-Release.json --output contracts
python -B Test-Contracts.py --scope all --receipt build-Release.json --build-root build-cache --output all
Add --component-only to test the separately staged MPC package. Run desktop and
performance jobs separately. They are classified but never launched here.
"""
from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
NATIVE = HERE.parent
MANIFEST = HERE / "Test-Suites.json"
TARGET = "x86_64-pc-windows-gnullvm"
RUST_TEST = re.compile(r"(?m)^\s*#\[test\]")


def sha(path):
    with Path(path).open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest().upper()


def discover():
    paths = set()
    for folder in (NATIVE / "tests", HERE / "tests", NATIVE / "playback_client/tests"):
        paths.update(p for p in folder.rglob("*") if p.suffix in {".cpp", ".py", ".cs", ".ps1", ".rs"})
    for crate in (HERE, NATIVE / "playback_client"):
        paths.update(crate.glob("Test-*.ps1"))
        paths.update(p for p in (crate / "src").rglob("*.rs") if RUST_TEST.search(p.read_text("utf8")))
    return {p.relative_to(NATIVE).as_posix() for p in paths}


def classify(groups, found):
    owners = Counter(path for group in groups for path in group["files"])
    duplicate = sorted(p for p, n in owners.items() if n > 1)
    unknown, missing = sorted(found - owners.keys()), sorted(owners.keys() - found)
    if unknown or missing or duplicate:
        raise ValueError(f"Unclassified {unknown}, missing {missing}, multiple owners {duplicate}")
    if len(set(g["name"] for g in groups)) != len(groups) or any(not g["files"] for g in groups):
        raise ValueError("Duplicate or empty test group")


def cpp_count(name, text):
    if name == "control_acknowledgement_test":
        result = json.loads(text)
        if not result["pass"] or not all(c["pass"] for c in result["checks"]):
            raise ValueError("Failed control checks")
        return len(result["checks"]), "checks"
    summary = re.search(r"(\d+) (?:passed,? 0 failed|playback time cases passed|checks, 0 failures)", text)
    if not summary:
        summary = re.search(r"PASS checks=(\d+)", text)
    if summary:
        return int(summary[1]), "checks"
    # Several legacy programs emit just one success line. Do not claim an
    # assertion count when the executable only confirms the program result.
    if re.search(r"(?m)^PASS |checks passed\s*$", text):
        return 1, "program"
    raise ValueError(f"No recognized result for {name}")


def rust_count(group, text):
    checks = re.findall(r"test result: ok\. (\d+) passed; 0 failed; (\d+) ignored; 0 measured; 0 filtered out", text)
    passed = sum(int(p) for p, _ in checks)
    ignored = sum(int(i) for _, i in checks)
    declared = sum(len(RUST_TEST.findall((NATIVE / p).read_text("utf8"))) for p in group["files"] if p.endswith(".rs"))
    allowed = group.get("allowedIgnored", [])
    if not checks or any(not int(p) for p, _ in checks) or ignored != len(allowed) or passed + ignored != declared:
        raise ValueError(f"Rust coverage mismatch. Declared {declared}, passed {passed}, ignored {ignored}")
    for helper in allowed:
        if f"test {helper} ... ignored" not in text:
            raise ValueError(f"Unexpected ignored test. Expected {helper}")
    return passed, "tests"


def run_cpp(source, folder, clang, execute, shared, bdj=None):
    name = source.stem
    exe = folder / f"{name}.exe"
    flags = ["-std=c++20", "-O1", "-static", "-DUNICODE", "-D_UNICODE", "-fms-extensions",
             "-D_WIN32_WINNT=0x0A00", "-DWINVER=0x0A00", "-DNTDDI_VERSION=0x0A00000B"]
    sources, args = [source], []
    if name == "bdj_worker_tests":
        if not bdj or not bdj.is_dir():
            raise FileNotFoundError("A full menu-capable release with the pinned bdj directory is required")
        flags.extend(["-municode", "-I", NATIVE / "src"])
        args.append(bdj)
    if name in ("scrub_preview_test", "library_tests"):
        flags.append("-municode")
        args.append(folder)
    if name.startswith("controller_"):
        sources.append(NATIVE / "src/playback_controller.cpp")
    if name.startswith("directshow_"):
        if shared is None:
            raise FileNotFoundError("Use --shared-project with the read-only upstream LAV headers")
        flags.extend(["-DFLUENTMEDIA_DIRECTSHOW_TEST_HOOKS", "-I", shared / "native/src"])
        sources.append(NATIVE / "src/directshow_backend.cpp")
    if name == "directshow_admission_tests":
        srt = folder / "external.srt"
        srt.write_text("1\n00:00:00,000 --> 00:00:01,000\nexternal\n\n", encoding="utf8")
        args.append(srt.name)
    libs = ["-lstrmiids", "-lole32", "-loleaut32", "-luuid", "-luser32", "-lgdi32", "-lversion",
            "-lwindowscodecs", "-lshlwapi", "-lshell32", "-ladvapi32", "-ldwmapi"]
    execute("compile", [clang, *flags, *sources, *libs, "-o", exe])
    return cpp_count(name, execute("test", [exe, *args]))


def run_python(source, folder, clang, execute, bridge):
    py = [sys.executable, "-B"]
    if source.name == "test_bug_report.py":
        text = execute("test", [*py, "-m", "unittest", "discover", "-s", source.parent, "-p", source.name, "-v"])
        return int(re.search(r"Ran (\d+) tests?", text)[1]), "tests"
    if source.name == "test_source_diagnostics.py":
        execute("test", [*py, source, folder / "watch", "--clang", clang])
        return json.loads((folder / "watch/result.json").read_text())["compiler_checks"], "compiler checks"
    if source.name == "VerifyProfileSafety.py":
        execute("test", [*py, source, bridge, sha(bridge), folder / "profiles"])
        result, = (folder / "profiles").glob("profile-check-*/results.json")
        report = json.loads(result.read_text())
        if report["failures"] or not all(report["checks"].values()):
            raise ValueError("Profile checks failed")
        return len(report["checks"]), "checks"
    raise ValueError(f"No Python runner for {source}")


def run_rust(group, folder, llvm, execute, build, binary, runtime, cache):
    app = group["runner"] == "application"
    if app and (not cache or build["configuration"] != "Release"):
        raise FileNotFoundError("GPUI tests require --build-root for the matching offline Release build")
    crate = cache / "native/ui_gpui" if app else NATIVE / "playback_client"
    toolchain = Path(subprocess.check_output(["rustc", "--print", "sysroot"], text=True).strip())
    env = {
        "CARGO_TARGET_DIR": (cache if app else folder) / "target",
        "CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER": llvm / "x86_64-w64-mingw32-clang.exe",
        "LIBRARY_PATH": toolchain / "lib/rustlib/x86_64-pc-windows-gnu/lib/self-contained",
        "MEDIA_PLAYER_SOURCE_ID": build["sourceId"], "MEDIA_PLAYER_TEST_ROOT": folder,
        "MEDIA_PLAYER_BRIDGE_DIR": binary, "MEDIA_PLAYER_NATIVE_DIR": NATIVE, "CXX": llvm / "clang++.exe",
        "MEDIA_PLAYER_DIAGNOSTIC_RUNTIME": runtime,
        "PATH": os.pathsep.join([str(binary), str(llvm), os.environ["PATH"]]),
    }
    if app:
        env["CARGO_HOME"] = cache / "cargo-home"
        env["GPUI_FXC_PATH"] = build["materials"]["shaderCompiler"]
        for source in [HERE / "Cargo.toml", HERE / "Cargo.lock", *(HERE / "src").rglob("*.rs")]:
            if sha(source) != sha(crate / source.relative_to(HERE)):
                raise ValueError(f"Staged GPUI source differs from {source}")
        selector = ["--bin", "media-player-gpui"]
    else:
        env["RUSTFLAGS"] = "-C link-self-contained=no"
        selector = ["--tests"]
    text = execute("test", ["cargo", "test", "--release", "--locked", "--offline", "--target", TARGET,
                             "--manifest-path", crate / "Cargo.toml", *selector, "--", "--test-threads=1"], env)
    return rust_count(group, text)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scope", choices=("manifest", "native", "contracts", "application", "all"), default="contracts")
    parser.add_argument("--receipt", type=Path)
    parser.add_argument("--build-root", type=Path)
    parser.add_argument("--shared-project", type=Path, help="Project containing upstream/mpc-hc and native/src")
    parser.add_argument("--component-only", action="store_true")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--llvm", type=Path, default=Path("C:/Langs/C++/LLVM-MinGW/bin"))
    args = parser.parse_args()
    shared = args.shared_project or next((p for p in NATIVE.parents if (p / "upstream/mpc-hc").is_dir()), None)
    if shared:
        shared = shared.resolve()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    groups = json.loads(MANIFEST.read_text())["groups"]
    found = discover()
    selected = {"manifest": set(), "native": {"cpp"}, "contracts": {"cpp", "python", "client"},
                "application": {"application"}, "all": {"cpp", "python", "client", "application", "bdj", "rust-standalone"}}[args.scope]
    report = dict(scope=args.scope, status="incomplete", groups={}, manifest=sha(MANIFEST), driver=sha(__file__),
                  discovered=sorted(found), inputs={}, results=[])
    def save():
        (out / "result.json").write_text(json.dumps(report, indent=2), encoding="utf8")

    def pin(path, expected=None):
        actual = sha(path)
        if expected and actual != expected.upper():
            raise ValueError(f"Hash mismatch for {path}")
        report["inputs"][str(path)] = actual

    build, bridge, binary, runtime = {}, None, None, None
    edition = "mpc-components" if args.component_only else "full"
    try:
        classify(groups, found)
        for group in groups:
            if group["runner"] in selected:
                for path in group["files"]:
                    pin(NATIVE / path)
        if "cpp" in selected:
            for path in [*(NATIVE / "src").glob("*.h"), NATIVE / "src/playback_controller.cpp", NATIVE / "src/directshow_backend.cpp"]:
                pin(path)
        if selected - {"cpp"}:
            if not args.receipt:
                raise FileNotFoundError("A verified --receipt is required")
            pin(args.receipt)
            build = json.loads(args.receipt.read_text("utf-8-sig"))
            shell = Path(build["shell"])
            runtime = Path(build["cache"])
            binary = shell.parent
            if args.component_only:
                shell = Path(build["componentPackage"]["shell"])
                runtime = Path(build["componentPackage"]["root"])
            else:
                edition = build.get("edition", "full" if build.get("worker") else "mpc-components")
            bridge = shell.with_name("MediaPlayer.PlaybackBridge.dll")
            pin(shell, build["shellSha256"])
            pin(bridge, build["bridgeSha256"])
            pin(binary / "libMediaPlayer.PlaybackBridge.dll.a", build.get("importLibrarySha256"))
            if binary != shell.parent:
                # Cargo resolves the import library and actual DLL side by side.
                binary = out / "component-abi"
                binary.mkdir()
                for source in [bridge, Path(build["shell"]).with_name("libMediaPlayer.PlaybackBridge.dll.a")]:
                    pin(shutil.copyfile(source, binary / source.name), sha(source))
            for record in build["inputHashes"]:
                pin(record["Path"], record["Hash"])
        report["edition"] = edition
        for group in groups:
            state = "unsupported" if edition not in group["editions"] else "not-requested"
            if state != "unsupported" and group["runner"] in selected:
                state = "pending"
            report["groups"][group["name"]] = state
        save()
        for group in groups:
            name, runner = group["name"], group["runner"]
            if report["groups"][name] != "pending":
                continue
            state = "passed"
            cases = [NATIVE / file for file in group["files"]] if runner in {"cpp", "python", "bdj", "rust-standalone"} else [None]
            for source in cases:
                case = source.stem if source else name
                folder = out / case
                folder.mkdir()
                row = dict(group=name, case=case, status="running", logs=[])
                report["results"].append(row)
                save()

                def execute(label, command, extras=None):
                    log = folder / (label + ".log")
                    env = dict(os.environ, TMP=str(folder), TEMP=str(folder))
                    env.pop("CARGO_ENCODED_RUSTFLAGS", None)
                    env.pop("RUSTFLAGS", None)
                    env.update({k: str(v) for k, v in (extras or {}).items()})
                    with log.open("wb") as stream:
                        result = subprocess.run(command, cwd=folder, env=env, timeout=360, stdout=stream, stderr=subprocess.STDOUT)
                    row["logs"].append(dict(path=str(log), sha256=sha(log), exit=result.returncode))
                    result.check_returncode()
                    return log.read_text("utf8", errors="replace")

                try:
                    llvm = args.llvm.resolve()
                    if runner in ("cpp", "bdj"):
                        bdj = None
                        if runner == "bdj":
                            pin(NATIVE / "src/vlc_worker.cpp")
                            bdj = runtime.parent / "bdj"
                        count, unit = run_cpp(source, folder, llvm / "clang++.exe", execute, shared, bdj)
                    elif runner == "rust-standalone":
                        pin(HERE / "src/source_route/pending.rs")
                        exe = folder / "delayed_route.exe"
                        execute("compile", ["rustc", "--edition=2024", "--test", source,
                                           "--target", TARGET, "-C", "link-self-contained=no",
                                           "-C", f"linker={llvm / 'x86_64-w64-mingw32-clang.exe'}", "-o", exe])
                        text = execute("test", [exe, "--test-threads=1"])
                        group_with_scheduler = dict(group, files=group["files"] + ["ui_gpui/src/source_route/pending.rs"])
                        count, unit = rust_count(group_with_scheduler, text)
                    elif runner == "python":
                        count, unit = run_python(source, folder, llvm / "clang++.exe", execute, bridge)
                    else:
                        cache = args.build_root.resolve() if args.build_root else None
                        count, unit = run_rust(group, folder, llvm, execute, build, binary, runtime, cache)
                        row["ignored"] = group.get("allowedIgnored", [])
                    if count <= 0:
                        raise ValueError("Suite returned zero checks")
                    row.update(status="passed", count=count, unit=unit)
                except Exception as exc:
                    state = "unavailable" if isinstance(exc, FileNotFoundError) else "failed"
                    row.update(status=state, error=str(exc))
                print(case, row["status"], row.get("count", ""), row.get("unit", ""), flush=True)
                save()
            report["groups"][name] = state
        for path, digest in report["inputs"].items():
            if digest != sha(path):
                raise ValueError(f"Input changed during verification {path}")
        if selected and (not report["results"] or any(r["status"] != "passed" for r in report["results"])):
            raise ValueError("Required contract cases failed or were unavailable")
        report["status"] = "manifest-only" if not selected else "passed"
    except Exception as exc:
        report.update(status="failed", error=str(exc))
        raise
    finally:
        save()
        print("Coverage", report["groups"], flush=True)


if __name__ == "__main__":
    main()

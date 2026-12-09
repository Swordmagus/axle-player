"""Run the real source watcher through clean, unchanged, invalid and recovered scans."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="a new private directory for this test")
    parser.add_argument("--clang", default="clang++")
    args = parser.parse_args()
    root = args.output.resolve()
    root.mkdir(parents=True, exist_ok=False)
    native = root / "native"
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
    from types import SimpleNamespace
    from source_diagnostics import Checks
    shared = root / "shared"
    cache = shared / "artifacts/cache"
    paths = Checks(SimpleNamespace(native=native, shared=shared, cache=cache, clang=args.clang), root/"scratch", None)
    assert paths.name(native/"src/../../upstream/LAVVideoSettings.h") == "upstream/LAVVideoSettings.h"
    assert paths.name("native/src/../../upstream/LAVVideoSettings.h") == "upstream/LAVVideoSettings.h"
    assert paths.name(cache/"lib/header.h") == "cached-build/lib/header.h"
    assert paths.name(shared/"upstream/include/header.h") == "upstream/include/header.h"
    assert paths.name("src/lib.rs") == "src/lib.rs"
    assert paths.name(root/"scratch/gpui_windows/src/video_plane.rs") == "native/ui_gpui/gpui_windows/video_plane.rs"
    cpp = native / "src/watch_example.cpp"
    rust = native / "playback_client/src/lib.rs"
    cpp.parent.mkdir(parents=True)
    rust.parent.mkdir(parents=True)
    good_cpp = "int checked_value() {\n    return 7;\n}\n"
    good_rust = "pub fn checked_value() -> u32 {\n    7\n}\n"
    cpp.write_text(good_cpp)
    rust.write_text(good_rust)
    report = root / "report"
    log = root / "actual-build.log"
    log.touch()
    driver = Path(__file__).resolve().parents[1] / "tools/source_diagnostics.py"
    rust_checker = driver.with_name("source_rust_check.py")
    driver_hash = hashlib.sha256(driver.read_bytes()).hexdigest()
    rust_checker_hash = hashlib.sha256(rust_checker.read_bytes()).hexdigest()
    command = [sys.executable, "-B", str(driver), "--native", str(native), "--shared", str(root),
               "--cache", str(root / "cache"), "--reports", str(report), "--scans", "4",
               "--build-log", str(log), "--clang", args.clang]
    process = subprocess.Popen(command)

    def read():
        records = []
        for path in report.glob("source-watch-*.jsonl"):
            for line in path.read_bytes().splitlines():
                try:
                    records.append(json.loads(line))
                except json.JSONDecodeError:
                    pass  # the writer may still be appending this last record
        return sorted(records, key=lambda e: e["sequence"])

    def wait(check):
        until = time.monotonic() + 18
        while time.monotonic() < until:
            events = read()
            if check(events):
                return events
            if process.poll() is not None:
                break
            time.sleep(.1)
        raise AssertionError("Expected watcher observation missing; inspect " + str(report))

    try:
        wait(lambda es: sum(e["event"] == "check_finished" and e["evidence"]["exit_code"] == 0 for e in es) == 2)
        idle = wait(lambda es: sum(e["event"] == "source_scan" for e in es) == 2)
        assert sum(e["event"] == "check_started" for e in idle) == 2
        assert [e for e in idle if e["event"] == "source_scan"][-1]["evidence"]["changed"] == 0
        # Produce an actual linker failure as an independent build, in addition
        # to the two compiler failures the source watcher is about to discover.
        link = root / "fail_link.cpp"
        link.write_text("extern int watch_missing_link();\nint main() { return watch_missing_link(); }\n")
        rejected = subprocess.run([args.clang, str(link), "-o", str(root / "link.exe")], capture_output=True)
        assert rejected.returncode != 0
        with log.open("ab") as output:
            output.write(rejected.stdout + rejected.stderr)
        cpp.write_text(good_cpp.replace("return 7", "return watch_missing_cpp"))
        rust.write_text(good_rust.replace("    7", '    "watch_missing_rust"'))
        broken = wait(lambda es: sum(e["event"] == "check_finished" and e["evidence"]["exit_code"] != 0 for e in es) == 2)
        errors = [e for e in broken if e["event"] == "diagnostic" and e["severity"] == "error"]
        assert any(e["origin"] == "clang" and e["source"] == "native/src/watch_example.cpp" and e["line"] == 2
                   and e["column"] > 0 and "watch_missing_cpp" in e["cause"] for e in errors)
        assert any(e["origin"] == "rustc" and e["source"] == "native/playback_client/src/lib.rs" and e["line"] == 2
                   and e["compiler_code"] == "E0308" and "u32" in e["cause"] for e in errors)
        assert any(e["origin"] == "build-log" and "watch_missing_link" in e["cause"] and e["source_build"] is None for e in errors)
        cpp.write_text(good_cpp)
        rust.write_text(good_rust)
        assert process.wait(timeout=18) == 0
        complete = read()
        scans = [e for e in complete if e["event"] == "source_scan"]
        assert len(scans) == 4 and [e["evidence"]["changed"] for e in scans] == [2, 0, 2, 2]
        assert [e["sequence"] for e in complete] == list(range(1, len(complete) + 1))
        assert [e["source_build"] for e in scans][0] == scans[-1]["source_build"]
        finished = [e for e in complete if e["event"] == "check_finished"]
        assert [e["evidence"]["exit_code"] == 0 for e in finished] == [True, True, False, False, True, True]
        assert hashlib.sha256(driver.read_bytes()).hexdigest() == driver_hash
        assert hashlib.sha256(rust_checker.read_bytes()).hexdigest() == rust_checker_hash
        proof = dict(passed=True, records=len(complete), compiler_checks=len(finished),
                     scan_elapsed_ms=[e["elapsed_ms"] for e in scans], error_count=len(errors),
                     driver_sha256=driver_hash, rust_checker_sha256=rust_checker_hash)
        (root / "result.json").write_text(json.dumps(proof, indent=2))
        print(json.dumps(proof))
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=5)


if __name__ == "__main__":
    main()

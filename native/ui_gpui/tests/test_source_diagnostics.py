"""Run the real source watcher through clean, unchanged, invalid and recovered scans."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest


TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))


def resolve_clang(requested: str | None = None) -> str:
    if requested:
        return requested
    found = shutil.which("clang++")
    if found:
        return found
    default_mingw = Path("C:/Langs/C++/LLVM-MinGW/bin/clang++.exe")
    if default_mingw.is_file():
        return str(default_mingw)
    return "clang++"


def run_source_watcher_scenario(root: Path, clang: str) -> dict:
    root = root.resolve()
    root.mkdir(parents=True, exist_ok=False)
    native = root / "native"
    cpp = native / "src/watch_example.cpp"
    rust = native / "playback_client/src/lib.rs"
    cpp.parent.mkdir(parents=True)
    rust.parent.mkdir(parents=True)
    good_cpp = "int checked_value() {\n    return 7;\n}\n"
    good_rust = "pub fn checked_value() -> u32 {\n    7\n}\n"
    cpp.write_text(good_cpp, encoding="utf-8")
    rust.write_text(good_rust, encoding="utf-8")
    report = root / "report"
    log = root / "actual-build.log"
    log.touch()
    driver = TOOLS_DIR / "source_diagnostics.py"
    rust_checker = driver.with_name("source_rust_check.py")
    driver_hash = hashlib.sha256(driver.read_bytes()).hexdigest()
    rust_checker_hash = hashlib.sha256(rust_checker.read_bytes()).hexdigest()
    command = [
        sys.executable,
        "-B",
        str(driver),
        "--native",
        str(native),
        "--shared",
        str(root),
        "--cache",
        str(root / "cache"),
        "--reports",
        str(report),
        "--scans",
        "4",
        "--build-log",
        str(log),
        "--clang",
        clang,
    ]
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
            time.sleep(0.1)
        raise AssertionError("Expected watcher observation missing; inspect " + str(report))

    try:
        wait(
            lambda es: sum(
                e["event"] == "check_finished" and e["evidence"]["exit_code"] == 0
                for e in es
            )
            == 2
        )
        idle = wait(lambda es: sum(e["event"] == "source_scan" for e in es) == 2)
        if sum(e["event"] == "check_started" for e in idle) != 2:
            raise AssertionError("Expected 2 check_started events during clean + idle scans")
        if [e for e in idle if e["event"] == "source_scan"][-1]["evidence"]["changed"] != 0:
            raise AssertionError("Expected second scan to observe 0 changed files")

        # Produce an actual linker failure as an independent build, in addition
        # to the two compiler failures the source watcher is about to discover.
        link = root / "fail_link.cpp"
        link.write_text(
            "extern int watch_missing_link();\nint main() { return watch_missing_link(); }\n",
            encoding="utf-8",
        )
        rejected = subprocess.run(
            [clang, str(link), "-o", str(root / "link.exe")],
            capture_output=True,
        )
        if rejected.returncode == 0:
            raise AssertionError("Expected synthetic linker test to fail")
        with log.open("ab") as output:
            output.write(rejected.stdout + rejected.stderr)
        cpp.write_text(
            good_cpp.replace("return 7", "return watch_missing_cpp"), encoding="utf-8"
        )
        rust.write_text(
            good_rust.replace("    7", '    "watch_missing_rust"'), encoding="utf-8"
        )
        broken = wait(
            lambda es: sum(
                e["event"] == "check_finished" and e["evidence"]["exit_code"] != 0
                for e in es
            )
            == 2
        )
        errors = [
            e
            for e in broken
            if e["event"] == "diagnostic" and e["severity"] == "error"
        ]
        if not any(
            e["origin"] == "clang"
            and e["source"] == "native/src/watch_example.cpp"
            and e["line"] == 2
            and e["column"] > 0
            and "watch_missing_cpp" in e["cause"]
            for e in errors
        ):
            raise AssertionError("Missing expected clang diagnostic")
        if not any(
            e["origin"] == "rustc"
            and e["source"] == "native/playback_client/src/lib.rs"
            and e["line"] == 2
            and e["compiler_code"] == "E0308"
            and "u32" in e["cause"]
            for e in errors
        ):
            raise AssertionError("Missing expected rustc E0308 diagnostic")
        if not any(
            e["origin"] == "build-log"
            and "watch_missing_link" in e["cause"]
            and e["source_build"] is None
            for e in errors
        ):
            raise AssertionError("Missing expected build-log linker diagnostic")

        cpp.write_text(good_cpp, encoding="utf-8")
        rust.write_text(good_rust, encoding="utf-8")
        if process.wait(timeout=18) != 0:
            raise AssertionError("Source watcher did not exit cleanly after recovery")
        complete = read()
        scans = [e for e in complete if e["event"] == "source_scan"]
        if len(scans) != 4 or [e["evidence"]["changed"] for e in scans] != [2, 0, 2, 2]:
            raise AssertionError(f"Unexpected scan change sequence: {scans}")
        if [e["sequence"] for e in complete] != list(range(1, len(complete) + 1)):
            raise AssertionError("Diagnostic sequence numbers are not contiguous")
        if [e["source_build"] for e in scans][0] != scans[-1]["source_build"]:
            raise AssertionError("Recovered source build identity did not match clean baseline")
        finished = [e for e in complete if e["event"] == "check_finished"]
        if [e["evidence"]["exit_code"] == 0 for e in finished] != [
            True,
            True,
            False,
            False,
            True,
            True,
        ]:
            raise AssertionError("Unexpected check_finished exit code sequence")
        if hashlib.sha256(driver.read_bytes()).hexdigest() != driver_hash:
            raise AssertionError("source_diagnostics.py changed during run")
        if hashlib.sha256(rust_checker.read_bytes()).hexdigest() != rust_checker_hash:
            raise AssertionError("source_rust_check.py changed during run")

        proof = dict(
            passed=True,
            records=len(complete),
            compiler_checks=len(finished),
            scan_elapsed_ms=[e["elapsed_ms"] for e in scans],
            error_count=len(errors),
            driver_sha256=driver_hash,
            rust_checker_sha256=rust_checker_hash,
        )
        (root / "result.json").write_text(json.dumps(proof, indent=2), encoding="utf-8")
        return proof
    finally:
        if process.poll() is None:
            process.terminate()
            process.wait(timeout=5)


class SourceDiagnosticsPathTests(unittest.TestCase):
    def test_relative_and_cached_paths_normalize_consistently(self):
        from types import SimpleNamespace
        from source_diagnostics import Checks

        with tempfile.TemporaryDirectory(prefix="source-diag-paths-") as tmp:
            root = Path(tmp)
            native = root / "native"
            shared = root / "shared"
            cache = shared / "artifacts/cache"
            paths = Checks(
                SimpleNamespace(
                    native=native,
                    shared=shared,
                    cache=cache,
                    clang=resolve_clang(),
                ),
                root / "scratch",
                None,
            )
            self.assertEqual(
                paths.name(native / "src/../../upstream/LAVVideoSettings.h"),
                "upstream/LAVVideoSettings.h",
            )
            self.assertEqual(
                paths.name("native/src/../../upstream/LAVVideoSettings.h"),
                "upstream/LAVVideoSettings.h",
            )
            self.assertEqual(
                paths.name(cache / "lib/header.h"), "cached-build/lib/header.h"
            )
            self.assertEqual(
                paths.name(shared / "upstream/include/header.h"),
                "upstream/include/header.h",
            )
            self.assertEqual(paths.name("src/lib.rs"), "src/lib.rs")
            self.assertEqual(
                paths.name(root / "scratch/gpui_windows/src/video_plane.rs"),
                "native/ui_gpui/gpui_windows/video_plane.rs",
            )


class SourceDiagnosticsWatcherTests(unittest.TestCase):
    def test_watcher_handles_clean_idle_broken_and_recovered_scans(self):
        clang = resolve_clang()
        if not (Path(clang).is_file() or shutil.which(clang)):
            self.skipTest(f"clang++ not available ({clang})")
        if not shutil.which("rustc"):
            self.skipTest("rustc not available on PATH")
        with tempfile.TemporaryDirectory(prefix="source-diag-watch-") as tmp:
            proof = run_source_watcher_scenario(Path(tmp) / "run", clang)
            self.assertTrue(proof["passed"])
            self.assertEqual(proof["compiler_checks"], 6)
            self.assertGreaterEqual(proof["error_count"], 3)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="a new private directory for this test")
    parser.add_argument("--clang", default=None)
    args = parser.parse_args()
    clang = resolve_clang(args.clang)
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(SourceDiagnosticsPathTests)
    result = unittest.TextTestRunner(verbosity=0).run(suite)
    if not result.wasSuccessful():
        sys.exit(1)
    proof = run_source_watcher_scenario(args.output, clang)
    print(json.dumps(proof))


if __name__ == "__main__":
    main()

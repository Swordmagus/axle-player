"""Observe the authored Windows player sources and record real compiler diagnostics."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
import threading
import time

from source_rust_check import RustChecks, RustInputsUnavailable

PERIOD = 10.0
SLOTS = 4
SLOT_BYTES = 1024 * 1024
DIAGNOSTIC = re.compile(r"^(.*?):([0-9]+):([0-9]+):\s*(fatal error|error|warning):\s*(.+)$")
DRIVER_ERROR = re.compile(r"^(?:(?:rust-)?lld[^:]*|ld[^:]*|clang(?:\+\+)?(?:\.exe)?|LINK)\s*:\s*(?:fatal )?(error|warning)(?: [A-Z]+\d+)?:\s*(.+)$", re.I)
RUST_HEADER = re.compile(r"^(error|warning)(?:\[([^\]]+)\])?: (.+)$")
RUST_ARROW = re.compile(r"^\s*--> (.+?):(\d+):(\d+)\s*$")


class Reports:
    def __init__(self, directory):
        import msvcrt
        directory.mkdir(parents=True, exist_ok=True)
        self.directory = directory
        self.slots = [directory / f"source-watch-{i:02}.jsonl" for i in range(SLOTS)]
        for expected in [*self.slots, directory / ".source-watch.lock"]:
            if expected.is_symlink() or (expected.exists() and
                    (not expected.is_file() or expected.lstat().st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT)):
                raise SystemExit(f"Expected a regular diagnostic file at {expected}.")
        self.owner = (directory / ".source-watch.lock").open("a+b")
        if self.owner.tell() == 0:
            self.owner.write(b"0")
            self.owner.flush()
        self.owner.seek(0)
        try:
            msvcrt.locking(self.owner.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError as error:
            raise SystemExit(f"A developer watcher already owns {directory}.") from error
        self.slot = max(range(SLOTS), key=lambda i: self.slots[i].stat().st_mtime_ns if self.slots[i].exists() else 0)
        self.session = f"source-{time.time_ns():x}-{os.getpid():x}"
        self.started = time.monotonic_ns()
        self.sequence = 0
        self.lock = threading.Lock()

    def emit(self, event, detail, *, severity="info", build=None, source=None, line=None, cause=None, **extras):
        with self.lock:
            self.sequence += 1
            unix_ms = time.time_ns() // 1_000_000
            utc = datetime.fromtimestamp(unix_ms / 1000, timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")
            record = dict(schema=1, session=self.session, sequence=self.sequence, utc=utc, unix_ms=unix_ms,
                          elapsed_ms=(time.monotonic_ns() - self.started) // 1_000_000, severity=severity,
                          category="developer-source", event=event, source=source, line=line, function=None,
                          detail=detail, cause=cause, evidence={}, source_build=build, engine=None,
                          route=None, generation=None, window_mode=None)
            record.update(extras)
            def encode():
                return (json.dumps(record, ensure_ascii=False, separators=(",", ":")) + "\n").encode("utf-8")
            data = encode()
            if len(data) > 8192:
                for field in ("detail", "cause", "source", "compiler_code", "build_log"):
                    if isinstance(record.get(field), str):
                        record[field] = record[field][:350]
                record["truncated"] = True
                data = encode()
            path = self.slots[self.slot]
            mode = "ab"
            if path.exists() and path.stat().st_size + len(data) > SLOT_BYTES:
                self.slot = (self.slot + 1) % len(self.slots)
                path, mode = self.slots[self.slot], "wb"
            with path.open(mode) as f:
                f.write(data)


class Inputs:
    def __init__(self, native, shared, selected):
        self.native, self.shared = native, shared
        self.selected = set()
        for item in selected:
            path = Path(item)
            if not path.is_absolute():
                path = (native.parent if path.parts[:1] == ("native",) else native) / path
            path = path.resolve()
            if not path.is_relative_to(native):
                raise ValueError(f"Source outside the selected native checkout: {item}")
            self.selected.add(path)
        self.index = {}

    def inventory(self):
        patterns = (
            "src/*.cpp", "src/*.h", "ui_winui/*.h", "ui_gpui/*.cpp", "ui_gpui/bridge.h",
            "ui_gpui/gpui_windows/*.cpp", "ui_gpui/gpui_windows/*.rs", "ui_gpui/gpui_windows/player.patch",
            "ui_gpui/src/**/*.rs", "playback_client/src/**/*.rs", "playback_client/build.rs",
            "ui_gpui/Cargo.toml", "playback_client/Cargo.toml", "ui_gpui/Cargo.lock", "playback_client/Cargo.lock",
        )
        files = {p for pattern in patterns for p in self.native.glob(pattern)
                 if p.is_file() and p.resolve().is_relative_to(self.native)}
        if self.selected:
            files &= self.selected
        return files

    def scan(self):
        current, changed = {}, set()
        for p in self.inventory():
            # Authored inputs are small. Hash their actual bytes so restoring a
            # timestamp or saving a same-sized edit cannot suppress a check.
            digest = hashlib.sha256(p.read_bytes()).digest()
            current[p] = digest
            if self.index.get(p) != digest:
                changed.add(p)
        changed.update(self.index.keys() - current.keys())
        self.index = current
        h = hashlib.sha256()
        for path in sorted(current):
            h.update(path.relative_to(self.native).as_posix().encode() + b"\0" + current[path])
        return changed, "watched-sha256:" + h.hexdigest()


class Checks:
    def __init__(self, args, scratch, report):
        self.native, self.shared, self.cache = args.native, args.shared, args.cache
        self.scratch, self.report, self.clang = scratch, report, args.clang
        self.rust = RustChecks(self.native, self.cache, scratch)
        self.client_ok = self.platform_ok = False
        self.build = None

    def name(self, name):
        if not name:
            return None
        path = Path(name)
        if not path.is_absolute() and ".." not in path.parts and not path.anchor:
            return path.as_posix()
        # Clang can include literal '..' in an absolute location expanded from
        # an #include. Classify the normalized file against the innermost root.
        path = Path(os.path.normpath(self.native.parent / path))
        roots = ((self.scratch / "gpui_windows/src", "renderer"), (self.cache, "cached-build"),
                 (self.native, "native"), (self.native.parent, ""), (self.shared, ""))
        for root, label in sorted(roots, key=lambda entry: len(entry[0].parts), reverse=True):
            if path.is_relative_to(root):
                rel = path.relative_to(root).as_posix()
                if label == "renderer" and rel in ("display_color.rs", "video_plane.rs", "window_corners.rs"):
                    return "native/ui_gpui/gpui_windows/" + rel
                if label == "renderer" and rel == "player_viewport.rs":
                    return "native/playback_client/src/viewport.rs"
                return (label + "/" if label else "") + rel
        return "external/" + path.name

    def diagnostic(self, emitter, origin, level, message, path=None, line=None, col=None, code=None):
        for root, alias in ((self.native, "native"), (self.scratch, "check-output"), (self.cache, "build-cache"), (self.shared, "workspace")):
            message = message.replace(str(root), alias).replace(root.as_posix(), alias)
        emitter("diagnostic", message, severity="warning" if level == "warning" else "error", cause=message,
                source=self.name(path), line=int(line) if line else None, column=int(col) if col else None,
                compiler_code=code, origin=origin)

    def compiler(self, tool, cmd, source, env=None):
        emit = lambda event, detail, **kw: self.report.emit(event, detail, build=self.build, **kw)
        stamp = time.monotonic_ns()
        emit("check_started", tool, source=self.name(source))
        try:
            result = subprocess.run(cmd, cwd=self.native.parent, env=env, capture_output=True,
                                    encoding="utf-8", errors="replace", timeout=90)
        except (OSError, subprocess.TimeoutExpired) as error:
            emit("check_unavailable", tool, severity="warning", source=self.name(source), cause=str(error))
            return False
        emitted = errors = 0
        last = None
        for text in result.stderr.splitlines() + result.stdout.splitlines():
            if not text.strip():
                continue
            last = text[:1500]
            if tool == "rustc":
                try:
                    msg = json.loads(text)
                except ValueError:
                    continue
                if msg.get("level") not in ("error", "warning") or not msg.get("message"):
                    continue
                if re.match(r"(aborting due to|\d+ warnings? emitted)", msg["message"]):
                    continue
                span = next((s for s in msg.get("spans", []) if s.get("is_primary")), {})
                detail = msg["message"]
                if span.get("label") and span["label"] != detail:
                    detail += ": " + span["label"]
                self.diagnostic(emit, tool, msg["level"], detail, span.get("file_name"),
                                span.get("line_start"), span.get("column_start"), (msg.get("code") or {}).get("code"))
                level = msg["level"]
            else:
                located, driver = DIAGNOSTIC.match(text), DRIVER_ERROR.match(text)
                if located:
                    path, line, col, level, detail = located.groups()
                    self.diagnostic(emit, tool, level, detail, path, line, col)
                elif driver:
                    level, detail = driver.groups()
                    self.diagnostic(emit, tool, level, detail)
                else:
                    continue
            emitted += 1
            errors += level != "warning"
        if result.returncode and not errors:
            self.diagnostic(emit, tool, "error", last or f"{tool} exited with code {result.returncode}.")
            emitted += 1
        emit("check_finished", tool, severity="error" if result.returncode else "info", source=self.name(source),
             evidence=dict(exit_code=result.returncode, diagnostics=emitted, duration_ms=(time.monotonic_ns()-stamp)//1_000_000))
        return result.returncode == 0

    def observed_batch(self, changed, build, snapshot):
        passed = self.run(changed, build)
        try:
            different = any(not p.is_file() or hashlib.sha256(p.read_bytes()).digest() != digest
                            for p, digest in snapshot.items())
        except OSError:
            different = True
        if different:
            self.report.emit("check_superseded", "Watched source changed during this compiler batch.", build=build)
        return passed and not different

    def run(self, changed, build):
        self.build = build
        n, all_ok = self.native, True
        try:
            cpp = {p for p in changed if p.suffix == ".cpp"}
            if any(p.suffix == ".h" for p in changed):
                cpp.update((n / "src").glob("*.cpp"))
                if (n / "ui_gpui/bridge.cpp").exists():
                    cpp.add(n / "ui_gpui/bridge.cpp")
            includes = (n / "src", n / "ui_winui", self.shared / "native/src", self.shared / "upstream/vlc/include",
                        self.cache / "ffmpeg-headers", self.shared / "upstream/mpc-hc/src/thirdparty/LAVFilters/src/ffmpeg")
            for p in sorted(cpp):
                flags = ["-std=c++20", "-O2", "-DNDEBUG", "-DUNICODE", "-D_UNICODE", "-D_WIN32_WINNT=0x0A00",
                         "-DWINVER=0x0A00", "-DNTDDI_VERSION=0x0A00000B", "-fms-extensions", "-fsyntax-only",
                         "-fno-color-diagnostics", "-fno-caret-diagnostics", "-ferror-limit=20", "-Wall", "-Wextra"]
                flags += (["-Werror"] if p.name == "vlc_worker.cpp" else
                          ["-DMEDIA_ENABLE_ISOLATED_VLC", "-DMEDIA_GPUI_BITMAP_SUBTITLES", "-Wno-unused-parameter"])
                all_ok = self.compiler("clang", [self.clang, *flags, *[f"-I{i}" for i in includes], str(p)], p) and all_ok
            rust_paths = {p for p in changed if p.suffix in (".rs", ".toml", ".lock", ".patch")}
            if not rust_paths:
                return all_ok
            if n / "playback_client/build.rs" in rust_paths:
                ok = self.rust.compile("player_build_script", n / "playback_client/build.rs", self.scratch / "build.rmeta", {},
                                       n / "playback_client", self.compiler, is_bin=True)
                all_ok = ok and all_ok
            if not self.client_ok or any(p.is_relative_to(n / "playback_client") for p in rust_paths):
                self.client_ok = self.rust.check_client(self.compiler)
            if not (n / "ui_gpui").is_dir():
                return self.client_ok and all_ok
            if not (n / "ui_gpui/src/main.rs").is_file():
                return self.rust.compile("media_player_gpui", n / "ui_gpui/src/main.rs", self.scratch / "shell.rmeta",
                                         {}, n / "ui_gpui", self.compiler, is_bin=True)
            if not self.client_ok:
                self.report.emit("check_deferred", "The GPUI shell depends on the failing playback client.", build=build)
                return False
            shell = self.rust.shell_receipt()
            if not self.platform_ok or any(p.is_relative_to(n / "ui_gpui/gpui_windows") or p.name in
                                          ("Cargo.toml", "Cargo.lock", "viewport.rs") for p in rust_paths):
                self.platform_ok = self.rust.check_platform(shell, self.compiler)
            if not self.platform_ok:
                self.report.emit("check_deferred", "The GPUI shell depends on the failing Windows renderer.", build=build)
                return False
            return self.rust.check_shell(shell, self.compiler) and all_ok
        except (OSError, KeyError, ValueError, RustInputsUnavailable, subprocess.TimeoutExpired) as error:
            self.report.emit("check_unavailable", "Current checkout could not be verified.", build=build,
                             severity="warning", cause=str(error))
            return False


class BuildTail:
    def __init__(self, path):
        self.path = path
        self.offset = path.stat().st_size if path.is_file() else 0
        self.prefix = self.key = self.partial = self.anchor = self.modified = None
        self.pending = None
        if path.is_file():
            with path.open("rb") as f:
                self.prefix = f.read(min(48, self.offset))
                f.seek(max(0, self.offset - 48))
                self.anchor = f.read(48)
            self.key = path.stat().st_ino
            self.modified = path.stat().st_mtime_ns

    def poll(self, checks):
        if not self.path.exists():
            self.flush(checks)
            self.offset = 0
            self.prefix = self.key = self.partial = self.pending = self.anchor = self.modified = None
            return
        stat = self.path.stat()
        with self.path.open("rb") as stream:
            head = stream.read(48)
            stream.seek(max(0, self.offset - 48))
            old_end = stream.read(min(48, self.offset))
            replaced = self.key is not None and (stat.st_ino != self.key or
                       self.prefix and not head.startswith(self.prefix) or stat.st_size < self.offset or
                       self.anchor is not None and self.anchor != old_end or
                       stat.st_size == self.offset and self.modified != stat.st_mtime_ns)
            if replaced:
                self.flush(checks)
                self.offset = 0
                self.partial = self.pending = None
            self.prefix, self.key = head, stat.st_ino
            stream.seek(self.offset)
            data = stream.read(512 * 1024)
            self.offset = stream.tell()
            stream.seek(max(0, self.offset - 48))
            self.anchor = stream.read(min(48, self.offset))
            self.modified = stat.st_mtime_ns
        if not data:
            self.flush(checks)
            return
        encoding = "utf-16-le" if head.startswith(b"\xff\xfe") else "utf-8"
        chunks = ((self.partial or b"") + data).split("\n".encode(encoding))
        self.partial = chunks.pop()
        if len(self.partial) > 65536:
            self.partial = self.partial[-65536:]
            checks.report.emit("build_log_unavailable", self.path.name, severity="warning", cause="One build log line exceeded 64 KiB.")
        # Build logs rarely contain per-diagnostic timestamps. UTC here is the
        # observation time. Do not tie an external build to a source snapshot.
        emit = lambda event, detail, **kw: checks.report.emit(event, detail, build=None, build_log=self.path.name, **kw)
        for chunk in chunks:
            text = chunk.decode(encoding, errors="replace").strip("\r\ufeff")
            located, driver, rust = DIAGNOSTIC.match(text), DRIVER_ERROR.match(text), RUST_HEADER.match(text)
            arrow = RUST_ARROW.match(text)
            if self.pending and arrow:
                level, code, msg = self.pending
                path, line, col = arrow.groups()
                checks.diagnostic(emit, "build-log", level, msg, path, line, col, code)
                self.pending = None
                continue
            if located or driver or rust:
                if self.pending:
                    level, code, msg = self.pending
                    checks.diagnostic(emit, "build-log", level, msg, code=code)
                    self.pending = None
            if located:
                path, line, col, level, msg = located.groups()
                checks.diagnostic(emit, "build-log", level, msg, path, line, col)
            elif driver:
                level, msg = driver.groups()
                checks.diagnostic(emit, "build-log", level, msg)
            elif rust and not re.match(r"(aborting due to|\d+ warnings? emitted)", rust[3]):
                self.pending = rust.groups()
            elif self.pending and text.strip() and not text[:1].isspace():
                self.flush(checks)

    def flush(self, checks):
        if self.pending:
            level, code, msg = self.pending
            emit = lambda event, detail, **kw: checks.report.emit(event, detail, build_log=self.path.name, **kw)
            checks.diagnostic(emit, "build-log", level, msg, code=code)
            self.pending = None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("native", "shared", "cache", "reports"):
        parser.add_argument("--" + name, type=lambda s: Path(s).resolve(), required=True)
    parser.add_argument("--file", action="append", default=[])
    parser.add_argument("--build-log", action="append", default=[], type=lambda s: Path(s).resolve())
    parser.add_argument("--clang", default="clang++")
    parser.add_argument("--once", action="store_true")
    parser.add_argument("--scans", type=int, default=0, help="finish after this number of actual ten-second scan cycles")
    args = parser.parse_args()
    if not args.native.is_dir():
        parser.error("The selected native checkout is missing.")
    reports = Reports(args.reports)
    inputs = Inputs(args.native, args.shared, args.file)
    if not inputs.inventory() or inputs.selected - inputs.inventory():
        parser.error("Choose existing authored source files in the native checkout.")
    logs = args.build_log or [args.cache / "bridge-build.log", args.cache / "gpui-Release.log"]
    logs = [BuildTail(p) for p in dict.fromkeys(logs)]
    print(f"Source diagnostics every 10 seconds in {args.reports}", flush=True)
    with tempfile.TemporaryDirectory(prefix="media-player-source-") as tmp, ThreadPoolExecutor(max_workers=1) as worker:
        checks = Checks(args, Path(tmp), reports)
        pending, future, last_passed = set(), None, False
        count = 0
        release = args.cache / "target/x86_64-pc-windows-gnullvm/release"
        prior_deps = None
        next_scan = time.monotonic()
        try:
            while True:
                try:
                    changed, build = inputs.scan()
                    markers = [*release.glob("build/media-player-gpui/*/fingerprint/bin-media-player-gpui"),
                               *release.glob(".fingerprint/media-player-gpui-*/bin-media-player-gpui")]
                    deps = tuple(sorted((str(p), p.stat().st_mtime_ns) for p in markers))
                    if prior_deps is not None and deps != prior_deps:
                        changed.update(p for p in inputs.index if p.suffix in (".rs", ".patch", ".toml", ".lock"))
                        # Only the checker thread owns the registry and private metadata.
                        if not future or future.done():
                            checks.rust.registry.clear()
                            checks.rust.search.clear()
                            checks.platform_ok = False
                            prior_deps = deps
                    else:
                        prior_deps = deps
                    pending.update(changed)
                    reports.emit("source_scan", "Watched checkout scanned.", build=build,
                                 evidence=dict(files=len(inputs.index), changed=len(changed), pending=len(pending),
                                               compiler_active=int(future is not None and not future.done())))
                    for log in logs:
                        try:
                            log.poll(checks)
                        except OSError as error:
                            reports.emit("build_log_unavailable", log.path.name, severity="warning", cause=str(error))
                    if future is not None and future.done():
                        last_passed = future.result()
                        future = None
                    if pending and future is None:
                        future = worker.submit(checks.observed_batch, pending.copy(), build, inputs.index.copy())
                        pending.clear()
                    count += 1
                    if args.once or args.scans and count >= args.scans:
                        if future:
                            passed = future.result()
                        else:
                            passed = last_passed
                        if pending:
                            passed = worker.submit(checks.observed_batch, pending.copy(), build, inputs.index.copy()).result()
                        return 0 if passed else 1
                except OSError as error:
                    reports.emit("scan_unavailable", "Source files could not be inspected.", severity="warning", cause=str(error))
                    if args.once:
                        return 1
                next_scan += PERIOD
                time.sleep(max(0, next_scan - time.monotonic()))
        except KeyboardInterrupt:
            reports.emit("watch_stopped", "Developer stopped source observation.")
        finally:
            for log in logs:
                log.flush(checks)
    return 0


if __name__ == "__main__":
    sys.exit(main())

"""Metadata-only checks using the exact dependencies of the last local release build."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tomllib


TARGET = "x86_64-pc-windows-gnullvm"


class RustInputsUnavailable(Exception):
    pass


class RustChecks:
    def __init__(self, native, cache, scratch):
        self.native, self.cache, self.scratch = native, cache, scratch
        self.client = scratch / "libmedia_player_client.rmeta"
        self.platform = scratch / "libgpui_windows.rmeta"
        self.registry = {}
        self.search = []
        self.shader = None

    def cached(self):
        if self.registry:
            return
        target = self.cache / "target"
        for profile in (target / TARGET / "release", target / "release"):
            if (profile / "deps").is_dir():
                self.search.append(profile / "deps")
            # Cargo supports both its classic .fingerprint/deps layout and the
            # per-unit build layout used by the pinned Windows toolchain.
            markers = list(profile.glob(".fingerprint/*/lib-*"))
            markers.extend(profile.glob("build/*/*/fingerprint/lib-*"))
            self.search.extend(profile.glob("build/*/*/out"))
            for mark in markers:
                if mark.suffix or not mark.is_file():
                    continue
                signature = mark.read_text(encoding="ascii").strip()
                crate = mark.name[4:]
                output = mark.parents[1] / "out" if mark.parent.name == "fingerprint" else profile / "deps"
                unit = mark.parents[1].name if mark.parent.name == "fingerprint" else mark.parent.name.rsplit("-", 1)[-1]
                products = [output / f"lib{crate}-{unit}.rmeta",
                            output / f"lib{crate}-{unit}.rlib", output / f"{crate}-{unit}.dll"]
                artifact = next((p for p in products if p.is_file()), None)
                if artifact:
                    self.registry[signature] = artifact
        if not self.registry:
            raise RustInputsUnavailable("Build the pinned GPUI release once to provide dependency metadata.")

    def dependencies(self, receipt, *, skip=()):
        result = {}
        for _, alias, _, sig in json.loads(receipt.read_text())["deps"]:
            if alias == "build_script_build" or alias in skip:
                continue
            key = sig.to_bytes(8, "little").hex()
            if key not in self.registry:
                raise RustInputsUnavailable(f"The cached release lacks the recorded dependency {alias}.")
            result[alias] = self.registry[key]
        return result

    def shell_receipt(self):
        self.cached()
        release = self.cache / "target" / TARGET / "release"
        receipts = list(release.glob("build/media-player-gpui/*/fingerprint/bin-media-player-gpui.json"))
        receipts.extend(release.glob(".fingerprint/media-player-gpui-*/bin-media-player-gpui.json"))
        with (self.native / "ui_gpui/Cargo.toml").open("rb") as handle:
            manifest = tomllib.load(handle)
        declared = {name.replace("-", "_") for name, value in manifest.get("dependencies", {}).items()
                    if not isinstance(value, dict) or not value.get("optional")}
        for receipt in sorted(receipts, key=lambda p: p.stat().st_mtime_ns, reverse=True):
            recorded = {alias for _, alias, _, _ in json.loads(receipt.read_text())["deps"]
                        if alias != "build_script_build"}
            if recorded == declared:
                return receipt
        raise RustInputsUnavailable("No completed GPUI release fingerprint matches the checkout's declared dependencies.")

    def compile(self, name, source, dest, deps, manifest, run, *, is_bin=False, shader=None):
        args = ["--edition=2024", "--target", TARGET, "--emit=metadata", "--error-format=json",
                "-Cdebug-assertions=no", "--crate-name", name, "--crate-type", "bin" if is_bin else "lib"]
        for directory in self.search:
            args.append(f"-Ldependency={directory}")
        for alias, artifact in deps.items():
            args.extend(["--extern", f"{alias}={artifact}"])
        args.extend([str(source), "-o", str(dest)])
        response = self.scratch / "rustc-arguments.txt"
        response.write_text("\n".join(args) + "\n", encoding="utf-8")
        env = dict(os.environ, CARGO_PKG_VERSION="0.1.0", CARGO_MANIFEST_DIR=str(manifest))
        if shader:
            env["OUT_DIR"] = str(shader.parent)
        return run("rustc", ["rustc", f"@{response}"], source, env)

    def check_client(self, run):
        crate = self.native / "playback_client"
        return self.compile("media_player_client", crate / "src/lib.rs", self.client, {}, crate, run)

    def check_platform(self, shell, run):
        crate = self.cache / "zed/crates/gpui_windows"
        for pkg in ("playback_client", "ui_gpui"):
            for file in ("Cargo.toml", "Cargo.lock"):
                checked, built = self.native / pkg / file, self.cache / "native" / pkg / file
                if not built.is_file() or checked.read_text(encoding="utf-8-sig") != built.read_text(encoding="utf-8-sig"):
                    raise RustInputsUnavailable(f"The release dependency receipt predates {pkg}/{file}. Run its offline build.")
        patch = self.native / "ui_gpui/gpui_windows/player.patch"
        # The platform metadata must describe the actual authored patch. Never
        # apply it to the shared Zed checkout from this observer.
        verify = subprocess.run(["git", "-C", str(self.cache / "zed"), "apply", "--reverse", "--check", str(patch)],
                                capture_output=True, timeout=15)
        if verify.returncode:
            raise RustInputsUnavailable("The cached Zed tree does not contain the current player.patch. Run its pinned offline build.")
        platform_lib = self.dependencies(shell, skip=("media_player_client",))["gpui_windows"]
        algorithm = platform_lib.stem.rsplit("-", 1)[-1]
        custom = platform_lib.parents[1] / "fingerprint/lib-gpui_windows.json"
        classic = platform_lib.parents[1] / ".fingerprint" / f"gpui_windows-{algorithm}/lib-gpui_windows.json"
        receipt = next((p for p in (custom, classic) if p.is_file()), None)
        if not receipt:
            raise RustInputsUnavailable("The Windows renderer dependency fingerprint is unavailable.")
        # Copy only this small renderer crate's sources. It includes the real
        # platform type, private modules and the release build's compiled shaders.
        mirror = self.scratch / "gpui_windows/src"
        shutil.copytree(crate / "src", mirror, dirs_exist_ok=True)
        for name in ("display_color.rs", "video_plane.rs", "window_corners.rs"):
            shutil.copyfile(self.native / "ui_gpui/gpui_windows" / name, mirror / name)
        shutil.copyfile(self.native / "playback_client/src/viewport.rs", mirror / "player_viewport.rs")
        release = self.cache / "target" / TARGET / "release"
        shaders = list(release.glob("build/gpui_windows/*/out/shaders_bytes.rs"))
        shaders.extend(release.glob("build/gpui_windows-*/out/shaders_bytes.rs"))
        if not shaders:
            raise RustInputsUnavailable("The pinned Windows renderer shader outputs are unavailable.")
        return self.compile("gpui_windows", mirror / "gpui_windows.rs", self.platform,
                            self.dependencies(receipt), crate, run, shader=max(shaders, key=lambda p: p.stat().st_mtime_ns))

    def check_shell(self, shell, run):
        crate = self.native / "ui_gpui"
        deps = self.dependencies(shell, skip=("media_player_client", "gpui_windows"))
        deps.update(media_player_client=self.client, gpui_windows=self.platform)
        return self.compile("media_player_gpui", crate / "src/main.rs", self.scratch / "shell.rmeta",
                            deps, crate, run, is_bin=True)

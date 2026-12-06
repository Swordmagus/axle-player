# One playback client for the Windows player

The two Rust frontends use the same C++ controller and the same DirectComposition video surface contract. GPUI implements the full application. The Iced executable is a comparison build with a deliberately limited set of controls. Selecting it for release still requires feature, accessibility and playback tests.

## Where a change belongs

| Change | Owner |
| --- | --- |
| Engine lifetime, video surface, asynchronous requests | `native/src/playback_controller.*` and the existing backends |
| C exports, native library and presentation policies | `native/ui_gpui/bridge.h` and `bridge.cpp` |
| FFI declarations and string validation | `playback_client/src/ffi.rs` |
| Engine IDs, feature flags, timing support and surface readiness | `playback_client/src/model.rs` |
| Commands, text and bitmap subtitles, navigation, equalizer, A–B and transport visibility | `playback_client/src/session.rs` |
| Queue, playlist, library and metadata operations | `playback_client/src/library.rs` |
| Physical picture rectangle, including preview and subtitles | `playback_client/src/viewport.rs` |
| GPUI image conversion, Windows composition and controls | `ui_gpui/src/playback.rs`, `ui_gpui/gpui_windows`, `ui_gpui/src/controls.rs` |
| Iced composition and transport drawing | `ui_iced/src/video.rs`, `ui_iced/src/transport.rs` |

Keep a single `Player` on the window thread. A surface handle is borrowed. Check `video_source()` every time the scene changes. Refit on extent or DPI changes and rebind on generation changes, even when Windows reuses the handle. Clear per-media state on replacement. Treat successful submission and observed output as separate outcomes. In particular, the MPC-HC compatibility API can submit a delay without confirming it was applied.

The renderer patch gets a copy of `viewport.rs` during the GPUI build. Edit the original here. The native image visitor copies bounded BGRA bytes once. GPUI uses them directly. Call `into_rgba()` only for an RGBA destination.

## Rebuild and check

Use PowerShell 7 on x64 Windows. Supply an isolated source checkout, the existing project with upstream inputs, a verified Geometry Candidate runtime receipt, a private build cache and a **fresh** output folder. All five paths below are variables. The cache needs the pinned Zed checkout and a populated offline Cargo registry. See [the GPUI build instructions](../ui_gpui/README.md).

```powershell
& "$src/native/ui_gpui/Build.ps1" -NativeSource "$src/native" -SharedProject $project -RuntimeReceipt $runtimeReceipt -BuildRoot $cache -OutputRoot $out -Offline
& "$src/native/ui_iced/Build.ps1" -GpuiReceipt "$out/build-Release.json" -BuildRoot $cache
& "$src/native/playback_client/Test-Client.ps1" -Receipt "$out/build-Release.json" -OutputRoot "$out/client-results"
```

Iced's build checks the shared client inputs against GPUI's receipt and writes `build-Iced.json`. In the same PowerShell session run Iced's headless scene test with the environment from its build script. Keep Cargo's target and registry under the private cache.

```powershell
$env:CARGO_TARGET_DIR = "$cache/target"
$env:RUSTFLAGS = $null
cargo test --manifest-path "$src/native/ui_iced/Cargo.toml" --locked --offline --release --target x86_64-pc-windows-gnullvm --bin iced-playback-probe
```

The headless tests check ABI layouts and enum values against the native headers, the actual DLL path, rejection of truncated commands, layout, color stops, aspect fit, timing support and a private queue and playlist. No test opens a movie. The desktop owner runs `ui_gpui/Test-UI.ps1` and captures real drags and fullscreen changes separately.

For a comparison, run **one player at a time** from `$out/runtime/artifacts/native-gpui`. Each accepts `--open <fixture> --backend vlc` or `--backend mpc-native`. Iced requires a fixture. Its controls stay visible. Its UI and video are presented independently. GPUI uses its patched composition tree. Record these differences when interpreting timing, particularly during held drags. The separate component-only package stays free of the Iced probe.

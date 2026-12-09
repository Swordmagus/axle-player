# Media Player GPUI frontend

See [the shared playback client](../playback_client/README.md) for the controller boundary, build order, headless tests and Windows Iced comparison. Keep the two sibling source directories together when staging GPUI.

The Windows frontend uses GPUI from the Zed 1.31.0 revision pinned in **Build.ps1**. The C++ bridge shares the existing playback controller and presentation policy. Its two validated routes are the project's LibVLC worker and the in-process DirectShow graph using LAV Filters and MPC Video Renderer. The MPC-HC compatibility route is available for workflows using the original player's advanced features.

On an active Windows HDR output reporting at least 10 bits per component and BT.2020/PQ, the shell paints into a 16-bit floating-point linear scRGB texture and commits a matching DirectComposition surface. Windows performs the final display conversion. The recorded dark theme uses a 240-nit white. High Contrast uses the Windows white level. Ordinary SDR uses an 8-bit BGRA surface. The video layer retains the native decoder's presentation path.

Set **MEDIA_PLAYER_COLOR_TRACE** to an absolute local file path before launching to record the selected render texture, actual DirectComposition texture, output color space, bit depth and white level. The trace follows the window across outputs. The project's **docs/v18/REFERENCE-HDR-UI.md** describes the shader checks and display measurements.

The build uses Rust 1.100.1 with the **x86_64-pc-windows-gnullvm** target and the installed LLVM-MinGW compiler. GPUI's Windows renderer patch lives under **gpui_windows**. The release build uses FXC if available and the local D3DCompile driver otherwise.

Run **Build.ps1** from PowerShell 7 with **BuildRoot** pointing to an isolated writable cache, **NativeSource** pointing to this checkout's **native** folder, **SharedProject** pointing to the project folder containing the read-only upstream inputs, and **RuntimeReceipt** pointing to the verified Geometry Candidate build receipt. The script stages the Rust crate with its pinned GPUI dependencies, builds the bridge, and writes the runtime and hash receipt. Add **-Offline** when dependencies are cached.

With **Automatic** or **--backend auto**, the full player opens ordinary local files and network streams with VLC and authored DVD folders with the native MPC graph. Each queue slot uses the same selection rules. A recognized host-startup failure can retry once after the first engine retires. A media, access or unknown error stops the attempt. The opt-in trace records the source category, selected engine and reason without including the media address.

**Settings → Playback engine** and the command-line choices **--backend vlc**, **--backend mpc-native** and **--backend mpc** select a specific engine for the session. MPC-HC compatibility uses the controlled original player and its subtitle provider. The **mpc-components** package includes the GPUI shell, bridge, artwork, LAV Filters, MPC Video Renderer and graphics dependency. Automatic uses only the packaged native MPC graph there. An optional **-OutputRoot** keeps packaged binaries separate from the shared build cache.

Run **Test-UI.ps1** with the release build receipt, a local video fixture longer than 35 seconds, the existing owned-window bounds helper and a fresh output directory. It starts each requested engine with a private profile, invokes the rendered controls through Windows accessibility, and sends shortcut messages only to its own player window. The result binds the checks to the shell, bridge, fixture and test script hashes.

## Trying the player

- Wide playback windows show **Media**, **Playback**, **Audio**, **Video**, **Subtitle** and **View** beside the player name. Open **View → Tools** for the tools commands. In a narrow window, Mini or fullscreen, open **Menus**. Alt shows key tips. F10 focuses the menu bar, Left and Right move between headings, Down enters a menu, and Escape returns focus. The direct shortcuts are Alt+M, P, A, V, S and W respectively.
- Double-click the shell for Home. Open files with Ctrl+O or drop local media into the window. The first item plays and the remaining files form the queue. The executable accepts multiple positional paths or repeated `--open` options. Use `--` before paths beginning with a hyphen. Open a DVD folder by itself with `--dvd`.
- Use **Languages and subtitles → Audio track** or **Subtitles** to choose a stream. Open a track list to see the current choice. Use Home and End on a long list, then Enter to select. **Open subtitle file…** accepts an external subtitle. You can also drop one SRT, SSA, ASS or VTT file into the player.
- **More options** contains Properties, Equalizer, Speed and Advanced controls. **Advanced controls → Original player tools (separate window)** opens the tools available in this package. Each tool uses a private settings folder.
- **Properties** displays file details inside the player. Open it from More during playback or from the library selection toolbar. OK, Enter and Escape close it. Properties, text-entry dialogs and Equalizer use the active player palette and respect reduced motion.
- Use the playlist's **More options**, right-click or Shift+F10 for Play, Add to play queue and Add files. Search clears a selection when it becomes hidden. Saving or extending a queue preserves repeated items.
- Supply `--profile-root <folder>` to separate settings, history, queue and playlists. Use a new private folder for tests.
- The window can shrink to 390 × 300 logical pixels. Short pages and navigation scroll independently. View → Mini player starts at 450 × 300. Press F11 for fullscreen and again to return to Mini. Escape or Exit mini player restores the original window size.

## Desktop checks

Use a recent owned-window helper that supports `resize` and `close`. Run each command to completion. Choose generated fixtures without personal data. Supply a long video with exactly one embedded subtitle, a small playable MP4 for library copies and two distinct three-second clips for EOF.

```powershell
$controls = @{ BuildReceipt = "$out/build-Release.json"; BoundsTool = $bounds }
& "$src/native/ui_gpui/Test-Frame.ps1" -BuildReceipt "$out/build-Release.json" -OutputDirectory "$out/frame"
& "$src/native/ui_gpui/Test-UI.ps1" @controls -Fixture $captioned -Subtitled -OutputDirectory "$out/playback"
& "$src/native/ui_gpui/Test-UI.ps1" @controls -Fixture $captioned -Compact -OutputDirectory "$out/compact"
& "$src/native/ui_gpui/Test-UI.ps1" @controls -Fixture $captioned -Subtitled -ComponentOnly -OutputDirectory "$out/components"
& "$src/native/ui_gpui/Test-UI.ps1" @controls -Fixture $smallVideo -Library -OutputDirectory "$out/library"
& "$src/native/ui_gpui/Test-UI.ps1" @controls -Fixture $manyTracks -Flyouts -OutputDirectory "$out/flyouts"
& "$src/native/ui_gpui/Test-Queue.ps1" -BuildReceipt "$out/build-Release.json" -FixtureA $a -FixtureB $b -Shuffle -OutputDirectory "$out/queue"
& "$src/native/ui_gpui/Test-Session.ps1" -BuildReceipt "$out/build-Release.json" -Fixture $captioned -OutputDirectory "$out/session"
```

For the flyout test, use the generated many-track fixture with three audio streams and 80 named subtitles. The test captures each owned popup and checks its placement, keyboard navigation and the actual selected stream.

Run physical drags and F11 checks on the exact shell separately. Check video, captions, controls and window origin on the first acquired frame and through recovery. Following a failed run, preserve the report and use a fresh directory.

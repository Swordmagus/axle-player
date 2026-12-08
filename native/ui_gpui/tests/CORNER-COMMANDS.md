# Playback commands during corner resizing

Run the held-corner recorder against a build receipt on the capture workstation. The wrapper runs bottom-right with VLC and top-left with MPC. It uses the existing HWND-bound WGC recorder, verified native grip and external-input guard. Give each run a fresh take name. `-CheckOnly` verifies the driver, build and arguments offline.

```powershell
./native/ui_gpui/Test-CornerCommands.ps1 -BuildReceipt ./artifacts/player-polish/build/build-Release.json -Recorder ./artifacts/player-polish/caption/Record-Grip.ps1 -CaptureRoot ./artifacts/geometry-held-edge/viewport -Take release-corner
```

The corner path requests 70 position changes at eight-millisecond intervals while the button remains down. It returns to the tall start after several reversals, including segments where both dimensions grow and both shrink. The focused checker validates the bound shell, actual native sizing loop, thirty or more accepted extent changes, all four dimension-change combinations, at least four width reversals, return to the requested client size and cursor restoration. It reads the captured physical ink for the symmetric three-dot More glyph at the end of the command bank. The midpoint should stay 22 DIPs from the right edge at every captured width. It checks every retained held frame for a stable physical inset and rejects missing acquisitions, absent ink or incomplete odd/even width coverage.

The offline check uses Python 3 and the Windows Cabinet decompressor. It also accepts equivalent lossless `fN.bgra` files on other operating systems. Provide a published shell hash explicitly. The local capture and reports remain under ignored artifacts.

```powershell
python -B ./native/ui_gpui/tests/score_corner_commands.py ./artifacts/geometry-held-edge/viewport/viewport-release-corner-br-v --shell-sha256 <expected-shell-sha256> --output ./artifacts/geometry-held-edge/viewport/viewport-release-corner-br-v/right-commands.json
```

At 96 DPI the regression presented as a 22-pixel right inset on even widths and a 23-pixel inset on odd widths. A passing capture has a 22-pixel inset on both parities. The full local scene scorer independently registers the other four trailing commands, responsive headings, central controls, picture, rail, ring and window contour. WGC samples and physical panel scanout have different timing.

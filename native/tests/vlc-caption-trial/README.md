# Private VLC caption experiment

This worker tests whether VLC's own bottom text can clear the transport while the picture stays fitted to the full client. Nothing in the standard worker, playback DLL, launchers, runtime or preferences depends on the trial.

**Scope the run to a file you have checked.** Use one local MKV with a single ordinary, bottom-aligned text track. An S_TEXT/UTF8 or ASCII track can carry embedded positioning commands. The public track metadata cannot reveal those commands. Setting the file path below confirms that the cues have been checked for such commands. Use a private folder without subtitle sidecars. Preserve the media hash alongside the recording.

## Build and compare

In PowerShell 7, set `$tree` to this source checkout, `$project` to the upstream inputs, `$runtime` to the playback package root, and `$out` to a new private directory.

```powershell
& "$tree/native/tests/vlc-caption-trial/Build.ps1" -VlcSource "$project/upstream/vlc" -VlcRuntime "$runtime/runtimes/vlc-x64" -Output $out
```

The script applies `worker.patch` to scratch copies of three hash-checked source files. It builds the separate worker with `MEDIA_VLC_CAPTION_TRIAL`, runs the headless policy and hash checks, and writes a receipt. No VLC build or Rust build is needed. The original DLLs are unchanged.

Use a fresh shell process for each run. Set the two variables only in that process's environment. Pass the same absolute Windows path, including letter case, as the value of `--open`.

| Setting | Value |
| --- | --- |
| `--backend` | `vlc` |
| `--worker` | Path to `MediaPlayer.VlcCaptionTrial.exe` |
| `MEDIA_PLAYER_VLC_PLAIN_CAPTION_FILE` | Absolute path to the checked MKV |
| `MEDIA_PLAYER_VLC_CAPTION_TRACE` | Optional new CSV path in the private capture directory |

Without file confirmation the experiment remains disabled. The trace reports worker QPC, selected track IDs, client size, DPI, screen insets, published video dimensions and last submitted margin. Rows are written on change up to 2,048 times. A `submitted` or `unchanged` row reports a VLC variable request or readback. Neither establishes actual subtitle position. Record the cue, rail and picture landmarks together, including the first frame, paused and playing resize, F11, hidden controls and interrupted reveals. Repeat on the same files with the ordinary worker. Test a second track, disabled subtitles, an external subtitle, an unconfirmed file and media with no subtitle as negative controls.

## How it works

The dispatched worker checks its authenticated parent's hidden, disabled one-pixel STATIC anchor and the existing composition extent. It admits one selected flat, unrotated video stream whose dimensions match the square-pixel surface and one selected `subt` text stream with a known encoding. It rejects ambiguous streams, other formats, a menu title, an unknown composition target and an existing margin owned by another caller. Requesting an external subtitle disarms the experiment.

At the first composed picture the trial hashes the loaded `libvlc.dll`, `libvlccore.dll` and private D3D11 plugin. Only the pinned 3.0.24 build can reach the internal calls. Declarations come from the pristine VLC headers. The worker follows `lib/video.c:GetVouts` and releases the input, outputs and list in the same update. The integer `sub-margin` callback queues the change on the video output thread. It never changes stored VLC preferences. Both supported shells use the same worker.

The clearance uses the shared regular or maximized footer height and an 18-DIP gap. It subtracts natural letterboxing and VLC's ordinary four-percent vertical text margin. A hidden footer retains the same clearance. A very small window or a lift larger than a third of the picture receives no adjustment. The worker samples on existing status publications, including its 200 ms heartbeat. Clearance can lag a resize or initial cue. It cannot see GPUI's Home preview, compact mode, actual opacity or per-cue alignment. Use this trial only in the regular playback view and fullscreen. The internal exports are outside the public LibVLC API and require a new review for every runtime change.

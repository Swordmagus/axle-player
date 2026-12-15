# Deprecated / Archived Prototype — Iced Comparison Shell (BUG-031)

> **Status: DEPRECATED / ARCHIVED COMPARISON PROTOTYPE**
>
> This Iced shell is retained solely as a historical single-window composition comparison artifact.
> The active, shipping UI is [`../ui_gpui/`](../ui_gpui/). Do not add new product features here;
> idle/paused timer suspension (`BUG-017`) is applied to prevent background CPU burn when running legacy comparisons.

# Iced playback comparison on Windows

Run the [paired builds and headless checks](../playback_client/README.md#rebuild-and-check) with the same playback DLL and source hashes. Use a fresh output folder and a unique `--test-window-title`. The shell accepts one `--open` path and `--backend vlc` or `--backend mpc-native`.

## Composition and controls

The window thread owns the native player. Iced uses its usual event loop, text renderer and widgets. The window compositor requires DX12 and premultiplied BGRA. One DirectComposition target contains a black backing, the borrowed decoder surface and Iced’s UI swap chain, in that order. A one-pixel swap chain supplies the backing once. The window remains opaque. The video transform uses the physical size of the UI frame and the shared full-client aspect fit. The compositor submits the UI flip and then commits the tree. Their appearance in the same desktop frame still needs measurement.

Space toggles playback. Left and Right skip back 10 seconds and forward 30 seconds. Up and Down change volume by five points unless a slider handles the key. M toggles mute. F11 toggles fullscreen and Escape exits it. The rail previews a drag and submits the seek on release. The title and transport use the native visibility policy, including reduced motion. They remain visible while paused, during a drag or under the pointer. Polling continues while hidden. An unchanged hidden layer requires no new UI submission.

Native MPC text cues use the polled playback position while playing or paused. Iced centers white text on a dark backdrop 18 DIP above the footer or the picture’s lower edge, whichever is higher. The caption stays there while the controls fade. During a cue, Iced fades the control colors individually and keeps the UI visual at full opacity. Hidden controls are omitted. A cue change or clear triggers a new submission even while the controls are hidden. VLC retains its own subtitle rendering.

This shell retains its native window frame, simplified title, opaque play-button center and inline volume slider. Native MPC bitmap subtitles, SSA/ASS styling, subtitle track selection, the library, menus and UI Automation are outside this comparison.

## Recording

Use a private `--trace` log for bridge geometry events, command acceptance and errors. An `iced-qpc` line timestamps the following shell log entry. Set `MEDIA_PLAYER_PRESENT_TRACE` to a new CSV path to capture successful frame submissions. The first seven fields follow the GPUI viewport recorder.

| Field | Measurement |
| --- | --- |
| `width`, `height` | Physical dimensions of the UI frame |
| `begin_qpc` | Entry into the compositor after Iced widget layout and drawing |
| `render_qpc` | UI GPU commands submitted, immediately before the pre-present notification |
| `present_qpc` | Return from the wgpu UI present call |
| `commit_qpc` | Return from the DirectComposition commit |
| `copied_ui_pixels` | Zero explicit inter-surface pixel copies by the application |

Additional columns record the source generation and extent, requested picture rectangle, control opacity, input enablement and latest playback poll. `caption_visible` and `caption_revision` identify submitted native MPC text cues without logging their content. Empty fields mean unavailable. Capture and score the source landmarks, rail, ring and captions independently with Windows Graphics Capture. An Iced screenshot contains only the UI. CPU timestamps and requested geometry cannot establish GPU completion, displayed pixels, decoder timing or end-to-end latency.

For each engine, measure a fixed-size fade and an interrupted reveal, hover over the rail and hold a drag beyond the idle timeout. Check the first acquired frame after each border movement and each direction of F11, then repeat paused. Check Escape return, key repeat, pointer capture, seek and volume against the trace and the displayed player. Preserve missing and failed samples. Disable tracing for resource comparisons.

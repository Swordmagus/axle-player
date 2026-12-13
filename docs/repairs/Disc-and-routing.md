# Axle Player for Windows · disc and routing preview

The GPUI executable and native bridge use the same C++ controller for automatic and explicit routes. The desktop shell forbids unsafe Rust at crate level. The client exposes safe wrappers around Windows and the native ABI. Its foreign interfaces are still unsafe internally and need review when the ABI changes.

## Opening media

- **Media → Open multiple files…** builds an ordered list. Add, remove or reorder entries before Play. A single media file can take an external subtitle. A draft does not start playback until Play.
- **Media → Open disc…** accepts a Blu-ray root, BDMV directory, DVD folder or a supported optical drive. Home opens the authored menu. Use the arrows and Enter for selection and P for the Blu-ray popup. The lower-left Home button is specific to Blu-ray. Individual movie streams opened as files do not request navigation.
- **Media → Open network stream…** allows an explicit one-stream handoff to the VLC worker. For a seekable MP4 whose index is at the end of the file, the server should honor HTTP byte ranges. A local file opened afterwards uses the original preference. The dialog does not add the stream to the saved queue or history.
- **Media → Open capture device…** offers default camera and desktop preview. Select a source and start it explicitly. Press Stop to end it. This build has no tuner setup, device list, capture quality configuration or recording workflow.

The worker handles authored Blu-ray, optical CD formats, explicit preview and network playback. Native MPC can use its DVD navigator. The full player can switch from a preferred file engine to the worker for a disc, without changing the saved file preference. The MPC component edition cannot run the VLC-only operations. It contains the same bridge with adapters compiled in. The external MPC-HC compatibility path remains manually selectable when available.

## Routing and output

For an automatic local file, the source reader and display query feed a bounded eligibility pass. Decisions include rejected candidates, chosen path, selection reason and time up to the decision. Decoder startup and output readiness are separate events. Eligibility includes the installed package, requested source type, protected-source evidence, base-layer compatibility and explicit choices. A retry requires a recognized host startup failure and retirement of the failed pipeline. A stale result cannot take the newest pending request. The route does not assume that every installed engine can handle every stream.

PQ, HLG, HDR10 and Dolby Vision routing distinguish declared transfer, bit depth, display state and available fallback evidence. A 12-bit source alone cannot establish HDR. Unknown or limited evidence stays explicit. The first signalled audio track can differ from the active decoder. Neither a supported transfer function nor a Dolby codec identifies physical display calibration or an Atmos endpoint.

The VSR button is conditional on eligible active native MPC presentation, input size, selected NVIDIA adapter, driver preference and renderer support. It requests a renderer setting and checks the reported state. Quality remains under driver control. The Windows driver preference lookup is undocumented and fail-closed. A missing control can reflect failed detection. A confirmed toggle alone cannot certify GPU enhancement. This release provides no libVLC or external MPC-HC VSR integration.

## Reproducing the full build

Use the prepared read-only inputs and the isolated cache documented in the native build guide. First run native/ui_gpui/tools/Build-IsolatedWorker.ps1 with the trusted Geometry runtime receipt, this checkout's native tree, the local LLVM-MinGW bin folder and a new output directory. Feed that worker receipt into native/ui_gpui/Build.ps1. Use the matching GPUI Windows patch. Never modify an upstream junction. Preserve the emitted input manifest.

BD-J discs require a private JVM. Use the unmodified [Temurin Windows x64 JRE 17.0.21.1+2](https://github.com/adoptium/temurin17-binaries/releases/tag/jdk-17.0.21.1%2B2) and both libbluray 1.4.1 JARs from the verified VLC package. Run tools/disc/Prepare-BdjRuntime.ps1 with -ReleaseRoot pointing to the directory containing runtime, -JreZip and -VlcAccess pointing to the local trusted inputs. Recheck the bundle with -ReleaseRoot and -VerifyOnly. It validates all 318 entries and the Eclipse JVM publisher. Keep the original notices and legal directory. The worker verifies the executable subset before loading BD-J and changes its own environment only. It does not install Java or add a machine-wide class path. Do not redistribute third-party runtimes without reviewing their own terms. This source archive includes no runtime binaries or decoded reference assets.

Run the native contract driver with scope all and the full receipt. The separate desktop tests require a Windows desktop and disposable profiles. Test-Panel-Stream.ps1 needs the matching receipt, a fresh output directory, backend, mode, source and any required second input. Use a synthetic subtitle-bearing file for Fallback. For Stream, pass the port written by LoopbackSeek.py as the second argument. LoopbackSeek.py serves only the synthetic rec709.mp4 test fixture and exits after one minute or when the sibling .stop marker appears. These scripts and Python are development tools only.

This preview is for Windows x64. No Linux or macOS target, certification of Dolby Vision or Atmos, physical HDR calibration or universal format guarantee is implied.

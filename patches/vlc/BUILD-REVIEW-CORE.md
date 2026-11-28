# Rebuild the private VLC core and Direct3D 11 output

The player embeds a private x64 VLC 3.0.24 distribution. This recipe builds its C core, MMDevice audio output and optional Direct3D 11 video output using the MinGW64 MSVCRT ABI. The normal player build uses the prepared runtime.

1. Obtain the pristine VLC 3.0.24 release source or the exact revision `6de05adcbaf2e8b85fe86aad4169393098628119`. Use LF source files. The script checks the upstream source hash before changing its build copy. [VideoLAN source revision](https://github.com/videolan/vlc/tree/6de05adcbaf2e8b85fe86aad4169393098628119)
2. Use an MSYS2 **MINGW64** shell with GNU Make, Git, pkg-config, MinGW GCC/G++, binutils and the MinGW64 development headers. The tested toolchain used GCC 16.2.0-7, binutils 2.47-4, make 4.4.1-3, Bash 5.3.20-3, MSYS2 runtime 3.6.12-1 and MinGW-w64 CRT and headers 14.0.0.r598.ge3d18511f-1. A Git checkout also needs VLC's bootstrap prerequisites, including Autoconf, Automake, gettext, libtool and autopoint. The release source includes the generated configure script.
3. Keep the numbered resize, embedded-host and frame-step patches beside `frame-seek.patch` and `build-review-core.sh`. Supply the AMD AMF 1.5.2 headers archive as the third argument to build the output module. Its SHA-512 is pinned to VLC's contrib receipt. Omitting that argument builds the core and MMDevice audio output. [AMD AMF 1.5.2 headers](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/releases/download/v1.5.2/AMF-headers-v1.5.2.tar.gz)
4. Run the command below with a new destination whose parent directory exists. Set `JOBS` to limit parallel compilation if needed.

```sh
bash build-review-core.sh /c/src/vlc-3.0.24 /c/build/vlc-review /c/src/AMF-headers-v1.5.2.tar.gz
```

Both builds produce `build/src/.libs/libvlccore.dll` and `build/modules/.libs/libmmdevice_plugin.dll`. Install the latter under `plugins/audio_output`. The three-argument build also produces `build/modules/.libs/libdirect3d11_plugin.dll` for `plugins/video_output`. The renderer keeps the native D3D11 decoder and AMD scaler interfaces enabled. The script checks patch and source hashes before compilation. The linker explicitly enables dynamic base, NX and high-entropy VA, and zeros the PE timestamp. A fixed source epoch and generic compile identity keep VLC's embedded build string independent of the host account, hostname and build clock. Use two new output directories and compare all three SHA-256 hashes with the same toolchain. Compiler or toolchain changes require a new binding.

The base `frame-seek.patch` is the existing review-export input with SHA-256 `c4e3693c0dd47f5393bc5d44337d129449115df8eb3f45fb1226743f351a5ee5`. It adds exact displayed-picture time and ordered seek/frame stepping. The numbered prerequisites extend it.

- `0001-mmdevice-destroy-init-semaphore.patch` releases the initialized MMDevice semaphore on the success path. The recipe verifies and compiles the patched audio output.
- `0002-redraw-on-host-resize.patch` wakes the video output through a session-owned event and schedules a redraw of its retained paused picture.
- `0003-fit-embedded-host.patch` fits the legacy Windows event window and picture child to the accepted host.
- `0004-frame-step-owner-lock.patch` serializes frame-step occupancy and completion through the owning vout/decoder synchronization.

`0005-d3d11-recover-failed-preparation.patch` fits the GPU viewport on the initial picture after device creation. A failed scale, tone-map or render-target creation leaves the last presented picture in place. A later preparation retries a missing render target. The decoder's shared device mutex is released on the scaler and tone-mapper error paths.

`0006-paused-video-preroll-pts.patch` fixes paused seeks on reordered video. The decoder checks the presentation timestamp of each decoded picture. Near the end of a file it drains delayed pictures and reports the time of the final picture it can display. This patch belongs to the core and is built with either invocation.

`0007-d3d11-color-target.patch` removes a depth-stencil texture allocation on resize and a depth clear on every displayed frame. VLC's video and subtitle draws bind the color render target with a null depth view. The renderer retains its depth-disabled state and still checks that the color target is ready before presenting.

`0008-fit-before-present.patch` checks the embedding window's accepted size just before Direct3D presents. If the window changed after preparation, VLC prepares the same picture and subtitle once at the new size. A failed target or vertex update stays pending for the next preparation. The isolated output leaves the Windows taskbar preview to its host. This patch is built with the output module.

For the hidden Windows resize regression, set `VLC_REVIEW_TEST_RESIZE_PRESENT=1` for a separate build of the output module. Then run `tests/Test-PausedResizePresent.ps1` with `-RuntimeDirectory` pointing at a prepared private VLC distribution, `-InstrumentedPlugin` at that separate DLL, `-VlcSource` at the pristine tree, `-FFmpeg` at an FFmpeg executable with libx264, and `-OutputDirectory` at a new directory. The test pauses between picture preparation and presentation, changes the native window size and checks the submitted viewport. It also holds a vertex-update failure through a resize, verifies recovery and resumes playback with both automatic and software decoding. The launcher uses the ordinary build.

## WinUI composition output

`0009-composition-surface.patch` adds a windowless output to the existing D3D11 module. Use the three-argument build above. The shell owns the composition surface, a manual-reset first-present event and a four-byte mapping. The isolated backend copies those three handles into its own worker. The module creates one flip-model swap chain for that surface. VLC uses its existing decoder, GPU color conversion, subtitle draw and HDR metadata submission. Buffer dimensions follow VLC's square-pixel display size, including sample aspect and orientation. The worker publishes that extent in the mapping and signals readiness after successful presentation. It posts the registered MediaPlayer.CompositionChanged.v1 message to the owning top-level window when the extent or readiness changes, including teardown. The consumer rechecks its current mapping and event on each notification. A host without the three composition properties uses ordinary embedded video. [Handle contract](../../native/src/vlc_composition_contract.h)

Place the rebuilt DLL at `runtimes/vlc-x64/plugins/video_output/libdirect3d11_plugin.dll` in the private runtime. This patch preserves the module exports and options. Build the matching parent and worker from the same source. The packaged launcher supplies the existing C++ compiler and link options.

To exercise the producer with a hidden compositor target, compile the following from the project root using x64 LLVM-MinGW. Run the executable with the private runtime directory, matching worker executable, video path and expected square-pixel display width and height. Add `--legacy` to check the embedded HWND route on the same runtime. The test waits for a real successful present, pauses, changes the hidden host size, resumes and checks the worker exit. It verifies the delivered extent, control behavior, renderer child count, one first-present wake and one teardown wake. The embedded control receives neither wake. Pixel, color and subtitle appearance require a separate visual check. [Native test](../../native/tests/vlc_composition_output.cpp)

```cmd
clang++ -std=c++20 -O2 -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -municode -static native\tests\vlc_composition_output.cpp native\src\isolated_vlc_backend.cpp -ldcomp -lole32 -luuid -lshell32 -luser32 -ladvapi32 -o vlc-composition-test.exe
```

## Bounded resize, source timing and diagnostic verification

`0010-retained-resize-and-preroll.patch` requests one immediate redraw per accepted resize and lets the ordinary paused redisplay deadline retry a failed preparation. It releases retained preroll pictures when the output disappears. `0011-bounded-host-and-backbuffer.patch` bounds the legacy event-window fit, verifies dimensions before a changed presentation, removes redundant first preparation work and releases the output's bound render target before resizing the swap chain.

- Run `tests/Test-PausedVfrPicture.ps1 -VlcRuntime <private-runtime> -VlcInclude <pristine-source>/include -Ffmpeg <ffmpeg.exe> -OutputRoot <existing-output-parent>`. The matching `ffprobe.exe` must be next to FFmpeg. The test compares actual paused luma and displayed picture timestamps against independently indexed media.
- Run `tests/Test-PausedResizePresent.ps1` as described above with a separately instrumented D3D11 module. The driver admits complete traces with zero dropped rows and timeouts and reports which automatic decoder path supplied the pictures. In a successful run the forced preparation failure recovers while the same picture is paused.
- Build `tests/host_resize_wait_test.c` with a Windows C compiler and `-I <new-build>/source/src/video_output`. Run the executable directly. It exercises coalescing, callback retirement, sleeping-only wakeups and active-output size changes.
- Build `tests/resize_trace_integrity_test.c` using x64 LLVM-MinGW `clang -std=c11 -municode -DUNICODE -D_UNICODE`. Pass a fresh existing local output folder, preferably longer than 260 characters. It checks the diagnostic's 2,048-row bound, an intentional timeout, counted overflow, failed-write publication and handle balance. An error message about the deliberately failed trace is expected.
- In the hidden composition test, `--early-pause <extended-subtitle-path>` exercises Pause during Opening, cached track reads and selection of a real external subtitle. `--fallback` tests an offered surface with a private, pre-composition D3D11 module that ignores it. This test checks actual HWND size, retained position and resume after the paused resize.

`0012-renderer-format-and-host-status.patch` retries a rejected 10-bit composition format on the same supplied surface using an 8-bit format. A marked host reports whether its bounded fit was sent, queued or failed. The first-picture path retries a failed request and leaves the existing native sizing path available to unmanaged windows. The recipe checks the final four affected source files before compilation.

The packaged worker uses its own Win32 manifest and shares the composition contract header with the shell. Install all three source-built DLLs together in the runtime with the pinned module index. The unchanged module identity, options and exports permit reuse of that known index; validate it with the normal startup flags and bind the actual loaded modules when changing the overlay.

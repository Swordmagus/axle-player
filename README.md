# Axle Player

Axle Player is a Windows desktop media player with a Rust and GPUI interface and a native C++ playback controller. This repository starts with the existing development history through `d859edab5b02e6eca857760db70e1471ec06ed41`.

See the [repair review](docs/repairs/2026-12-13.md) for the preview hashes, measured results and all 63 release findings. The [verification guide](docs/repairs/README.md) covers the test suites and optional release metadata check.

See [Disc and routing preview](docs/repairs/Disc-and-routing.md) for the four opening tabs, Windows routing rules, renderer limits and private BD-J dependencies.

## Source layout

| Directory | Responsibility |
|---|---|
| [native/ui_gpui](native/ui_gpui) | Windows interface, Rust-to-C++ bridge, build and desktop tests |
| [native/playback_client](native/playback_client) | Rust playback state, routing, queue and bridge tests |
| [native/src](native/src) | C++ controller, media metadata and playback backends |
| [native/tests](native/tests) | Native regression tests and probes |
| [patches](patches) | Project modifications for external playback components |

## Run the standalone tests

Run this from the repository root with Python 3 on your path.

```powershell
python -B -m unittest discover -s native/ui_gpui/tests -p test_bug_report.py -v
```

The receipt-bound client tests use PowerShell 7, Rust, LLVM-MinGW and a trusted local release with its matching build receipt. See the [client test instructions](native/playback_client/README.md) and [desktop test instructions](native/ui_gpui/README.md).

## Build on Windows

Use Windows x64, PowerShell 7, Git, Rust with the `x86_64-pc-windows-gnullvm` target, and LLVM-MinGW. The [GPUI build script](native/ui_gpui/Build.ps1) stages the pinned GPUI revision in a dedicated output directory. `NativeSource` identifies this repository's `native` directory. `SharedProject` points to the prepared local dependency tree. `RuntimeReceipt` identifies the compatible local playback runtime, worker and renderer. The current full-shell builder also uses approved local reference assets from that runtime. Obtain the required inputs as a set and keep them separate from the tracked source. The standalone tests above run without the runtime.

## Contribute

Start from `main`, create a focused branch, and open a draft pull request when a change is ready for review. Include the problem, changed behavior, tests run and verified binary hashes for claims about playback or resource usage. Use a disposable profile and generated media for tests. Keep personal libraries, recordings, credentials, local runtime files and diagnostic logs outside Git.

The first priorities are reliable profile saves, explicit playback command results, repeatable CPU and RAM measurements, and verification of the packaged dependencies. Track the work in the [Axle Player project board](https://github.com/users/Swordmagus/projects/2/views/1).

The repository includes the existing [GPLv3 license](LICENSE). External dependencies have their own licenses and notices.

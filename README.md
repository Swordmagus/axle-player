# Axle Player

Axle Player is a Windows x64 desktop media player with a Rust GPUI interface and a native C++ playback controller.

**Status:** active development. This source snapshot matches the AF66 Windows preview from 13 December 2026 (source ID `3043D0092A74`). It is a development build, not a stable release. The current verification and known limits are in [the AF66 review](docs/repairs/AF66.md).

## Current state

- The AF66 preview passed 13 visible return checks on each of VLC and native MPC after roughly one hour in the background.
- The reported run also passed release checks, Clippy, 50 playback-client tests, 83 UI-shell tests, and selected native, ABI, and live-session checks.
- The latest ledger has 7 verified items, 9 partial items, and one unresolved issue. See the review for scope and evidence.
- The video workload still exceeds the project's 100 MB working-set target. The reported P95 was 347.5 MB on VLC and 236.4 MB on native MPC.

These are results from one Windows machine and the listed scenarios. They do not establish full feature parity, vendor certification, or support for other operating systems.

## Architecture

| Directory | Responsibility |
| --- | --- |
| [native/ui_gpui](native/ui_gpui) | Windows interface, Rust-to-C++ bridge, build scripts, and desktop checks |
| [native/playback_client](native/playback_client) | Playback state, routing, queue, and bridge tests |
| [native/src](native/src) | C++ controller, media metadata, and playback backends |
| [native/tests](native/tests) | Native regression tests and probes |
| [patches](patches) | Project changes for external playback components |

VLC and native MPC are the integrated backends. An optional MPC-HC compatibility route remains available for functions supplied by the original player. Backend availability and format support depend on the selected package and local runtime.

## Build

The full build targets Windows x64 and requires PowerShell 7, Git, Rust with the `x86_64-pc-windows-gnullvm` target, LLVM-MinGW, and the matching prepared playback dependencies and runtime receipt. See [GPUI build instructions](native/ui_gpui/README.md) and [playback-client build instructions](native/playback_client/README.md).

Prepared runtime binaries, decoded reference assets, personal media, and local profiles are intentionally not part of this source snapshot. A full build needs authorized copies of its external inputs. The standalone Python check can run without those inputs:

```powershell
python -B -m unittest discover -s native/ui_gpui/tests -p test_bug_report.py -v
```

## Contributing

Read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a change. Keep reports reproducible, identify the exact build for playback claims, and use generated media. Do not commit credentials, personal media, runtime bundles, profiles, recordings, or machine-specific logs.

Public repositories allow anyone to read, fork, and propose changes. Direct write access should remain limited to the owner and collaborators the owner invites. Protect `main` with pull-request rules and prevent force-pushes and deletion; see [CODEOWNERS](.github/CODEOWNERS) for the review owner.

## Security and privacy

Do not put credentials or personal data in issues or pull requests. Report vulnerabilities privately as described in [SECURITY.md](SECURITY.md).

## License

The project is licensed under GPL-3.0-or-later; see [LICENSE](LICENSE). External dependencies and playback components retain their own licenses and notices. Review those terms before building or distributing a package.

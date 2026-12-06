# Media Player GPUI frontend

See [the shared playback client](../playback_client/README.md) for the controller boundary, build order, headless tests and Windows Iced comparison. Keep the two sibling source directories together when staging GPUI.

The Windows frontend uses GPUI from the Zed 1.31.0 revision pinned in **Build.ps1**. The C++ bridge shares the existing playback controller and presentation policy. Its two validated routes are the project's LibVLC worker and the in-process DirectShow graph using LAV Filters and MPC Video Renderer. The MPC-HC compatibility route is available for workflows using the original player's advanced features.

The build uses Rust 1.100.1 with the **x86_64-pc-windows-gnullvm** target and the installed LLVM-MinGW compiler. GPUI's Windows renderer patch lives under **gpui_windows**. The release build uses FXC if available and the local D3DCompile driver otherwise.

Run **Build.ps1** from PowerShell 7 with **BuildRoot** pointing to an isolated writable cache, **NativeSource** pointing to this checkout's **native** folder, **SharedProject** pointing to the project folder containing the read-only upstream inputs, and **RuntimeReceipt** pointing to the verified Geometry Candidate build receipt. The script stages the Rust crate with its pinned GPUI dependencies, builds the bridge, and writes the runtime and hash receipt. Add **-Offline** when dependencies are cached.

The full executable accepts **--backend vlc**, **--backend mpc-native**, and **--backend mpc**. The build also produces an **mpc-components** folder with its own **Launch Media Player.cmd**. That package includes the GPUI shell, playback bridge and assets, LAV Filters, MPC Video Renderer, and the bundled graphics dependency. It starts with the component-only MPC engine and exposes the engines present in its package. An optional **-OutputRoot** keeps the packaged binaries separate from the shared build cache.

Run **Test-UI.ps1** with the release build receipt, a local video fixture longer than 35 seconds, the existing owned-window bounds helper and a fresh output directory. It starts each requested engine with a private profile, invokes the rendered controls through Windows accessibility, and sends shortcut messages only to its own player window. The result binds the checks to the shell, bridge, fixture and test script hashes.

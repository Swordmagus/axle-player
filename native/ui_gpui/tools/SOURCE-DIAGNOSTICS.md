# Developer source diagnostics

From the trusted Windows checkout, start the watcher with PowerShell 7, Python 3.11+, Rust and LLVM-MinGW on PATH.

~~~powershell
pwsh -File ./native/ui_gpui/Watch-SourceDiagnostics.ps1
~~~

The first scan checks the active GPUI Rust shell, the playback client, the Windows renderer and the native C++ player translation units. Subsequent scans run every ten seconds. A changed C++ source gets its own syntax check. A shared header change rechecks the translation units that use the native headers. Rust changes trigger metadata checks of the affected crates and the shell. A single background compiler job coalesces edits made during a check. The watcher uses the release dependency fingerprints and compiled shaders from the last pinned project build. It records unavailable inputs until the matching offline build is available. Rust and C++ diagnostic checks write temporary outputs in a private directory.

Use the same private profile as the running player to surface source warnings and errors in its diagnostic panel. For an isolated source stage, pass its actual native directory, the project containing the shared upstream headers, and the warmed build cache.

~~~powershell
pwsh -File ./native/ui_gpui/Watch-SourceDiagnostics.ps1 -NativeSource $nativeSource -SharedProject $project -BuildRoot $buildCache -ReportDirectory "$profileRoot/userdata/diagnostics"
~~~

Standalone output defaults to `artifacts/source-diagnostics`. Four 1 MiB UTF-8 files rotate under `source-watch-00.jsonl` through `source-watch-03.jsonl`. Records share the runtime schema. Sort by `unix_ms`, then `session` and `sequence`. A compiler diagnostic includes its severity, project-relative source, line, column, compiler code when available, and reported cause. The source fingerprint identifies the inputs observed by that scan. A build-log diagnostic uses its observation time and leaves its source build unknown. The watcher tails the bridge and release shell build logs from startup. Supply additional trusted build logs with `-BuildLog`.

For a focused pass or a repeatable regression, run the following commands. Give the regression a new output directory. It verifies four actual scan cycles, a clean source, an unchanged interval without compiler work, real C++ and Rust errors, a linker failure and recovery after both sources are fixed.

~~~powershell
pwsh -File ./native/ui_gpui/Watch-SourceDiagnostics.ps1 -Once -File src/media_probe.cpp
python -B ./native/ui_gpui/tests/test_source_diagnostics.py ./artifacts/source-watch-test-01
~~~

The checker covers authored native player and GPUI sources. Actual build logs supply linker and build-script failures. Runtime playback faults, output fidelity and operating-system events require their own observations.

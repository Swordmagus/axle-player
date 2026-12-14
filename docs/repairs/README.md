# Reviewing the Windows player preview

[The AF66 preview review](AF66.md) is the current status summary. [The earlier repair review](2026-12-13.md) documents a previous build and is retained as historical evidence. Use a throwaway profile and generated fixtures for review. Keep runtime inputs and test output outside the source tree.

## Verification on a prepared Windows builder

Use a new output folder for each run. The full run requires the declared Windows build inputs and a pinned runtime. Set the variables to the existing builder locations. The dependency inventory accepts an independently recorded hash of the trusted build receipt.

```powershell
$ui = 'native/ui_gpui'
python -B "$ui/Test-Contracts.py" --scope all --receipt $receipt --build-root $cache --shared-project $project --output $run
python -B "$ui/tools/check_dependencies.py" --receipt $receipt --receipt-sha256 $approvedReceiptHash --cargo-home "$cache/cargo-home" --output $inventory
python -B "$ui/tools/verify_releases.py"
python -B "$ui/tools/check_releases.py" --inventory $inventory --sha256 $approvedInventoryHash --output $versionReport --online
```

The release checker reads [GitHub release metadata](https://docs.github.com/en/rest/releases/releases#get-the-latest-release) and the [VideoLAN Win64 directory](https://download.videolan.org/pub/videolan/vlc/last/win64/). Without `--online` it makes no requests. It reports local versions, remote versions and provenance differences. Exit 1 flags a newer stable release. Exit 2 indicates missing or unrecognized evidence, failed requests or invalid input. Always read the individual rows, including local development versions that compare higher than a release. A numeric match does not authenticate the binary.

Keep upgrades separate from diagnostic changes. Verify upstream hashes and publisher signatures, rebuild from the reviewed pins and repeat a full two-engine session, the component-only session, playback, scrubbing, captions and shutdown before accepting any decoder change.

## Desktop and memory checks

Run `Test-Session.ps1` with `-RequireFull` and again with `-ComponentOnly`. Use the engine-specific receipts and a captioned test file. Exercise `Test-UI.ps1` with menus, library input modes, queue rejection, scrubbing, Mini and captions in separate output directories. Recheck the actual display scale and accessibility mode before interpreting captures. The PowerShell drivers need an idle test desktop.

For each workload record the app and every owned worker by PID, creation time and executable hash. Sample process-tree working set, private commit and dedicated and shared GPU usage separately. Report mean and P95 CPU as a fraction of machine capacity. Compare settled Home, Stop after retirement, silent audio, paused video, 1080p SDR, 4K, captions and software decode. Keep five independent 60-second runs, alternate visible and covered windows and retain failed or incomplete samples.

If a core becomes persistently busy, capture a CPU stack trace with [Windows Performance Recorder](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/built-in-recording-profiles) while the condition is present. Compare allocation types before and after retirement with [VMMap](https://learn.microsoft.com/en-us/sysinternals/downloads/vmmap). Keep all captures local. Do not infer a leak from an intentionally retained paused frame.

#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Receipt,
    [Parameter(Mandatory)][string]$OutputRoot,
    [string]$LlvmMinGw='C:/Langs/C++/LLVM-MinGW/bin'
)

# Run from a fresh pwsh so PATH and Cargo overrides remain local to this test.
$ErrorActionPreference='Stop'
$ref=Get-Content -LiteralPath $Receipt -Raw | ConvertFrom-Json
$bin=Split-Path $ref.shell
$bridge=Join-Path $bin 'MediaPlayer.PlaybackBridge.dll'
$native=(Resolve-Path "$PSScriptRoot/..").Path
if ((Get-FileHash -LiteralPath $bridge).Hash -ne $ref.bridgeSha256 -or
    (Get-FileHash -LiteralPath $ref.shell).Hash -ne $ref.shellSha256) { throw 'Candidate changed' }
if (Test-Path -LiteralPath $OutputRoot) { throw 'Use an empty, new test output path' }
$OutputRoot=(New-Item -ItemType Directory -Path $OutputRoot).FullName

$tested=@("$PSScriptRoot/Cargo.toml","$PSScriptRoot/Cargo.lock","$PSScriptRoot/build.rs")
$tested+=Get-ChildItem -LiteralPath "$PSScriptRoot/src" -Recurse -File -Filter '*.rs' |
    Select-Object -ExpandProperty FullName
$tested+=@("$native/ui_gpui/bridge.h","$native/src/backend.h")
$hashes=@(Get-FileHash -LiteralPath $tested | Select-Object Path,Hash)
foreach ($source in $hashes) {
    $suffix='\'+[IO.Path]::GetRelativePath($native,$source.Path)
    if (!($ref.inputHashes | Where-Object {
        $_.Path.Replace('/','\').EndsWith($suffix,[StringComparison]::OrdinalIgnoreCase) -and
        $_.Hash -eq $source.Hash
    })) { throw "The GPUI release did not record this revision of $suffix" }
}
$checks=@(Get-FileHash -LiteralPath "$PSScriptRoot/tests/bridge.rs","$PSScriptRoot/tests/native_diagnostic.rs",$PSCommandPath |
    Select-Object Path,Hash)
$env:MEDIA_PLAYER_NATIVE_DIR=$native
$env:MEDIA_PLAYER_BRIDGE_DIR=$bin
$env:MEDIA_PLAYER_TEST_ROOT=$OutputRoot
$env:CXX="$LlvmMinGw/clang++.exe"
$env:PATH="$bin;$LlvmMinGw;"+$env:PATH
$env:CARGO_TARGET_DIR=Join-Path $OutputRoot 'target'
$env:CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER="$LlvmMinGw/x86_64-w64-mingw32-clang.exe"
$env:LIBRARY_PATH=(rustc --print sysroot)+'/lib/rustlib/x86_64-pc-windows-gnu/lib/self-contained'
$env:RUSTFLAGS='-C link-self-contained=no'
$args=@('--locked','--offline','--release','--target','x86_64-pc-windows-gnullvm',
    '--manifest-path',"$PSScriptRoot/Cargo.toml",'--tests')
& cargo test @args *> "$OutputRoot/test.log"
$result=$LASTEXITCODE
Get-Content -LiteralPath "$OutputRoot/test.log"
foreach ($record in ($hashes+$checks)) {
    if ((Get-FileHash -LiteralPath $record.Path).Hash -ne $record.Hash) {throw 'Test sources changed'}
}
if ((Get-FileHash -LiteralPath $bridge).Hash -ne $ref.bridgeSha256) {throw 'Test bridge changed'}
[ordered]@{
    exitCode=$result
    testedBridge=$ref.bridgeSha256
    candidateShell=$ref.shellSha256
    sourceHashes=$hashes+$checks
    logSha256=(Get-FileHash "$OutputRoot/test.log").Hash
    scope='ABI, native policies, geometry, inputs and private profile. No active playback.'
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$OutputRoot/results.json"
if ($result) { throw 'The shared client regression failed' }

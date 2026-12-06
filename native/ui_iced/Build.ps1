#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$GpuiReceipt,
    [Parameter(Mandatory)][string]$BuildRoot,
    [string]$LlvmMinGw="C:/Langs/C++/LLVM-MinGW/bin"
)
$ErrorActionPreference='Stop'
$ref=Get-Content -LiteralPath $GpuiReceipt -Raw | ConvertFrom-Json
$bin=Split-Path $ref.shell
$bridge=Join-Path $bin 'MediaPlayer.PlaybackBridge.dll'
if ($ref.configuration -ne 'Release' -or
    (Get-FileHash -LiteralPath $ref.shell).Hash -ne $ref.shellSha256 -or
    (Get-FileHash -LiteralPath $bridge).Hash -ne $ref.bridgeSha256) {
    throw 'Choose an isolated Release package with the original GPUI shell and bridge.'
}
$exe=Join-Path $bin 'MediaPlayer.IcedProbe.exe'
if (Test-Path -LiteralPath $exe) { throw 'Use a fresh comparison package to keep the previous build.' }
$BuildRoot=(Resolve-Path -LiteralPath $BuildRoot).Path
$client=(Resolve-Path -LiteralPath "$PSScriptRoot/../playback_client").Path
$files=@("$PSScriptRoot/Cargo.toml","$PSScriptRoot/Cargo.lock","$PSScriptRoot/Build.ps1",
    "$client/Cargo.toml","$client/Cargo.lock","$client/build.rs")
$files+=Get-ChildItem -Recurse -LiteralPath "$PSScriptRoot/src","$client/src" -File -Filter '*.rs' |
    Select-Object -ExpandProperty FullName
$hashes=@(Get-FileHash -LiteralPath $files | Select-Object Path,Hash)
# Compare each shared source, allowing the candidate to use a clean copy.
foreach ($source in $hashes) {
    if (!$source.Path.StartsWith($client+'\',[StringComparison]::OrdinalIgnoreCase)) { continue }
    $suffix='\playback_client\'+[IO.Path]::GetRelativePath($client,$source.Path)
    $matched=@($ref.inputHashes | Where-Object {$_.Path.Replace('/','\').EndsWith($suffix,[StringComparison]::OrdinalIgnoreCase)})
    if ($matched.Count -ne 1 -or $matched[0].Hash -ne $source.Hash) {
        throw "GPUI and Iced client sources differ at $suffix"
    }
}

$target='x86_64-pc-windows-gnullvm'
$env:CARGO_HOME="$BuildRoot/cargo-home"
$env:CARGO_TARGET_DIR="$BuildRoot/target"
$env:CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER="$LlvmMinGw/x86_64-w64-mingw32-clang.exe"
$env:LIBRARY_PATH=(rustc --print sysroot)+'/lib/rustlib/x86_64-pc-windows-gnu/lib/self-contained'
$env:PATH="$bin;$LlvmMinGw;"+$env:PATH
$env:MEDIA_PLAYER_BRIDGE_DIR=$bin
$common=@('--manifest-path',"$PSScriptRoot/Cargo.toml",'--target',$target,'--locked','--offline','--release','--jobs','6')
& cargo rustc @common -- -C link-self-contained=no *> "$BuildRoot/iced-build.log"
if ($LASTEXITCODE) { Get-Content "$BuildRoot/iced-build.log" -Tail 60; throw 'Iced build failed' }

foreach ($item in $hashes) {
    if ((Get-FileHash -LiteralPath $item.Path).Hash -ne $item.Hash) {
        throw "Source changed during the build at $($item.Path)"
    }
}
if ((Get-FileHash -LiteralPath $bridge).Hash -ne $ref.bridgeSha256) { throw 'Playback bridge changed' }
Copy-Item -LiteralPath "$env:CARGO_TARGET_DIR/$target/release/iced-playback-probe.exe" -Destination $exe
[ordered]@{
    configuration='Release'
    shell=$exe
    shellSha256=(Get-FileHash -LiteralPath $exe).Hash
    cache=$ref.cache
    worker=$ref.worker
    workerSha256=$ref.workerSha256
    bridgeSha256=$ref.bridgeSha256
    mpcSha=$ref.mpcSha
    vlcSha=$ref.vlcSha
    compareToGpui=$ref.shellSha256
    inputHashes=$hashes
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path (Split-Path $GpuiReceipt) 'build-Iced.json')

#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$BuildRoot,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$LlvmMinGw = 'C:/Langs/C++/LLVM-MinGW/bin'
)
$ErrorActionPreference = 'Stop'
$build = Get-Content -Raw -LiteralPath $BuildReceipt | ConvertFrom-Json
$patch = (Resolve-Path "$PSScriptRoot/gpui_windows/player.patch").Path
$patchHash = (Get-FileHash -LiteralPath $patch).Hash
$pinned = @($build.inputHashes | Where-Object { $_.Path -match '[/\\]gpui_windows[/\\]player\.patch$' })
if ($pinned.Count -ne 1 -or $pinned[0].Hash -ne $patchHash -or
    (Get-FileHash -LiteralPath $build.shell).Hash -ne $build.shellSha256) {
    throw 'The supplied renderer patch or shell differs from its build receipt.'
}
$zed = Join-Path $BuildRoot 'zed'
$revision = & git -C $zed rev-parse HEAD
if ($LASTEXITCODE -or $revision -ne $build.gpuiRevision) { throw 'Unexpected GPUI revision.' }
& git -C $zed apply --reverse --check $patch
if ($LASTEXITCODE) { throw 'The pinned GPUI checkout does not contain the release patch.' }
if (Test-Path -LiteralPath $OutputDirectory) { throw 'Choose a fresh output folder.' }
$out = (New-Item -ItemType Directory -Path $OutputDirectory).FullName
$source = "$PSScriptRoot/tests/hdr_render.cpp"
$shader = "$zed/crates/gpui_windows/src/shaders.hlsl"
$includes = "$zed/crates/gpui_windows/src/alpha_correction.hlsl"
$test = "$out/hdr-render.exe"
& "$LlvmMinGw/clang++.exe" -std=c++20 -O2 -static -municode $source -ld3d11 -ld3dcompiler -ldxguid -luuid -o $test
if ($LASTEXITCODE) { throw 'HDR renderer test failed to compile.' }
& $test $shader | Tee-Object -FilePath "$out/test.log"
if ($LASTEXITCODE) { throw 'HDR renderer regression failed.' }
[ordered]@{
    shell = $build.shellSha256
    revision = $revision
    scope = 'D3D11 WARP, six swatches per format and white level'
    inputs = @(Get-FileHash -LiteralPath $patch,$source,$shader,$includes,$test,$PSCommandPath | Select-Object Path,Hash)
    results = @(Get-Content -LiteralPath "$out/test.log")
} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath "$out/results.json"

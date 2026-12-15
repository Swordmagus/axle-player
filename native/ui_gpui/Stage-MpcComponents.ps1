#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Runtime,
    [Parameter(Mandatory)][string]$Destination,
    [string]$BridgeOverride,
    [string]$BridgeMap
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/Build-Inputs.ps1"
$Runtime = (Resolve-Path -LiteralPath $Runtime).ProviderPath
$Destination = [IO.Path]::GetFullPath($Destination)
if ($Destination -eq $Runtime) {
    throw 'Choose a separate directory for the component-only package'
}

$binaryFolder = 'artifacts/native-gpui'
$mpcFolder = 'runtimes/mpc-hc-x64'
$lavFolder = "$mpcFolder/LAVFilters64"
$files = @(
    "$binaryFolder/MediaPlayer.GPUI.exe",
    "$binaryFolder/MediaPlayer.PlaybackBridge.dll",
    "$binaryFolder/reference-assets/MediaPlayerIcons.ttf",
    "$binaryFolder/reference-assets/MediaPlayerAppList.png",
    "$binaryFolder/reference-assets/HomeGradient.png",
    "$mpcFolder/D3DX9_43.dll",
    "$mpcFolder/MediaInfo.dll",
    "$mpcFolder/MPCVR/MpcVideoRenderer64.ax",
    "$mpcFolder/MPCVR/COPYING.txt"
)
# Pinned LAV set for this runtime. A dependency upgrade requires a manifest
# update, never a wildcard copy of any DLL present in the cache.
$files += @('avcodec-lav-63.dll','avfilter-lav-12.dll','avformat-lav-63.dll','avutil-lav-61.dll',
    'IntelQuickSyncDecoder.dll','LAVAudio.ax','LAVFilters.Dependencies.manifest','LAVSplitter.ax',
    'LAVVideo.ax','libbluray.dll','swresample-lav-7.dll','swscale-lav-10.dll') |
    ForEach-Object { "$lavFolder/$_" }
foreach ($file in $files) {
    if (!(Test-Path -LiteralPath (Join-Path $Runtime $file) -PathType Leaf)) { throw "Missing required component $file" }
}
$layout=$files+@('Launch Media Player.cmd','component-manifest.json')
New-Item -ItemType Directory -Force -Path $Destination | Out-Null
Assert-ClosedLayout $Destination $layout -AllowMissing

$hashes = foreach ($relative in $files) {
    $source = if ($BridgeOverride -and $relative -eq "$binaryFolder/MediaPlayer.PlaybackBridge.dll") {
        (Resolve-Path -LiteralPath $BridgeOverride).ProviderPath
    } else {
        Join-Path $Runtime $relative
    }
    $target = Join-Path $Destination $relative
    $folder = Split-Path $target -Parent
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    Copy-Item -LiteralPath $source -Destination $target
    $hash = (Get-FileHash -LiteralPath $target).Hash
    if ($hash -ne (Get-FileHash -LiteralPath $source).Hash) {
        throw "Component package copy differs at $relative"
    }
    [ordered]@{ path = $relative; sha256 = $hash; length = [IO.FileInfo]::new($target).Length }
}
$exe = Join-Path $Destination "$binaryFolder/MediaPlayer.GPUI.exe"
$launcher = Join-Path $Destination 'Launch Media Player.cmd'
@'
@echo off
start "" "%~dp0artifacts\native-gpui\MediaPlayer.GPUI.exe" %*
'@ | Set-Content -LiteralPath $launcher -Encoding ascii
$compiledAdapters = if ($BridgeOverride) { @('directshow') } else { @('directshow','vlc','mpv','mpc-hc') }
$receipt = Join-Path $Destination 'component-manifest.json'
$manifestBody = [ordered]@{
    edition = 'mpc-components'; engine = 'mpc-native'; capabilities = @('directshow')
    compiledAdapters = $compiledAdapters
    files = @($hashes); launcherSha256 = (Get-FileHash -LiteralPath $launcher).Hash
}
if ($BridgeMap -and (Test-Path -LiteralPath $BridgeMap)) {
    $manifestBody.bridgeLinkMapSha256 = (Get-FileHash -LiteralPath $BridgeMap).Hash
}
$manifestBody |
    ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $receipt -Encoding utf8
Assert-ClosedLayout $Destination $layout
[ordered]@{
    edition = 'mpc-components'
    capabilities = @('directshow')
    payloadBytes = ($hashes | ForEach-Object { $_['length'] } | Measure-Object -Sum).Sum
    root = $Destination
    shell = $exe
    launcher = $launcher
    manifest = $receipt
    manifestSha256 = (Get-FileHash -LiteralPath $receipt).Hash
}

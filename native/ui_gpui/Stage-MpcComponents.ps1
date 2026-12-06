#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Runtime,
    [Parameter(Mandatory)][string]$Destination
)

$ErrorActionPreference = 'Stop'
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
$files += Get-ChildItem -LiteralPath (Join-Path $Runtime $lavFolder) -File |
    Where-Object Extension -In '.ax','.dll','.manifest','.txt','.md' |
    Sort-Object Name |
    ForEach-Object { "$lavFolder/$($_.Name)" }
foreach ($filter in 'LAVSplitter.ax','LAVVideo.ax','LAVAudio.ax') {
    if ("$lavFolder/$filter" -notin $files) { throw "Missing required component $filter" }
}

$hashes = foreach ($relative in $files) {
    $source = Join-Path $Runtime $relative
    $target = Join-Path $Destination $relative
    $folder = Split-Path $target -Parent
    New-Item -ItemType Directory -Force -Path $folder | Out-Null
    Copy-Item -LiteralPath $source -Destination $target
    $hash = (Get-FileHash -LiteralPath $target).Hash
    if ($hash -ne (Get-FileHash -LiteralPath $source).Hash) {
        throw "Component package copy differs at $relative"
    }
    [ordered]@{ path = $relative; sha256 = $hash }
}
$exe = Join-Path $Destination "$binaryFolder/MediaPlayer.GPUI.exe"
$otherExecutables = Get-ChildItem -LiteralPath $Destination -Recurse -File -Filter '*.exe' |
    Where-Object FullName -NE $exe
if ($otherExecutables) {
    throw 'The component-only package has additional executables'
}
$launcher = Join-Path $Destination 'Launch Media Player.cmd'
@'
@echo off
start "" "%~dp0artifacts\native-gpui\MediaPlayer.GPUI.exe" %*
'@ | Set-Content -LiteralPath $launcher -Encoding ascii
$receipt = Join-Path $Destination 'component-manifest.json'
[ordered]@{ engine = 'mpc-native'; files = @($hashes) } |
    ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $receipt -Encoding utf8
[ordered]@{
    root = $Destination
    shell = $exe
    launcher = $launcher
    manifest = $receipt
}

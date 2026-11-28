# Compiles a standalone Windows C++ test against an existing private VLC 3 runtime.
# The fixture, independent decoded reference and receipts are written below OutputRoot.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$VlcRuntime,
    [Parameter(Mandatory)][string]$VlcInclude,
    [string]$Ffmpeg = 'ffmpeg.exe',
    [string]$Compiler = 'clang++.exe',
    [string]$OutputRoot = [IO.Path]::GetTempPath(),
    [string]$ExpectedCoreSha256
)
$ErrorActionPreference = 'Stop'
$runtime = (Resolve-Path -LiteralPath $VlcRuntime).ProviderPath
$include = (Resolve-Path -LiteralPath $VlcInclude).ProviderPath
$encoder = (Get-Command $Ffmpeg -CommandType Application -ErrorAction Stop).Source
$probe = Join-Path (Split-Path $encoder) 'ffprobe.exe'
if (!(Test-Path -LiteralPath $probe -PathType Leaf)) {throw 'ffprobe.exe must be beside the selected ffmpeg.exe.'}
$compilerPath = (Get-Command $Compiler -CommandType Application -ErrorAction Stop).Source
$core = Join-Path $runtime 'libvlccore.dll'
$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $core).Hash
if ($ExpectedCoreSha256 -and $hash -ne $ExpectedCoreSha256) { throw "Unexpected VLC core SHA-256: $hash" }
$folder = Join-Path $OutputRoot ('paused-vfr-' + [guid]::NewGuid().ToString('N'))
[void](New-Item -Path $folder -ItemType Directory)
$folder = (Resolve-Path -LiteralPath $folder).ProviderPath
$media = Join-Path $folder 'indexed-b-frames.mkv'
$index = Join-Path $folder 'picture-times.csv'
$raw = Join-Path $folder 'luma.gray'
$exe = Join-Path $folder 'PausedVfrPictureTest.exe'
Write-Output "Test artifacts: $folder"
Write-Output "Private core SHA-256: $hash"

# Four different frame intervals per 200 ms, three B pictures per P reference.
# This places the packet for PTS 3.000 before packets for earlier display times.
$filter = "settb=1/1000,setpts='200*floor(N/4)+if(eq(mod(N,4),1),40,if(eq(mod(N,4),2),120,if(eq(mod(N,4),3),140,0)))'"
& $encoder -hide_banner -loglevel error -f lavfi -i 'testsrc2=size=320x180:rate=24' -frames:v 240 -vf $filter -an -c:v libx264 -pix_fmt yuv420p -threads 1 -x264-params 'b-adapt=0:bframes=3:keyint=48:min-keyint=48:scenecut=0' -enc_time_base 1/1000 -fps_mode passthrough $media
if ($LASTEXITCODE) { throw 'Encoding the fixture failed' }
& $probe -v error -select_streams v:0 -show_entries 'frame=best_effort_timestamp_time' -of csv=p=0 $media | Set-Content -Encoding ascii -LiteralPath $index
if ($LASTEXITCODE) { throw 'Indexing the displayed frames failed' }
& $probe -v error -select_streams v:0 -show_entries 'packet=pts_time,dts_time' -of csv=p=0 $media | Set-Content -Encoding ascii -LiteralPath (Join-Path $folder 'packet-order.csv')
if ($LASTEXITCODE) { throw 'Indexing the packet order failed' }
& $encoder -v error -i $media -map 0:v:0 -vf extractplanes=y -enc_time_base 1/1000 -fps_mode passthrough -f rawvideo $raw
if ($LASTEXITCODE) { throw 'Decoding the reference Y planes failed' }

$source = Join-Path $PSScriptRoot 'paused_vfr_picture_test.cpp'
& $compilerPath -std=c++20 -O2 -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DUNICODE -D_UNICODE -static -municode -I $include $source (Join-Path $runtime 'libvlc.dll') -o $exe
if ($LASTEXITCODE) { throw 'Building the native test requires an x64 LLVM-MinGW compiler' }
$previousPath = $env:PATH
$previousPlugins = $env:VLC_PLUGIN_PATH
try {
    $env:PATH = "$runtime;$previousPath"
    $env:VLC_PLUGIN_PATH = Join-Path $runtime 'plugins'
    & $exe $media $index $raw $runtime | Tee-Object -FilePath (Join-Path $folder 'checks.log')
    if ($LASTEXITCODE) { throw "The private player picture tests failed ($LASTEXITCODE)" }
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $core).Hash -ne $hash) { throw 'The private core changed during testing' }
} finally {
    $env:PATH = $previousPath
    $env:VLC_PLUGIN_PATH = $previousPlugins
}

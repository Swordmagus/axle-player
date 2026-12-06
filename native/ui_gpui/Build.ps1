#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildRoot,
    [Parameter(Mandatory)][string]$NativeSource,
    [Parameter(Mandatory)][string]$SharedProject,
    [Parameter(Mandatory)][string]$RuntimeReceipt,
    [string]$OutputRoot,
    [string]$ControllerSource,
    [ValidateSet('Debug','Release')][string]$Configuration='Release',
    [string]$LlvmMinGw='C:/Langs/C++/LLVM-MinGW/bin',
    [switch]$Offline
)

$ErrorActionPreference='Stop'
$BuildRoot=[IO.Path]::GetFullPath($BuildRoot)
if (!$OutputRoot) { $OutputRoot=$BuildRoot }
$OutputRoot=[IO.Path]::GetFullPath($OutputRoot)
$NativeSource=(Resolve-Path -LiteralPath $NativeSource).Path
$SharedProject=(Resolve-Path -LiteralPath $SharedProject).Path
$WorkerReceipt=Get-Content -LiteralPath $RuntimeReceipt -Raw | ConvertFrom-Json
if (!$ControllerSource) { $ControllerSource=Join-Path $NativeSource 'src' }
$ControllerSource=(Resolve-Path -LiteralPath $ControllerSource).Path
$runtime=Join-Path $OutputRoot 'runtime'
$bin=Join-Path $runtime 'artifacts/native-gpui'
$cargoSource=Join-Path $BuildRoot 'native/ui_gpui'
New-Item -ItemType Directory -Force -Path $bin,(Join-Path $cargoSource 'src') | Out-Null

$zed=Join-Path $BuildRoot 'zed'
$revision='d62d34e7670e83f6972ce583a54530bab66e8d9e'
if (!(Test-Path -LiteralPath "$zed/.git")) {
    git init -q $zed
    if ($LASTEXITCODE) { throw 'Could not initialize the pinned GPUI checkout' }
    git -C $zed remote add origin https://github.com/zed-industries/zed.git
    if ($LASTEXITCODE) { throw 'Could not select the GPUI upstream' }
    git -C $zed fetch --depth=1 origin $revision
    if ($LASTEXITCODE) { throw 'Could not fetch the pinned GPUI source' }
    git -C $zed -c advice.detachedHead=false checkout --detach FETCH_HEAD
    if ($LASTEXITCODE) { throw 'Could not check out the pinned GPUI source' }
}
$actual=(git -C $zed rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $actual -ne $revision) { throw 'Unexpected GPUI source revision' }

$patch=Join-Path $PSScriptRoot 'gpui_windows/player.patch'
if (Test-Path -LiteralPath $patch) {
    git -C $zed apply --reverse --check $patch 2>$null
    if ($LASTEXITCODE) {
        git -C $zed apply --check $patch
        if ($LASTEXITCODE) { throw 'The GPUI playback patch could not be applied cleanly' }
        git -C $zed apply $patch
        if ($LASTEXITCODE) { throw 'Could not apply the GPUI playback patch' }
    }
}
Copy-Item -LiteralPath "$PSScriptRoot/gpui_windows/video_plane.rs" -Destination "$zed/crates/gpui_windows/src/video_plane.rs"

if ($PSScriptRoot -ne $cargoSource) {
    foreach ($file in 'Cargo.toml','Cargo.lock','build.rs','src/main.rs','src/controls.rs','src/playback.rs',
        'src/appearance.rs','src/browser.rs','src/library.rs','src/library_ui.rs','src/search.rs') {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination (Join-Path $cargoSource $file)
    }
}

$clang=Join-Path $LlvmMinGw 'clang++.exe'
$ffmpeg=Join-Path $SharedProject 'upstream/mpc-hc/src/thirdparty/LAVFilters/src/ffmpeg'
$ffmpegConfig=Join-Path $BuildRoot 'ffmpeg-headers'
New-Item -ItemType Directory -Force -Path "$ffmpegConfig/libavutil" | Out-Null
# The pinned LAV source omits this configure output. Its public values for
# the AMD64 Windows runtime are endian and unaligned-access definitions.
@'
#pragma once
#define AV_HAVE_BIGENDIAN 0
#define AV_HAVE_FAST_UNALIGNED 1
'@ | Set-Content -LiteralPath "$ffmpegConfig/libavutil/avconfig.h" -Encoding ascii
$flags=@(
    '-std=c++20','-O2','-DNDEBUG','-DMEDIA_ENABLE_ISOLATED_VLC','-DMEDIA_GPUI_BITMAP_SUBTITLES','-DUNICODE','-D_UNICODE',
    '-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-DNTDDI_VERSION=0x0A00000B','-shared','-static',
    '-Wl,--no-insert-timestamp','-Wall','-Wextra','-Wno-unused-parameter','-fms-extensions',
    '-I',$ControllerSource,'-I',"$NativeSource/src",'-I',"$NativeSource/ui_winui",
    '-I',"$SharedProject/native/src",'-I',"$SharedProject/upstream/vlc/include",
    '-I',$ffmpegConfig,'-I',$ffmpeg
)
$inputs=@("$PSScriptRoot/bridge.cpp","$ControllerSource/playback_controller.cpp")
$inputs+=@('vlc_backend.cpp','isolated_vlc_backend.cpp','mpc_backend.cpp','media_probe.cpp' |
    ForEach-Object { Join-Path "$NativeSource/src" $_ })
$localDirectShow=Join-Path $ControllerSource 'directshow_backend.cpp'
$inputs+=if (Test-Path -LiteralPath $localDirectShow) { $localDirectShow } else { Join-Path "$NativeSource/src" 'directshow_backend.cpp' }
$nativeInputs=@('directshow_backend.h','directshow_text_subtitles.h','directshow_bitmap_subtitles.h','disc_folder.h','library.h','playlist_creation.h' | ForEach-Object {
    $local=Join-Path $ControllerSource $_
    if(Test-Path -LiteralPath $local) { $local }
    elseif(Test-Path -LiteralPath (Join-Path "$NativeSource/src" $_)) { Join-Path "$NativeSource/src" $_ }
})
$output=@(
    '-ldcomp','-ld3d11','-ldxgi','-ld2d1','-ldwrite','-ldwmapi','-lole32','-loleaut32','-luuid','-luser32',
    '-lgdi32','-lshell32','-lcomdlg32','-lcomctl32','-ladvapi32','-lstrmiids','-lversion','-lwindowscodecs','-lshlwapi',
    "-Wl,--out-implib,$bin/libMediaPlayer.PlaybackBridge.dll.a",'-o',"$bin/MediaPlayer.PlaybackBridge.dll"
)
& $clang @flags @inputs @output *> "$BuildRoot/bridge-build.log"
if ($LASTEXITCODE) { Get-Content "$BuildRoot/bridge-build.log" -Tail 45; throw 'Playback bridge compilation failed' }

$env:PATH="$LlvmMinGw;"+$env:PATH
$env:CARGO_HOME=Join-Path $BuildRoot 'cargo-home'
$env:CARGO_TARGET_DIR=Join-Path $BuildRoot 'target'
$env:MEDIA_PLAYER_BRIDGE_DIR=$bin
$env:CARGO_TERM_COLOR='never'
$toolchain=(rustc --print sysroot).Trim()
$env:LIBRARY_PATH=Join-Path $toolchain 'lib/rustlib/x86_64-pc-windows-gnu/lib/self-contained'
$env:CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER=Join-Path $LlvmMinGw 'x86_64-w64-mingw32-clang.exe'
$args=@('rustc','--target','x86_64-pc-windows-gnullvm','--locked','--manifest-path',"$cargoSource/Cargo.toml",
        '--bin','media-player-gpui','--jobs','8')
if ($Offline) { $args+='--offline' }
if ($Configuration -eq 'Release') {
    $fxc=Get-Command 'fxc.exe' -ErrorAction SilentlyContinue
    if ($fxc) { $env:GPUI_FXC_PATH=$fxc.Source }
    else {
        $env:GPUI_FXC_PATH=Join-Path $BuildRoot 'Compile-GpuiShader.exe'
        & $clang '-std=c++20' -O2 -static -municode "$PSScriptRoot/Compile-GpuiShader.cpp" -ld3dcompiler -o $env:GPUI_FXC_PATH
        if ($LASTEXITCODE) { throw 'Could not build the local Shader Model 4.1 compiler driver' }
    }
    $args+='--release'
}
$args+=@('--','-C','link-self-contained=no')
& cargo @args *> "$BuildRoot/gpui-$Configuration.log"
if ($LASTEXITCODE) { Get-Content "$BuildRoot/gpui-$Configuration.log" -Tail 65; throw 'GPUI compilation failed' }

$shell=Join-Path $bin 'MediaPlayer.GPUI.exe'
$worker=Join-Path $bin 'MediaPlayer.VlcWorker.exe'
$compiled=Join-Path $env:CARGO_TARGET_DIR "x86_64-pc-windows-gnullvm/$($Configuration.ToLowerInvariant())/media-player-gpui.exe"
Copy-Item -LiteralPath $compiled -Destination $shell
if ((Get-FileHash -LiteralPath $WorkerReceipt.worker).Hash -ne $WorkerReceipt.workerSha256) {
    throw 'The supplied VLC worker changed'
}
Copy-Item -LiteralPath $WorkerReceipt.worker -Destination $worker

$sourceRuntimes=(Resolve-Path -LiteralPath "$($WorkerReceipt.cache)/runtimes").Path
$linkedRuntimes=Join-Path $runtime 'runtimes'
if (!(Test-Path -LiteralPath $linkedRuntimes)) {
    New-Item -ItemType Junction -Path $linkedRuntimes -Target $sourceRuntimes | Out-Null
}
$assets=Join-Path $bin 'reference-assets'
New-Item -ItemType Directory -Force -Path $assets | Out-Null
foreach ($file in 'MediaPlayerIcons.ttf','MediaPlayerAppList.png','HomeGradient.png') {
    Copy-Item -LiteralPath "$($WorkerReceipt.cache)/artifacts/native-winui/reference-assets/$file" -Destination $assets
}
$mpc=Join-Path $linkedRuntimes 'mpc-hc-x64/MPCVR/MpcVideoRenderer64.ax'
$vlc=Join-Path $linkedRuntimes 'vlc-x64/plugins/video_output/libdirect3d11_plugin.dll'
if ((Get-FileHash -LiteralPath $mpc).Hash -ne $WorkerReceipt.mpcSha -or
    (Get-FileHash -LiteralPath $vlc).Hash -ne $WorkerReceipt.vlcSha) {
    throw 'The playback engine renderer hashes changed'
}
$readobj=Join-Path $LlvmMinGw 'llvm-readobj.exe'
$imports=@(& $readobj --coff-imports $shell | ForEach-Object {
    if ($_ -match '^  Name: (.*\.dll)$') { $Matches[1] }
})
if ($LASTEXITCODE -or !$imports -or $imports -match '(?i)(microsoft\.ui\.|windowsappruntime)') {
    throw 'The executable import check failed'
}
$componentPackage = & "$PSScriptRoot/Stage-MpcComponents.ps1" -Runtime $runtime -Destination (Join-Path $OutputRoot 'mpc-components')
[ordered]@{
    shell=$shell; shellSha256=(Get-FileHash -LiteralPath $shell).Hash;
    cache=$runtime; worker=$worker; workerSha256=$WorkerReceipt.workerSha256;
    bridgeSha256=(Get-FileHash -LiteralPath "$bin/MediaPlayer.PlaybackBridge.dll").Hash;
    mpcSha=$WorkerReceipt.mpcSha; vlcSha=$WorkerReceipt.vlcSha;
    componentPackage=$componentPackage;
    gpuiRevision=$revision; configuration=$Configuration; imports=$imports;
    inputHashes=@(Get-FileHash -LiteralPath ($inputs+$nativeInputs+@(
        "$PSScriptRoot/bridge.h","$PSScriptRoot/Cargo.toml","$PSScriptRoot/Cargo.lock","$PSScriptRoot/src/main.rs",
        "$PSScriptRoot/src/controls.rs","$PSScriptRoot/src/playback.rs",
        "$PSScriptRoot/src/appearance.rs","$PSScriptRoot/src/browser.rs",
        "$PSScriptRoot/src/library.rs","$PSScriptRoot/src/library_ui.rs","$PSScriptRoot/src/search.rs",
        "$PSScriptRoot/Build.ps1","$PSScriptRoot/Stage-MpcComponents.ps1",
        "$PSScriptRoot/gpui_windows/player.patch","$PSScriptRoot/gpui_windows/video_plane.rs")) | Select-Object Path,Hash)
} | ConvertTo-Json -Depth 5 | Tee-Object -FilePath "$OutputRoot/build-$Configuration.json"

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
    [switch]$Offline,
    [switch]$SkipComponentPackage
)

$ErrorActionPreference='Stop'
. "$PSScriptRoot/Build-Inputs.ps1"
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
$sourceRuntimes=Get-Item -LiteralPath "$($WorkerReceipt.cache)/runtimes"
$sourceRuntimes=if ($sourceRuntimes.LinkType) { $sourceRuntimes.ResolveLinkTarget($true).FullName } else { $sourceRuntimes.FullName }
$runtimeFiles=@('MediaPlayer.GPUI.exe','MediaPlayer.PlaybackBridge.dll','libMediaPlayer.PlaybackBridge.dll.a',
    'MediaPlayer.VlcWorker.exe','reference-assets/MediaPlayerIcons.ttf','reference-assets/MediaPlayerAppList.png',
    'reference-assets/HomeGradient.png') | ForEach-Object { "artifacts/native-gpui/$_" }
New-Item -ItemType Directory -Force -Path $runtime | Out-Null
Assert-ClosedLayout $runtime $runtimeFiles -RuntimeTarget $sourceRuntimes -AllowMissing
New-Item -ItemType Directory -Force -Path $bin,(Join-Path $cargoSource 'src') | Out-Null

$zed=Join-Path $BuildRoot 'zed'
$revision='d62d34e7670e83f6972ce583a54530bab66e8d9e'
if ((Test-Path -LiteralPath $zed) -and (Get-Item -LiteralPath $zed).LinkType) {
    throw 'Use a private GPUI checkout in BuildRoot, not a link to a shared cache'
}
if (!(Test-Path -LiteralPath "$zed/.git")) {
    if ($Offline) { throw "Offline build needs the pinned GPUI checkout at $zed" }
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
$copies=[ordered]@{}
foreach ($file in 'video_plane.rs','display_color.rs','display_color.cpp','window_corners.rs') {
    $copies["crates/gpui_windows/src/$file"]="$PSScriptRoot/gpui_windows/$file"
}
$copies['crates/gpui_windows/src/player_viewport.rs']="$PSScriptRoot/../playback_client/src/viewport.rs"
$zedUpToDate=$false
try {
    $null=Assert-ZedInputs $zed $revision $patch $copies
    $zedUpToDate=$true
} catch { $zedUpToDate=$false }
if (!$zedUpToDate) {
    git -C $zed checkout -- . 2>$null
    if ($LASTEXITCODE) { throw 'Could not reset the pinned GPUI worktree before patching' }
    git -C $zed clean -fd 2>$null
    if ($LASTEXITCODE) { throw 'Could not clean the pinned GPUI worktree before patching' }
    git -C $zed apply --check $patch 2>$null
    if ($LASTEXITCODE) { throw 'The GPUI playback patch failed applicability check' }
    git -C $zed apply $patch
    if ($LASTEXITCODE) { throw 'Could not apply the GPUI playback patch' }
    foreach ($copy in $copies.GetEnumerator()) {
        Copy-Item -LiteralPath $copy.Value -Destination (Join-Path $zed $copy.Key)
    }
}
$gpuiInputs=@(Assert-ZedInputs $zed $revision $patch $copies)

# Stage ui_gpui, playback_client, and axle_core from the same revision.
$client=(Resolve-Path -LiteralPath "$PSScriptRoot/../playback_client").Path
$core=(Resolve-Path -LiteralPath "$PSScriptRoot/../axle_core").Path
$stagedRust=[ordered]@{}
$rustInputs=@(foreach ($source in $PSScriptRoot,$client,$core) {
    $destination=Join-Path "$BuildRoot/native" (Split-Path $source -Leaf)
    $files=@('Cargo.toml')
    if (Test-Path -LiteralPath "$source/Cargo.lock") { $files+='Cargo.lock' }
    if ($source -eq $client) { $files+='build.rs' }
    $files+=@(Get-ChildItem -LiteralPath "$source/src" -File -Recurse -Filter '*.rs' |
        ForEach-Object { [IO.Path]::GetRelativePath($source,$_.FullName) })
    if ($source -ne $destination -and (Test-Path -LiteralPath "$destination/src")) {
        $wanted=[Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach ($f in $files) { [void]$wanted.Add($f.Replace('\','/')) }
        foreach ($old in Get-ChildItem -LiteralPath "$destination/src" -File -Recurse -Filter '*.rs') {
            $rel=[IO.Path]::GetRelativePath($destination,$old.FullName).Replace('\','/')
            if (!$wanted.Contains($rel)) { Remove-Item -LiteralPath $old.FullName -Force }
        }
    }
    foreach ($file in $files) {
        $inputFile=Join-Path $source $file
        $target=Join-Path $destination $file
        $stagedRust[[IO.Path]::GetFullPath($inputFile)]=$target
        if ($source -ne $destination) {
            $needsCopy=!(Test-Path -LiteralPath $target) -or
                ((Get-FileHash -LiteralPath $inputFile).Hash -ne (Get-FileHash -LiteralPath $target).Hash)
            if ($needsCopy) {
                New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
                Copy-Item -LiteralPath $inputFile -Destination $target
            }
        }
        $inputFile
    }
})

# Rust include! resolves the same relative path in both source and staged trees.
# Clang already tracks the table in the bridge input closure. Validate its
# staged copy alongside the Rust files without adding a duplicate receipt key.
$extensionTable=Join-Path $NativeSource 'src/library_extensions.h'
$tableTarget=Join-Path $BuildRoot 'native/src/library_extensions.h'
$stagedRust[$extensionTable]=$tableTarget
if ($extensionTable -ne $tableTarget) {
    New-Item -ItemType Directory -Force -Path (Split-Path $tableTarget) | Out-Null
    Copy-Item -LiteralPath $extensionTable -Destination $tableTarget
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
    '-std=c++20','-O2','-DNDEBUG','-D_FORTIFY_SOURCE=2','-DMEDIA_ENABLE_ISOLATED_VLC','-DMEDIA_GPUI_BITMAP_SUBTITLES',
    '-DAXLE_ENABLE_VLC=1','-DAXLE_ENABLE_MPV=1','-DAXLE_ENABLE_MPC_COMPAT=1',
    '-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-DNTDDI_VERSION=0x0A00000B',
    '-shared','-static','-fstack-protector-strong','-ftrivial-auto-var-init=zero','-Wformat','-Wformat-security',
    '-Wl,--no-insert-timestamp','-Wl,--dynamicbase','-Wl,--high-entropy-va','-Wl,--nxcompat',
    '-Wall','-Wextra','-Wno-unused-parameter','-fms-extensions',
    '-I',$ControllerSource,'-I',"$NativeSource/src",
    '-I',"$SharedProject/native/src",'-I',"$SharedProject/upstream/vlc/include",
    '-I',"$SharedProject/upstream/mpv/include",
    '-I',$ffmpegConfig,'-I',$ffmpeg
)
$inputs=@("$PSScriptRoot/bridge.cpp","$ControllerSource/playback_controller.cpp")
$inputs+=@('vlc_backend.cpp','isolated_vlc_backend.cpp','mpv_backend.cpp','mpc_backend.cpp','media_probe.cpp' |
    ForEach-Object { Join-Path "$NativeSource/src" $_ })
$localDirectShow=Join-Path $ControllerSource 'directshow_backend.cpp'
$inputs+=if (Test-Path -LiteralPath $localDirectShow) { $localDirectShow } else { Join-Path "$NativeSource/src" 'directshow_backend.cpp' }
# Only shipping translation units and their actual include closure belong here.
$nativeInputs=@(Get-BridgeDependencies $clang $flags $inputs "$BuildRoot/bridge-dependencies.log")
$sourceFiles=$nativeInputs+$rustInputs+$gpuiInputs+@(
    "$PSScriptRoot/Compile-GpuiShader.cpp",
    "$PSScriptRoot/Build.ps1","$PSScriptRoot/Build-Inputs.ps1","$PSScriptRoot/Stage-MpcComponents.ps1",
    "$PSScriptRoot/gpui_windows/player.patch","$PSScriptRoot/gpui_windows/video_plane.rs",
    "$PSScriptRoot/gpui_windows/display_color.rs","$PSScriptRoot/gpui_windows/display_color.cpp",
    "$PSScriptRoot/gpui_windows/window_corners.rs")
$sourceRoots=[ordered]@{
    native=$NativeSource; controller=$ControllerSource; frontend=$PSScriptRoot; client=$client; core=$core
    upstream="$SharedProject/upstream"; generated=$ffmpegConfig; zed=$zed; shared="$SharedProject/native/src"
}
$inputHashes=@(Get-InputRecords $sourceFiles $sourceRoots)
$env:MEDIA_PLAYER_SOURCE_ID=Get-SourceIdentity $inputHashes
function Assert-StagedInputs {
    foreach ($record in $inputHashes) {
        if ((Get-FileHash -LiteralPath $record.Path).Hash -ne $record.Hash) {
            throw "Changed build input $($record.Path)"
        }
        if ($stagedRust.Contains($record.Path) -and
            (Get-FileHash -LiteralPath $stagedRust[$record.Path]).Hash -ne $record.Hash) {
            throw "Rust stage differs from $($record.Path)"
        }
    }
}
Assert-StagedInputs
$linkMap=Join-Path $BuildRoot 'bridge.map'
$output=@(
    '-ldcomp','-ld3d11','-ldxgi','-ld2d1','-ldwrite','-ldwmapi','-lole32','-loleaut32','-luuid','-luser32',
    '-lgdi32','-lshell32','-lcomdlg32','-lcomctl32','-ladvapi32','-lbcrypt','-lstrmiids','-lversion','-lwindowscodecs','-lshlwapi',
    "-Wl,-Map,$linkMap","-Wl,--out-implib,$bin/libMediaPlayer.PlaybackBridge.dll.a",'-o',"$bin/MediaPlayer.PlaybackBridge.dll"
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
        & $clang '-std=c++20' '-O2' '-static' '-municode' '-fstack-protector-strong' '-Wl,--dynamicbase' '-Wl,--high-entropy-va' '-Wl,--nxcompat' "$PSScriptRoot/Compile-GpuiShader.cpp" '-ld3dcompiler' '-o' $env:GPUI_FXC_PATH
        if ($LASTEXITCODE) { throw 'Could not build the local Shader Model 4.1 compiler driver' }
    }
    $args+='--release'
}
$args+=@('--','-C','link-self-contained=no',
    '-C','link-arg=-Wl,--dynamicbase',
    '-C','link-arg=-Wl,--high-entropy-va',
    '-C','link-arg=-Wl,--nxcompat')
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
Assert-ClosedLayout $runtime $runtimeFiles -RuntimeTarget $sourceRuntimes
$componentPackage = if (!$SkipComponentPackage) {
    $compBridgeDir = Join-Path $BuildRoot 'mpc-components-bridge'
    New-Item -ItemType Directory -Force -Path $compBridgeDir | Out-Null
    $compBridge = Join-Path $compBridgeDir 'MediaPlayer.PlaybackBridge.dll'
    $compLinkMap = Join-Path $BuildRoot 'bridge-components.map'
    $compFlags = @(
        '-std=c++20','-O2','-DNDEBUG','-D_FORTIFY_SOURCE=2','-DMEDIA_GPUI_BITMAP_SUBTITLES',
        '-DAXLE_ENABLE_VLC=0','-DAXLE_ENABLE_MPV=0','-DAXLE_ENABLE_MPC_COMPAT=0',
        '-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-DNTDDI_VERSION=0x0A00000B',
        '-shared','-static','-fstack-protector-strong','-ftrivial-auto-var-init=zero','-Wformat','-Wformat-security',
        '-Wl,--no-insert-timestamp','-Wl,--dynamicbase','-Wl,--high-entropy-va','-Wl,--nxcompat',
        '-Wall','-Wextra','-Wno-unused-parameter','-fms-extensions',
        '-I',$ControllerSource,'-I',"$NativeSource/src",
        '-I',"$SharedProject/native/src",'-I',$ffmpegConfig,'-I',$ffmpeg
    )
    $compDirectShow = if (Test-Path -LiteralPath $localDirectShow) { $localDirectShow } else { Join-Path "$NativeSource/src" 'directshow_backend.cpp' }
    $compInputs = @("$PSScriptRoot/bridge.cpp","$ControllerSource/playback_controller.cpp",
        (Join-Path "$NativeSource/src" 'media_probe.cpp'),
        $compDirectShow)
    $compOutput = @(
        '-ldcomp','-ld3d11','-ldxgi','-ld2d1','-ldwrite','-ldwmapi','-lole32','-loleaut32','-luuid','-luser32',
        '-lgdi32','-lshell32','-lcomdlg32','-lcomctl32','-ladvapi32','-lbcrypt','-lstrmiids','-lversion','-lwindowscodecs','-lshlwapi',
        "-Wl,-Map,$compLinkMap",'-o',$compBridge
    )
    & $clang @compFlags @compInputs @compOutput *> "$BuildRoot/bridge-components-build.log"
    if ($LASTEXITCODE) { Get-Content "$BuildRoot/bridge-components-build.log" -Tail 45; throw 'Component-only playback bridge compilation failed' }
    $mapText = Get-Content -LiteralPath $compLinkMap -Raw
    foreach ($forbidden in 'VlcBackend','IsolatedVlcBackend','MpvBackend','MpcBackend','libvlc_') {
        if ($mapText -match $forbidden) {
            throw "Component-only bridge link map unexpectedly contains inactive adapter symbol: $forbidden"
        }
    }
    & "$PSScriptRoot/Stage-MpcComponents.ps1" -Runtime $runtime -Destination (Join-Path $OutputRoot 'mpc-components') -BridgeOverride $compBridge -BridgeMap $compLinkMap
}
Assert-StagedInputs
$null=Assert-ZedInputs $zed $revision $patch $copies
$runtimeInputs=@(Get-InputRecords @(Get-ChildItem -LiteralPath $sourceRuntimes -File -Recurse -Force |
    Select-Object -ExpandProperty FullName) ([ordered]@{runtimes=$sourceRuntimes}))
# Keep the verified GPUI inputs with the release so a later build can reuse
# its private compiler scratch directory without invalidating this receipt.
foreach ($record in $inputHashes) {
    if ($record.relativePath -like 'zed/*') {
        $snapshot=[IO.Path]::GetFullPath((Join-Path "$OutputRoot/inputs" $record.relativePath))
        New-Item -ItemType Directory -Force -Path (Split-Path $snapshot) | Out-Null
        Copy-Item -LiteralPath $record.Path -Destination $snapshot
        if ((Get-FileHash -LiteralPath $snapshot).Hash -ne $record.Hash) {throw 'GPUI snapshot mismatch'}
        $record.Path=$snapshot
    }
}
$materials=[ordered]@{
    clang=(& $clang --version | Select-Object -First 1); rustc=(rustc --version); cargo=(cargo --version)
    target='x86_64-pc-windows-gnullvm'; bridgeFlags=$flags; bridgeLink=$output; cargoArguments=$args
    shaderCompiler=$env:GPUI_FXC_PATH; linkMap=$linkMap; linkMapSha256=(Get-FileHash -LiteralPath $linkMap).Hash
    runtimeReceiptSha256=(Get-FileHash -LiteralPath $RuntimeReceipt).Hash
    runtimeFiles=$runtimeInputs; runtimeTarget=$sourceRuntimes
}
[ordered]@{
    shell=$shell; shellSha256=(Get-FileHash -LiteralPath $shell).Hash;
    cache=$runtime; worker=$worker; workerSha256=$WorkerReceipt.workerSha256;
    bridgeSha256=(Get-FileHash -LiteralPath "$bin/MediaPlayer.PlaybackBridge.dll").Hash;
    mpcSha=$WorkerReceipt.mpcSha; vlcSha=$WorkerReceipt.vlcSha;
    componentPackage=$componentPackage;
    gpuiRevision=$revision; configuration=$Configuration; imports=$imports;
    sourceId=$env:MEDIA_PLAYER_SOURCE_ID; sourceIdVersion=2; inputHashes=$inputHashes
    edition='full'; capabilities=@('directshow','vlc','mpv','mpc-hc'); compiledAdapters=@('directshow','vlc','mpv','mpc-hc')
    materials=$materials
    importLibrarySha256=(Get-FileHash -LiteralPath "$bin/libMediaPlayer.PlaybackBridge.dll.a").Hash
} | ConvertTo-Json -Depth 8 | Tee-Object -FilePath "$OutputRoot/build-$Configuration.json"

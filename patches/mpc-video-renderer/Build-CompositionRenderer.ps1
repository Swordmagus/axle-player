[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Checkout,
    [Parameter(Mandatory)][string]$Output,
    [string]$StockRenderer,
    [string]$ExpectedReleaseLock,
    [switch]$VerifyWindowDispatch
)
# Run from an x64 Visual Studio developer shell with the pinned upstream
# checkout and submodules. For a fresh checkout pass the stock AX from MPC-HC.
$ErrorActionPreference = 'Stop'
$expectedHash=$null
if($ExpectedReleaseLock){
    $pins=@(foreach($row in [IO.File]::ReadLines((Resolve-Path -LiteralPath $ExpectedReleaseLock).Path)){
        $entry=$row.Split([char]9)
        if($entry.Count -ge 2 -and $entry[1] -ceq 'runtimes/mpc-hc-x64/MPCVR/MpcVideoRenderer64.ax'){$entry[0]}
    })
    if($pins.Count -ne 1 -or $pins[0] -cnotmatch '^[a-f0-9]{64}$'){throw 'Expected exactly one SHA-256 release pin for the MPC renderer.'}
    $expectedHash=$pins[0]
}
$checkout = (Resolve-Path -LiteralPath $Checkout).Path
$edits = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$work = [IO.Path]::GetFullPath($Output)
if (Test-Path -LiteralPath $work) { throw "Use a fresh build directory: $work" }
$src = Join-Path $work 'source'
$null=[IO.Directory]::CreateDirectory($src)
$commits=@{'main'='ca9ca65ca3570d08825346ed53d09ea1c5a37a62';'BaseClasses'='de6f4a9971efcd4f53b2ef94552914c5af25c638';'minhook'='c3fcafdc10146beb5919319d0683e44e3c30d537'}
foreach($key in @('main','BaseClasses','minhook')) {
    $target=if($key -eq 'main') {$src} else {"$src/external/$key"}
    $repo=if($key -eq 'main') {$checkout} else {"$checkout/external/$key"}
    git -C $repo archive --format=zip -o "$work/$key.zip" $commits[$key]
    if($LASTEXITCODE) {throw "archive $key"}
    Expand-Archive -LiteralPath "$work/$key.zip" -DestinationPath $target -Force
}
$utf8=[Text.UTF8Encoding]::new($false)
foreach($name in @('VideoRenderer.cpp','VideoRenderer.h','VideoRendererInputPin.cpp','VideoProcessor.h','DX11VideoProcessor.cpp','DX11VideoProcessor.h','renbase2.cpp','renbase2.h')){
    $path="$src/Source/$name"
    [IO.File]::WriteAllText($path,([IO.File]::ReadAllText($path) -replace "`r`n","`n"),$utf8)
}
$env:GIT_CEILING_DIRECTORIES=$work
$baseHeader="$src/external/BaseClasses/wxutil.h"
[IO.File]::WriteAllText($baseHeader,([IO.File]::ReadAllText($baseHeader) -replace "`r`n","`n"),$utf8)
foreach($name in @('presented-picture.patch','video-track-query.patch','fitted-picture.patch','composition-output.patch','backend-audit.patch','window-dispatch.patch','hdr-format-change.patch','track-query-retry.patch','accelerated-cadence.patch')){
    $clean="$work/$name"
    [IO.File]::WriteAllText($clean,([IO.File]::ReadAllText("$edits/patches/mpc-video-renderer/$name") -replace "`r`n","`n"),$utf8)
    git -C $src -c core.autocrlf=false apply --whitespace=nowarn $clean
    if($LASTEXITCODE) {throw "apply $name"}
}
Copy-Item -LiteralPath "$edits/native/src/mpc_picture_clock.h","$edits/native/src/mpc_video_tracks.h","$edits/patches/mpc-video-renderer/video-track-query.h","$edits/patches/mpc-video-renderer/composition-output.h","$edits/patches/mpc-video-renderer/composition-color.h","$edits/native/src/mpc_backend_composition.h","$edits/native/src/vlc_composition_contract.h" -Destination "$src/Source"
$null=[IO.Directory]::CreateDirectory("$src/_bin/shaders")
Copy-Item -LiteralPath "$PSScriptRoot/fitted-aspect-dispatch.h","$PSScriptRoot/track-query-dispatch.h" -Destination "$src/Source"
if ($StockRenderer) {
    $stock=(Resolve-Path -LiteralPath $StockRenderer).Path
    if ((Get-FileHash -LiteralPath $stock).Hash -ne '60400D3B98B85B9A2873FBE0F72C0EE7A7D2030675AC71E582E55B47A75DC3AE') {
        throw 'The original MPC Video Renderer 0.11.2.2638 is required.'
    }
    $ids=@{}
    foreach ($line in Get-Content -LiteralPath "$src/Source/resource.h") {
        if ($line -match '^#define\s+(IDF_\w+)\s+(\d+)') { $ids[$Matches[1]]=$Matches[2] }
    }
    $table=foreach ($line in Get-Content -LiteralPath "$src/Source/res/MpcVideoRenderer.rc2") {
        if ($line -match '^\s*(IDF_\w+)\s+FILE\s+"([^"]+\.cso)"') {
            if (!$ids.ContainsKey($Matches[1])) { throw "Unknown shader ID $($Matches[1])" }
            "$($ids[$Matches[1]]) $([IO.Path]::GetFileName($Matches[2]))"
        }
    }
    if ($table.Count -ne 88) { throw 'Unexpected shader resource table' }
    $table | Set-Content -LiteralPath "$work/shaders.txt" -Encoding ascii
    & cl.exe /nologo /std:c++17 /EHsc /MT "/Fo$work/extract.obj" "/Fe$work/extract.exe" "$PSScriptRoot/extract-stock-shaders.cpp"
    if ($LASTEXITCODE) { throw 'Cannot compile the native shader resource reader' }
    & "$work/extract.exe" $stock "$src/_bin/shaders" "$work/shaders.txt"
    if ($LASTEXITCODE) { throw 'Cannot read the pinned shader resources' }
} else {
    Copy-Item -LiteralPath @(Get-ChildItem -LiteralPath "$checkout/_bin/shaders" -File -Filter '*.cso' | ForEach-Object FullName) -Destination "$src/_bin/shaders"
}
if(@(Get-ChildItem -LiteralPath "$src/_bin/shaders" -File).Count -ne 88) {throw 'missing shader resources'}
$shaderNamesAndHashes=[string[]]@(Get-ChildItem -LiteralPath "$src/_bin/shaders" -File | ForEach-Object {
    $_.Name+' '+(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
})
[Array]::Sort($shaderNamesAndHashes,[StringComparer]::Ordinal)
$digest=[Security.Cryptography.SHA256]::Create()
try {
    $value=$digest.ComputeHash([Text.Encoding]::UTF8.GetBytes(($shaderNamesAndHashes -join "`n")+"`n"))
} finally { $digest.Dispose() }
if ([BitConverter]::ToString($value).Replace('-','') -ne '5AFA90E05BD764AFD9B655630F0FE969695D4D8FF5D60828AFF00E75FAC3FD8C') {
    throw 'The shader resource set differs from the pinned build.'
}
[IO.File]::WriteAllText("$src/revision.h","#define REV_DATE 2026.11.03`n#define REV_HASH ca9ca65`n#define REV_BRANCH master`n#define REV_NUM 2638`n",$utf8)
$common=@('/nologo','/c','/O2','/Gy','/MT','/EHsc','/std:c++20','/utf-8','/bigobj','/DNOMINMAX','/D_WINDOWS','/DWINDOWS','/DWINVER=0x0601','/D_WIN32_WINNT=0x0601','/D_USRDLL','/DWIN64','/D_UNICODE','/DUNICODE','/DNDEBUG','/D__STDC_CONSTANT_MACROS','/D_CRT_SECURE_NO_WARNINGS',"/I$src/Include","/I$src/Source")
$inputs=@()
foreach($project in @('external/BaseClasses.vcxproj','external/minhook.vcxproj','Source/MpcVideoRenderer.vcxproj')){
    $dir=Split-Path "$src/$project"
    $name=[IO.Path]::GetFileNameWithoutExtension($project)
    $obj="$work/$name"
    $null=[IO.Directory]::CreateDirectory($obj)
    [xml]$projectXml=Get-Content -LiteralPath "$src/$project" -Raw
    $sources=@($projectXml.Project.ItemGroup.ClCompile | Where-Object Include | ForEach-Object {(Resolve-Path -LiteralPath "$dir/$($_.Include)").Path})
    if(!$sources.Count) {throw "no $name sources"}
    Push-Location -LiteralPath $obj
    try {
        $flags=if($project.StartsWith('Source/')) {$common} else {$common+'/D_LIB'}
        & cl.exe @flags /MP8 @sources 2>&1 | Out-File -LiteralPath "$obj/compiler.log"
        if($LASTEXITCODE) {Get-Content -LiteralPath "$obj/compiler.log" -Tail 15;throw "$name compile"}
        if($project.StartsWith('Source/')) {$inputs+=@(Get-ChildItem -File -Filter '*.obj' | ForEach-Object FullName)}
        else {
            $objFiles=@(Get-ChildItem -File -Filter '*.obj' | ForEach-Object Name)
            & lib.exe /nologo "/out:$name.lib" @objFiles
            if($LASTEXITCODE) {throw "$name library"}
            $inputs+="$obj/$name.lib"
        }
    } finally {Pop-Location}
}
Push-Location -LiteralPath "$src/Source"
try {
    & rc.exe /nologo /D NDEBUG /fo "$work/filter.res" MpcVideoRenderer.rc
    if($LASTEXITCODE) {throw 'resources'}
    $deps='kernel32 user32 gdi32 advapi32 ole32 oleaut32 uuid shell32 shlwapi comdlg32 comctl32 strmiids quartz winmm msimg32 delayimp'.Split(' ') | ForEach-Object { "$_.lib" }
    & link.exe /nologo /dll /machine:x64 /subsystem:windows /dynamicbase /nxcompat /Brepro /opt:ref /opt:icf /manifest:embed /release /def:MpcVideoRenderer.def "/out:$work/MpcVideoRenderer64.ax" @inputs "$work/filter.res" @deps /delayload:d3d9.dll /delayload:dxva2.dll /delayload:dxgi.dll /delayload:d3d11.dll
    if($LASTEXITCODE) {throw 'link'}
} finally {Pop-Location}
if ($VerifyWindowDispatch) {
    & cl.exe /nologo /std:c++20 /DNDEBUG /EHsc /MT /DUNICODE /D_UNICODE "/I$src/external/BaseClasses" "/I$src/Include" "/Fo$work/dispatch-test.obj" "/Fe$work/dispatch-test.exe" "$PSScriptRoot/tests/fitted-aspect-dispatch.cpp" /link user32.lib
    if ($LASTEXITCODE) { throw 'Cannot build the renderer dispatch regression' }
    & "$work/dispatch-test.exe"
    if ($LASTEXITCODE) { throw 'A graph request waited behind window geometry observation' }
    & cl.exe /nologo /std:c++20 /DNDEBUG /EHsc /MT /DUNICODE /D_UNICODE "/Fo$work/track-dispatch-test.obj" "/Fe$work/track-dispatch-test.exe" "$PSScriptRoot/tests/track-query-dispatch.cpp" /link user32.lib
    if ($LASTEXITCODE) { throw 'Cannot build the track query dispatch regression' }
    & "$work/track-dispatch-test.exe"
    if ($LASTEXITCODE) { throw 'Track enumeration failed the graph lock contention regression' }
}
$actual=(Get-FileHash -LiteralPath "$work/MpcVideoRenderer64.ax" -Algorithm SHA256).Hash
if($expectedHash -and $actual -ne $expectedHash){throw "MPC renderer release hash mismatch. Expected $expectedHash, built $actual."}
$actual

#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$VlcSource,
    [Parameter(Mandatory)][string]$VlcRuntime,
    [Parameter(Mandatory)][string]$Output,
    [string]$NativeSource = "$PSScriptRoot/../..",
    [string]$LlvmMinGw = 'C:/Langs/C++/LLVM-MinGW/bin'
)
$ErrorActionPreference = 'Stop'
$src = (Resolve-Path -LiteralPath "$NativeSource/src").Path
$ui = (Resolve-Path -LiteralPath "$NativeSource/ui_winui").Path
$vlc = (Resolve-Path -LiteralPath $VlcSource).Path
$runtime = (Resolve-Path -LiteralPath $VlcRuntime).Path
$compiler = (Resolve-Path -LiteralPath "$LlvmMinGw/clang++.exe").Path
$windres = (Resolve-Path -LiteralPath "$LlvmMinGw/llvm-windres.exe").Path
if (Test-Path -LiteralPath $Output) { throw 'Choose a new private output directory.' }
$patch = Join-Path $PSScriptRoot 'worker.patch'
$base = @('vlc_worker.cpp','vlc_backend.cpp','vlc_backend.h')
$pins = @{
    "$src/vlc_backend.cpp" = 'A7B7F71F60FD4DE518A44332F3BC747C18C64E55B1F084D9D5BF1DB3AE2AF171'
    "$src/vlc_backend.h" = 'AD92FA2FD153131912F0CA8B2C5EBD66A8D2291BADDC31CAFE794CE93AA3F396'
    "$src/vlc_worker.cpp" = '2784FBE525197B84D2F9834F60209B53DDDED773FFA9E991F40D1E22D23F8D30'
    "$vlc/include/vlc_input.h" = '76D5F39973F2A316C19AFCDCF858D25C1454316D7242BBD34603FAA580E4F061'
    "$vlc/include/vlc_common.h" = '78366E253E229088AFF269B508F726665673B6E3862173EB0CE7C9C205D7D94D'
    "$vlc/include/vlc_variables.h" = 'A90F41DA88C1945221AEAD0EC89D99B04BEDFFCE09128A60C39C58336A3182EC'
    "$vlc/include/vlc_objects.h" = 'FC8F5C6093073C962BC818396F4543C7F5FDA3F07E17EAFC65A7F722F757FCFB'
    "$vlc/include/vlc_vout.h" = '20398F22C9121C9494005CF87B1C47E92763D7830996D102A245E2CBDBC7D52A'
    "$vlc/lib/media_player_internal.h" = '15660AE43F34A717F4EF3F07DC2AA51016F767DD729FEEC6F526296FD69BF1AB'
}
foreach ($path in $pins.Keys) {
    if ((Get-FileHash -LiteralPath $path).Hash -ne $pins[$path]) { throw "Unexpected input $path" }
}
$files = @($PSCommandPath, $patch, "$PSScriptRoot/caption.cpp", "$PSScriptRoot/caption.h", "$PSScriptRoot/test.cpp",
    "$src/vlc_worker.rc", "$src/vlc_worker.manifest", "$src/vlc_worker.cpp", "$src/vlc_backend.cpp",
    "$ui/presentation_policy.h", "$vlc/lib/media_player_internal.h", "$vlc/lib/libvlc_internal.h",
    "$vlc/modules/audio_filter/equalizer_presets.h",
    "$runtime/libvlc.dll", "$runtime/libvlccore.dll", "$runtime/plugins/video_output/libdirect3d11_plugin.dll")
$files += Get-ChildItem -LiteralPath $src,"$vlc/include" -Recurse -Filter '*.h' -File | Select-Object -ExpandProperty FullName
$hashes = @(Get-FileHash -LiteralPath $files | Select-Object Path,Hash)

$out = (New-Item -ItemType Directory -Path $Output).FullName
$stage = (New-Item -ItemType Directory -Path "$out/worker").FullName
foreach ($name in $base) {
    $text = [IO.File]::ReadAllText("$src/$name").Replace([string][char]13, '')
    [IO.File]::WriteAllText("$stage/$name", $text)
}
$ceiling = $env:GIT_CEILING_DIRECTORIES
try {
    # The new stage is outside Git for this command. No tracked file is patched.
    $env:GIT_CEILING_DIRECTORIES = $out.Replace('\','/')
    git -C $stage -c core.autocrlf=false apply --check $patch
    if ($LASTEXITCODE) { throw 'The worker hooks did not apply cleanly.' }
    git -C $stage -c core.autocrlf=false apply $patch
    if ($LASTEXITCODE) { throw 'Could not patch the scratch worker.' }
} finally { $env:GIT_CEILING_DIRECTORIES = $ceiling }
$hashes += Get-FileHash -LiteralPath ($base | ForEach-Object {"$stage/$_"}) | Select-Object Path,Hash

Push-Location -LiteralPath $src
try {
    & $windres 'vlc_worker.rc' '-O' 'coff' '-o' "$stage/manifest.o"
    if ($LASTEXITCODE) { throw 'Worker manifest compilation failed.' }
} finally { Pop-Location }

$common = @('-std=c++20','-O2','-DNDEBUG','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00',
    '-DNTDDI_VERSION=0x0A00000B','-DMEDIA_LOCKED_VLC_PLUGIN_INDEX','-DMEDIA_VLC_CAPTION_TRIAL','-Wall','-Wextra','-Werror',
    '-I',$PSScriptRoot,'-I',$stage,'-I',$src,'-I',$ui,'-isystem',"$vlc/include",'-isystem',"$vlc/lib")
$libs = @('-municode','-static','-Wl,--no-insert-timestamp','-lole32','-loleaut32','-lruntimeobject',
    '-luuid','-luser32','-lshell32','-ladvapi32')
$exe = "$out/MediaPlayer.VlcCaptionTrial.exe"
$test = "$out/CaptionChecks.exe"
& $compiler @common '-c' "$PSScriptRoot/caption.cpp" '-o' "$stage/caption.o"
if ($LASTEXITCODE) { throw 'Caption trial compilation failed.' }
& $compiler @common "$PSScriptRoot/test.cpp" "$stage/caption.o" @libs '-o' $test
if ($LASTEXITCODE) { throw 'Caption checks compilation failed.' }
& $test $runtime | Tee-Object -LiteralPath "$out/test.log"
if ($LASTEXITCODE) { throw 'Caption policy or runtime pin check failed.' }
& $compiler @common '-mwindows' "$stage/vlc_worker.cpp" "$stage/vlc_backend.cpp" "$stage/caption.o" "$stage/manifest.o" @libs '-o' $exe
if ($LASTEXITCODE) { throw 'Private VLC worker build failed.' }

foreach ($item in $hashes) {
    if ((Get-FileHash -LiteralPath $item.Path).Hash -ne $item.Hash) { throw "Changed during build: $($item.Path)" }
}
[ordered]@{
    worker = (Resolve-Path -LiteralPath $exe).Path
    workerSha256 = (Get-FileHash -LiteralPath $exe).Hash
    checkSha256 = (Get-FileHash -LiteralPath $test).Hash
    checks = Get-Content -LiteralPath "$out/test.log"
    compiler = (& $compiler --version)[0]
    inputs = $hashes
} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath "$out/receipt.json"

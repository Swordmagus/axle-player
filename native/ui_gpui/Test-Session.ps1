#Requires -Version 7
# Live regression, separate from Test-Client. Schedule one engine at a time.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$Fixture,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$LlvmMinGw='C:/Langs/C++/LLVM-MinGW/bin'
)
$ErrorActionPreference='Stop'
$build=Get-Content -LiteralPath $BuildReceipt -Raw | ConvertFrom-Json
$Fixture=(Resolve-Path -LiteralPath $Fixture).Path
$bin=Split-Path -Parent $build.shell
$bridge=Join-Path $bin 'MediaPlayer.PlaybackBridge.dll'
$implib=Join-Path $bin 'libMediaPlayer.PlaybackBridge.dll.a'
$header=Join-Path $PSScriptRoot 'bridge.h'
$source=Join-Path $PSScriptRoot 'tests/session_actions.cpp'
$headerHash=(Get-FileHash -LiteralPath $header).Hash
if(!($build.inputHashes | Where-Object { $_.Path -match '[\\/]ui_gpui[\\/]bridge\.h$' -and $_.Hash -eq $headerHash })){
    throw 'The header differs from the build.'
}
$hashes=[ordered]@{}
foreach($path in $BuildReceipt,$PSCommandPath,$source,$header,$implib,$Fixture){
    $hashes[$path]=(Get-FileHash -LiteralPath $path).Hash
}
$hashes[$build.shell]=$build.shellSha256
$hashes[$bridge]=$build.bridgeSha256
$hashes[$build.worker]=$build.workerSha256
function Assert-Hashes {
    foreach($path in $hashes.Keys){
        if((Get-FileHash -LiteralPath $path).Hash -ne $hashes[$path]){throw "File changed: $path"}
    }
}
Assert-Hashes
if(Test-Path -LiteralPath $OutputDirectory){throw 'Choose a fresh output directory.'}
$out=(New-Item -ItemType Directory -Path $OutputDirectory).FullName
$subtitle=Join-Path $out 'Session test.srt'
@('1','00:00:00,000 --> 00:01:00,000','Session test caption','') |
    Set-Content -LiteralPath $subtitle -Encoding utf8
$hashes[$subtitle]=(Get-FileHash -LiteralPath $subtitle).Hash
$probe=Join-Path $out 'SessionActions.exe'
$compiler=Join-Path $LlvmMinGw 'clang++.exe'
$flags=@('-std=c++20','-O2','-Wall','-Wextra','-static','-municode','-Wl,--no-insert-timestamp',
    '-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-DUNICODE','-D_UNICODE',"-I$PSScriptRoot/..")
& $compiler @flags $source $implib -luser32 -o $probe *> "$out/build.log"
if($LASTEXITCODE){Get-Content "$out/build.log" -Tail 15; throw 'Probe compilation failed.'}
$hashes[$probe]=(Get-FileHash -LiteralPath $probe).Hash
# An application-local copy also prevents an older DLL earlier on PATH from being loaded.
$localBridge=Join-Path $out 'MediaPlayer.PlaybackBridge.dll'
Copy-Item -LiteralPath $bridge -Destination $localBridge
$hashes[$localBridge]=$build.bridgeSha256
Assert-Hashes
$results=@(foreach($engine in 'vlc','directshow'){
    $log=Join-Path $out "$engine.log"
    & $probe $build.cache $build.worker $engine $Fixture $subtitle *> $log
    $exit=$LASTEXITCODE
    Get-Content -LiteralPath $log | Out-Host
    [ordered]@{engine=$engine;exit=$exit;log=$log;logHash=(Get-FileHash -LiteralPath $log).Hash}
    if($exit){break}
})
Assert-Hashes
[ordered]@{inputs=$hashes;results=$results} |
    ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$out/result.json"
if($results.Count -ne 2 -or @($results|Where-Object {$_.exit}).Count){exit 1}

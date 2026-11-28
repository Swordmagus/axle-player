#requires -Version 7
param(
    [Parameter(Mandatory)][string]$RuntimeDirectory,
    [Parameter(Mandatory)][string]$InstrumentedPlugin,
    [Parameter(Mandatory)][string]$VlcSource,
    [Parameter(Mandatory)][string]$FFmpeg,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$Compiler='clang++'
)
$ErrorActionPreference='Stop'
$output=[IO.Path]::GetFullPath($OutputDirectory)
if(Test-Path -LiteralPath $output){throw 'Choose a new output directory.'}
$null=New-Item -ItemType Directory -Path $output
$runtime=Join-Path $output 'runtime'
Copy-Item -LiteralPath (Resolve-Path -LiteralPath $RuntimeDirectory) -Destination $runtime -Recurse
$outputPlugin=Join-Path $runtime 'plugins/video_output/libdirect3d11_plugin.dll'
Copy-Item -LiteralPath (Resolve-Path -LiteralPath $InstrumentedPlugin) -Destination $outputPlugin
$source=Join-Path $PSScriptRoot 'paused_resize_present_test.cpp'
$probe=Join-Path $output 'paused-resize-present.exe'
$fixture=Join-Path $output 'motion.mp4'
& $Compiler -std=c++20 -O2 -municode -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -static -I (Join-Path $VlcSource 'include') $source -o $probe -luser32
if($LASTEXITCODE){throw 'The native probe did not build.'}
& $FFmpeg -nostdin -hide_banner -loglevel error -f lavfi -i 'testsrc2=s=640x360:r=24:d=15' -an -c:v libx264 -threads 2 -pix_fmt yuv420p -preset ultrafast $fixture
if($LASTEXITCODE){throw 'The fixture did not encode.'}
$softwareFixture=Join-Path $output 'motion-ffv1.mkv'
& $FFmpeg -nostdin -hide_banner -loglevel error -i $fixture -an -c:v ffv1 -threads 2 $softwareFixture
if($LASTEXITCODE){throw 'The software-only fixture did not encode.'}
Get-FileHash -LiteralPath $source,$probe,$fixture,$softwareFixture,$outputPlugin,(Join-Path $runtime 'libvlccore.dll') |
    Select-Object Path,Hash | ConvertTo-Json | Set-Content (Join-Path $output 'bindings.json')
foreach($decode in 'auto','software'){
    $folder=Join-Path $output $decode
    $null=New-Item -ItemType Directory -Path $folder
    $inputFile=if($decode -eq 'software'){$softwareFixture}else{$fixture}
    & $probe $runtime $inputFile $folder $decode | Tee-Object (Join-Path $folder 'probe.log')
    if($LASTEXITCODE){throw "The $decode native run failed ($LASTEXITCODE)."}
    $files=@(Get-ChildItem -LiteralPath $folder -File -Filter 'presents-*.csv')
    if($files.Count -ne 1){throw "Expected one $decode D3D11 presentation trace."}
    $rows=@(Get-Content -LiteralPath $files[0].FullName)
    if($rows.Count -lt 3 -or $rows[-1] -notmatch '^#summary,(\d+),0,0$' -or [int]$Matches[1] -ne $rows.Count-2){
        throw "Incomplete $decode trace, dropped rows or timed-out synchronization."
    }
    $presents=@($rows[0..($rows.Count-2)] | ConvertFrom-Csv)
    if($decode -eq 'auto'){
        $opaque=@($presents | Where-Object { [int]$_.opaque -eq 1 }).Count
        $selection=if($opaque -eq 0){'software fallback'}elseif($opaque -eq $presents.Count){'opaque D3D11'}else{'mixed'}
        Write-Output "Automatic decoder used $selection ($opaque of $($presents.Count) opaque presentations)."
    }
    $steps=@(Import-Csv -LiteralPath (Join-Path $folder 'events.csv'))
    if($steps.Count -ne 20){throw 'The resize sequence was incomplete.'}
    if(!($presents | Where-Object {[int]$_.fault_attempts -gt 0})){throw 'No injected quad update was attempted.'}
    foreach($step in $steps){
        $frames=@($presents | Where-Object {[long]$_.begin -ge [long]$step.accept -and [long]$_.begin -lt [long]$step.settled})
        if(!$frames.Count){throw "No fitted $decode presentation at resize $($step.sequence)."}
        foreach($frame in $frames){
            if([int]$frame.width -ne [int]$step.picture_width -or [int]$frame.height -ne [int]$step.picture_height -or
                ($decode -eq 'software' -and [int]$frame.opaque -ne 0) -or
                [long]$frame.begin -lt [long]$step.fault_clear -or $frame.result -ne '00000000'){
                throw "Unexpected $decode presentation at resize $($step.sequence)."
            }
        }
    }
    if([long]$steps[8].fault_clear -le [long]$steps[8].accept){throw 'The quad failure was not exercised.'}
    Write-Output "$decode passed 20 paused transitions, quad recovery, and ordinary playback resume."
}

#Requires -Version 7
# Run on the player's monitor with a stable, multicoloured video fixture.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][ValidateSet('vlc','mpc-native')][string]$Engine,
    [Parameter(Mandatory)][string]$Fixture,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateRange(2,12)][int]$Cycles=6,
    [switch]$Paused,
    [switch]$Pinned,
    [string]$Compiler='clang++'
)
$ErrorActionPreference='Stop'
$clip=(Resolve-Path -LiteralPath $Fixture).Path
$expected=(Get-FileHash -LiteralPath $clip).Hash
$build=Get-Content -Raw -LiteralPath $BuildReceipt|ConvertFrom-Json
$shell=$build.shell
if((Get-FileHash -LiteralPath $shell).Hash -ne $build.shellSha256){throw 'Player mismatch'}
$dest=[IO.Path]::GetFullPath($OutputDirectory)
if(Test-Path -LiteralPath $dest){throw 'Choose an unused output directory'}
$null=New-Item -ItemType Directory -Path $dest
$take=Split-Path -Leaf $dest
$probePath=Join-Path $dest 'DisplayF11.exe'
& $Compiler -std=c++20 -O2 -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DNTDDI_VERSION=0x0A00000B -municode -static '-Wl,--no-insert-timestamp' "$PSScriptRoot/tests/DisplayF11.cpp" -o $probePath -ld3d11 -ldxgi -ldwmapi -lgdi32 -luser32
if($LASTEXITCODE){throw 'Fullscreen display probe compilation failed'}
$psi=[Diagnostics.ProcessStartInfo]::new($shell)
$psi.UseShellExecute=$false
$psi.WorkingDirectory=$build.cache
$psi.Environment['MEDIA_PLAYER_PRESENT_TRACE']="$dest/present.csv"
foreach($arg in '--open',$clip,'--backend',$Engine,'--runtime-root',$build.cache,'--worker',$build.worker,
        '--profile-root',"$dest/profile",'--test-window-title',"Player F11 $Take",'--trace',"$dest/gpui.log"){
    $psi.ArgumentList.Add($arg)
}
$proc=[Diagnostics.Process]::Start($psi)
$proof=[ordered]@{shell=$shell;sha256=$build.shellSha256;engine=$Engine;pid=$proc.Id;fixture=$expected;paused=[bool]$Paused;pinned=[bool]$Pinned;cycles=$Cycles}
try {
    $limit=[DateTime]::UtcNow.AddSeconds(14)
    do{
        Start-Sleep -Milliseconds 65
        $proc.Refresh()
        $ready=(Test-Path "$dest/gpui.log") -and (Select-String -LiteralPath "$dest/gpui.log" -Pattern '^video-ready ' -Quiet)
    }while((!$ready -or !$proc.MainWindowHandle) -and !$proc.HasExited -and [DateTime]::UtcNow -lt $limit)
    if(!$ready -or $proc.MainModule.FileName -ne $shell){throw 'Expected visible player with live video'}
    $live=@(if($Engine -eq 'mpc-native'){
        @($proc.Modules|Where-Object ModuleName -eq 'MpcVideoRenderer64.ax'|ForEach-Object FileName)
    }else{
        $ids=@(Get-CimInstance -ClassName Win32_Process -Filter "ParentProcessId=$($proc.Id)"|ForEach-Object ProcessId)
        @(Get-Process -Name 'MediaPlayer.VlcWorker' -ErrorAction SilentlyContinue|Where-Object {$_.Id -in $ids -and $_.MainModule.FileName -eq $build.worker}|
            ForEach-Object Modules|Where-Object ModuleName -eq 'libdirect3d11_plugin.dll'|ForEach-Object FileName)
    })
    if($live.Count -ne 1){throw "Expected one live $Engine renderer"}
    $pin=if($Engine -eq 'vlc'){$build.vlcSha}else{$build.mpcSha}
    if((Get-FileHash -LiteralPath $live[0]).Hash -ne $pin){throw 'Engine renderer mismatch'}
    $proof.module=$live[0];$proof.moduleSha=$pin
    $probeInfo=[Diagnostics.ProcessStartInfo]::new($probePath)
    $probeInfo.UseShellExecute=$false
    $probeInfo.CreateNoWindow=$true
    $probeInfo.WindowStyle='Hidden'
    $probeInfo.RedirectStandardError=$true
    foreach($value in $proc.Id,$proc.MainWindowHandle.ToInt64(),$shell,$dest,$Cycles,([int][bool]$Paused),([int][bool]$Pinned)){
        $probeInfo.ArgumentList.Add([string]$value)
    }
    $probe=[Diagnostics.Process]::Start($probeInfo)
    try{
        if(!$probe.WaitForExit(17000)){$probe.Kill();$probe.WaitForExit();throw 'Display probe timed out'}
        $proof.driverExit=$probe.ExitCode
        if($probe.ExitCode){throw $probe.StandardError.ReadToEnd()}
    }finally{$probe.Dispose()}
}finally{
    if(!$proc.HasExited){$null=$proc.CloseMainWindow();if(!$proc.WaitForExit(6000)){$proc.Kill($true);$proc.WaitForExit()}}
    $proof.probeSha=(Get-FileHash $probePath).Hash
    $proof|ConvertTo-Json|Set-Content -LiteralPath "$dest/proof.json"
    $proc.Dispose()
}

& python -B "$PSScriptRoot/tests/Score-FullscreenDisplay.py" $dest --check
if($LASTEXITCODE){throw 'Inspect the recorded display coverage and transition measurements'}

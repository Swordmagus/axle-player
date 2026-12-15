#Requires -Version 7
# Run on the playback test desktop with two short (about 3 s) synthetic videos.
# -Shuffle adds a second, UI Automation-driven pass for each engine.
using namespace System.Windows.Automation
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$FixtureA,
    [Parameter(Mandatory)][string]$FixtureB,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet('vlc','mpc-native')][string[]]$Engine=@('vlc','mpc-native'),
    [switch]$Shuffle
)
$ErrorActionPreference='Stop'
if($Shuffle) {
    Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class QueueReveal {
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr hwnd, uint msg, IntPtr key, IntPtr data);
    public static bool Home(IntPtr hwnd, uint pid) {
        var down = 0x01470001L; // extended Home, scan code 0x47
        return GetWindowThreadProcessId(hwnd, out uint actual) != 0 && actual == pid &&
            PostMessageW(hwnd, 0x100, (IntPtr)0x24, (IntPtr)down) &&
            PostMessageW(hwnd, 0x101, (IntPtr)0x24, (IntPtr)(down | (3L << 30)));
    }
}
'@
}

function Invoke-Shuffle($Player) {
    $hwnd=$Player.MainWindowHandle
    $root=[AutomationElement]::FromHandle($hwnd)
    if($root.Current.ProcessId -ne $Player.Id){throw 'Unexpected accessibility window owner.'}
    $name=[PropertyCondition]::new([AutomationElement]::NameProperty,'Shuffle')
    $timer=[Diagnostics.Stopwatch]::StartNew()
    $revealed=$false
    do {
        foreach($item in $root.FindAll([TreeScope]::Descendants,$name)) {
            if($item.Current.ProcessId -eq $Player.Id -and $item.Current.IsEnabled -and
                !$item.Current.IsOffscreen -and $item.Current.ControlType -eq [ControlType]::Button) {
                $item.GetCurrentPattern([InvokePattern]::Pattern).Invoke()
                return
            }
        }
        if(!$revealed -and $timer.ElapsedMilliseconds -ge 200) {
            if(![QueueReveal]::Home($hwnd,$Player.Id)){throw 'Could not reveal the owned transport.'}
            $revealed=$true
        }
        Start-Sleep -Milliseconds 40
    } while(!$Player.HasExited -and $timer.Elapsed.TotalSeconds -lt 4)
    throw 'Could not invoke Shuffle on the owned transport.'
}

function Read-Trace([string]$Path) {
    if(!(Test-Path -LiteralPath $Path)){return ''}
    $file=[IO.File]::Open($Path,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
    $reader=[IO.StreamReader]::new($file)
    try { return $reader.ReadToEnd() } finally { $reader.Dispose() }
}

function Assert-QueueTrace([string[]]$Events,[bool]$Shuffled) {
    $order=if($Shuffled -and $Events[3] -eq 'queue-start 2'){@(0,2,1)}else{@(0,1,2)}
    $expected=@(
        foreach($slot in $order) {
            "queue-start $slot"
            if($Shuffled -and $slot -eq 0){'queue-shuffle on'}
            "queue-eof $slot"
        }
        "queue-end $($order[-1])"
    )
    if(($Events -join "`n") -cne ($expected -join "`n")) {
        throw "Unexpected queue events [$($Events -join ', ')]."
    }
}

function Assert-Inputs {
    foreach($entry in $hashes.GetEnumerator()) {
        if((Get-FileHash -LiteralPath $entry.Key).Hash -ne $entry.Value) {
            throw "Candidate input changed at $($entry.Key)."
        }
    }
}

$BuildReceipt=(Resolve-Path -LiteralPath $BuildReceipt).Path
$FixtureA=(Resolve-Path -LiteralPath $FixtureA).Path
$FixtureB=(Resolve-Path -LiteralPath $FixtureB).Path
if($FixtureA -eq $FixtureB){throw 'Use two distinct fixture paths.'}
$build=Get-Content -LiteralPath $BuildReceipt -Raw | ConvertFrom-Json
$shell=(Resolve-Path -LiteralPath $build.shell).Path
$hashes=[ordered]@{}
foreach($path in $BuildReceipt,$PSCommandPath,$FixtureA,$FixtureB) {
    $hashes[$path]=(Get-FileHash -LiteralPath $path).Hash
}
$hashes[$shell]=$build.shellSha256
$hashes[(Join-Path (Split-Path $shell) 'MediaPlayer.PlaybackBridge.dll')]=$build.bridgeSha256
if($Engine -contains 'vlc') {
    $hashes[$build.worker]=$build.workerSha256
    $hashes[(Join-Path $build.cache 'runtimes/vlc-x64/plugins/video_output/libdirect3d11_plugin.dll')]=$build.vlcSha
}
if($Engine -contains 'mpc-native') {
    $hashes[(Join-Path $build.cache 'runtimes/mpc-hc-x64/MPCVR/MpcVideoRenderer64.ax')]=$build.mpcSha
}
foreach($suffix in 'ui_gpui/src/main.rs','ui_gpui/src/controls/mod.rs','ui_gpui/bridge.cpp',
                    'playback_client/src/queue.rs','src/playback_controller.cpp') {
    $source=@($build.inputHashes | Where-Object { $_.Path.Replace('\','/').EndsWith("/$suffix") })
    if($source.Count -ne 1){throw "Missing or ambiguous build input $suffix."}
    $hashes[$source[0].Path]=$source[0].Hash
}
Assert-Inputs
if(Test-Path -LiteralPath $OutputDirectory){throw 'Choose a fresh output directory.'}
$out=[IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputDirectory)).FullName
$report=[ordered]@{hashes=$hashes;runs=@();failure=$null}
$modes=if($Shuffle){@('ordered','shuffled')}else{@('ordered')}
try {
    foreach($backend in $Engine) {
        foreach($mode in $modes) {
            $folder=[IO.Directory]::CreateDirectory((Join-Path $out "$backend-$mode")).FullName
            $trace=Join-Path $folder 'playback.log'
            $profile=Join-Path $folder 'profile'
            $start=[Diagnostics.ProcessStartInfo]::new($shell)
            $start.WorkingDirectory=$build.cache
            $start.UseShellExecute=$false
            foreach($arg in '--backend',$backend,'--profile-root',$profile,'--trace',$trace,
                            '--open',$FixtureA,$FixtureA,$FixtureB) {
                $start.ArgumentList.Add($arg)
            }
            $player=[Diagnostics.Process]::Start($start)
            $run=[ordered]@{engine=$backend;mode=$mode;pid=$player.Id;exit=$null;events=@()}
            $report.runs+=@($run)
            $timer=[Diagnostics.Stopwatch]::StartNew()
            try {
                $started=$false
                do {
                    $player.Refresh()
                    if($player.HasExited){throw 'The player exited during the queue.'}
                    if($timer.Elapsed.TotalSeconds -ge 40){throw 'Timed out waiting for end of queue.'}
                    $text=Read-Trace $trace
                    if(!$started -and $player.MainWindowHandle -ne [IntPtr]::Zero -and
                        $text -match '(?m)^queue-start 0\r?$') {
                        if($player.MainModule.FileName -ne $shell){throw 'Unexpected player executable.'}
                        $started=$true
                        if($mode -eq 'shuffled'){Invoke-Shuffle $player}
                    }
                    Start-Sleep -Milliseconds 50
                } until($started -and $text -match '(?m)^queue-end \d+\r?$')
                $run.queueElapsedMs=$timer.ElapsedMilliseconds
                # Catch immediate reopens or duplicate EOF reports after the final item.
                Start-Sleep -Milliseconds 1200
                if($player.HasExited){throw 'The player exited before the close request.'}
            } finally {
                if(!$player.HasExited){$null=$player.CloseMainWindow()}
                if($player.WaitForExit(9000)){$run.exit=$player.ExitCode}
                $player.Dispose()
                $text=Read-Trace $trace
                $run.events=@($text -split '\r?\n' | Where-Object { $_ -match '^queue-(start|eof|end|shuffle) ' })
                if(Test-Path -LiteralPath $trace){$run.traceSha256=(Get-FileHash -LiteralPath $trace).Hash}
                if($null -eq $run.exit -or $run.exit -ne 0){throw "Player $($run.pid) did not exit cleanly."}
            }
            Assert-QueueTrace $run.events ($mode -eq 'shuffled')
            $id=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
            $run.videoSurfaces=[regex]::Matches($text,"(?m)^video-ready $id [1-9]\d*\r?$").Count
            if(!$run.videoSurfaces){throw 'No video surface reported for this engine.'}
            $slots=@(Get-Content -LiteralPath "$profile/userdata/library.txt" | Where-Object { $_ -match '^Q\t' })
            if(($slots -join "`n") -cne "Q`t$FixtureA`nQ`t$FixtureA`nQ`t$FixtureB") {
                throw 'The private profile did not retain both copies of A followed by B.'
            }
            Write-Host "$backend $mode passed"
        }
    }
    Assert-Inputs
} catch {
    $report.failure="$($_.Exception.Message) $($_.ScriptStackTrace)"
    throw
} finally {
    $report | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $out 'result.json')
}

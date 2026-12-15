# Exercise a paused, visible floating window. The parked test never paints or polls
# the player during the dwell. A gate lets the coordinator serialize physical input.
if(!('PausedPlayerDesktop' -as [type])){
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PausedPlayerDesktop {
    [StructLayout(LayoutKind.Sequential)] struct Point { public int x,y; }
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h,IntPtr after,int x,int y,int w,int height,uint flags);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h,out uint pid);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point p);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    public static bool Lower(IntPtr h,uint pid) {
        return GetWindowThreadProcessId(h,out var owner)!=0 && owner==pid &&
            SetWindowPos(h,(IntPtr)1,0,0,0,0,0x13);
    }
    public static bool ExternalForeground(uint owner) {
        return GetWindowThreadProcessId(GetForegroundWindow(),out var front)!=0 && front!=owner;
    }
    public static bool Covered(uint owner,int x,int y) {
        return GetWindowThreadProcessId(WindowFromPoint(new Point{x=x,y=y}),out var under)!=0 && under!=owner;
    }
}
'@
}
$traceGuard=Join-Path $PSScriptRoot 'PausedWindowTrace.ps1'
$proof.traceGuardSha256=(Get-FileHash -LiteralPath $traceGuard).Hash
. $traceGuard
function Confirm-PausedTrace {
    $history=@(Get-Content -LiteralPath $trace -ErrorAction Stop)
    if(!(Test-PausedWindowTrace -Lines $history -Engine $engineName)){
        # Stop before any automated reactivation or subsequent input. The
        # operator may now be using this test instance as a regular player.
        $proof.interruptedByPlayback=$true
        throw 'The test no longer has a single unchanged pause on the requested engine. Leaving this player open.'
    }
}
$pausedGlyph=Get-PaintedGlyph 'Play' 'before-paused'
$before=Read-Position
Confirm-PausedTrace
[GpuiWindowKeys]::Unpin($handle,$player.Id,$false)
if(![PausedPlayerDesktop]::Lower($handle,$player.Id)){throw 'Cannot park the owned floating window.'}
$away=[ordered]@{startedUtc=[DateTime]::UtcNow.ToString('o');requestedSeconds=$AwaySeconds;pid=$player.Id;hwnd=$handle.ToInt64()
    state='paused';positionBefore=$before;engine=$backend;samples=0;coveredCenter=0;restarts=0;longestSampleGapMs=0}
$proof.away=$away
function Wait-PausedBackground($coverForm){
    $null=Wait-For {
        if($coverForm){[Windows.Forms.Application]::DoEvents()}
        [PausedPlayerDesktop]::ExternalForeground($player.Id)
    } 'another application in front' 20000
    $away.startedUtc=[DateTime]::UtcNow.ToString('o')
    $clock=[Diagnostics.Stopwatch]::StartNew()
    $previous=0
    $marker=Join-Path $folder 'away.json'
    $nextMarker=Join-Path $folder "away-$PID.tmp"
    $lastLength=0L
    do{
        if($coverForm){[Windows.Forms.Application]::DoEvents()}
        if($player.HasExited){throw 'Paused player exited while in the background.'}
        $length=(Get-Item -LiteralPath $trace).Length
        if($length -ne $lastLength){
            Confirm-PausedTrace
            $lastLength=$length
        }
        if(![PausedPlayerDesktop]::IsWindowVisible($handle) -or [PausedPlayerDesktop]::IsIconic($handle) -or [GpuiWindowKeys]::IsZoomed($handle)){throw 'Background player left floating window mode.'}
        if(![PausedPlayerDesktop]::ExternalForeground($player.Id)){
            $clock.Restart();$previous=0;$away.samples=0;$away.coveredCenter=0;$away.restarts++
            $away.startedUtc=[DateTime]::UtcNow.ToString('o')
        }
        $ms=$clock.ElapsedMilliseconds
        $away.longestSampleGapMs=[Math]::Max([long]$away.longestSampleGapMs,[long]($ms-$previous))
        $previous=$ms;$away.samples++
        if([PausedPlayerDesktop]::Covered($player.Id,$cxScreen,$cyScreen)){$away.coveredCenter++}
        $away.elapsedSeconds=$clock.Elapsed.TotalSeconds
        if($away.samples%10 -eq 1 -or $ms -ge 1000*$AwaySeconds){
            [IO.File]::WriteAllText($nextMarker,($away|ConvertTo-Json))
            try{[IO.File]::Move($nextMarker,$marker,$true)}
            catch [IO.IOException],[UnauthorizedAccessException]{
                $code=($_.Exception.GetBaseException().HResult -band 0xffff)
                if($_.Exception -is [IO.IOException] -and $code -notin 32,33){throw}
                # A progress reader or AV scanner may hold the old snapshot. The next sample will replace it.
                $away.markerContentions=1+[int]$away.markerContentions
            }
        }
        if($ms -ge 1000*$AwaySeconds -and (!$ReturnGate -or (Test-Path -LiteralPath $ReturnGate))){break}
        Start-Sleep -Milliseconds 1000
    }while($true)
}
$coverForm=$null
try{
    if(![PausedPlayerDesktop]::ExternalForeground($player.Id)){
        Add-Type -AssemblyName System.Windows.Forms
        $coverForm=[Windows.Forms.Form]::new()
        $coverForm.Text='Paused player test'
        $coverForm.ShowInTaskbar=$false
        $coverForm.StartPosition='Manual'
        $coverForm.Size=[Drawing.Size]::new(240,80)
        $coverForm.Location=[Drawing.Point]::new(($cxScreen-120),($cyScreen-40))
        $coverForm.Show()
        $coverForm.Activate()
        [Windows.Forms.Application]::DoEvents()
        $null=[PausedPlayerDesktop]::Lower($handle,$player.Id)
        # Lowering uses SWP_NOACTIVATE, so it cannot transfer keyboard focus.
        # Activate only our test form when the player is still in front.
        if([GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
            $prior=[GpuiWindowKeys]::PinForPointer($coverForm.Handle,$PID)
            try{
                [Windows.Forms.Application]::DoEvents()
                if([GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
                    $caption=$coverForm.PointToScreen([Drawing.Point]::Empty)
                    $tx=[int]($caption.X+$coverForm.ClientSize.Width/2)
                    $ty=[int]($caption.Y-[Windows.Forms.SystemInformation]::CaptionHeight/2)
                    $proof.coverCaptionClick=[GpuiWindowKeys]::ClickVerifiedCaption($coverForm.Handle,$PID,$tx,$ty)
                    [Windows.Forms.Application]::DoEvents()
                }
            }finally{
                [GpuiWindowKeys]::Unpin($coverForm.Handle,$PID,$prior)
            }
        }
    }
    Wait-PausedBackground $coverForm
}finally{
    if($coverForm){$coverForm.Close();$coverForm.Dispose()}
}
Confirm-PausedTrace
if((Get-FileHash -LiteralPath $traceGuard).Hash -ne $proof.traceGuardSha256){throw 'Trace guard changed during the dwell.'}
$returnScript=Join-Path $PSScriptRoot 'AfterPausedDwell.ps1'
$proof.returnDriverSha256=(Get-FileHash -LiteralPath $returnScript).Hash
. $returnScript
if((Get-FileHash -LiteralPath $returnScript).Hash -ne $proof.returnDriverSha256){throw 'Return test source changed during interaction.'}

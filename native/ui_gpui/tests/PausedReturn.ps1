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
$pausedGlyph=Get-PaintedGlyph 'Play' 'before-paused'
$before=Read-Position
[GpuiWindowKeys]::Unpin($handle,$player.Id,$false)
if(![PausedPlayerDesktop]::Lower($handle,$player.Id)){throw 'Cannot park the owned floating window.'}
if(![PausedPlayerDesktop]::ExternalForeground($player.Id)){
    Add-Type -AssemblyName System.Windows.Forms
    $helper=[Windows.Forms.Form]::new()
    try{
        $helper.Text='Paused player test';$helper.ShowInTaskbar=$false
        $helper.Show();$helper.Activate();[Windows.Forms.Application]::DoEvents()
        $null=[PausedPlayerDesktop]::Lower($handle,$player.Id)
    }finally{$helper.Close();$helper.Dispose()}
}
$null=Wait-For {[PausedPlayerDesktop]::ExternalForeground($player.Id)} 'another application in front' 20000
$away=[ordered]@{startedUtc=[DateTime]::UtcNow.ToString('o');requestedSeconds=$AwaySeconds;pid=$player.Id;hwnd=$handle.ToInt64()
    state='paused';positionBefore=$before;engine=$backend;samples=0;coveredCenter=0;restarts=0;longestSampleGapMs=0}
$proof.away=$away
$clock=[Diagnostics.Stopwatch]::StartNew()
$previous=0
$marker=Join-Path $folder 'away.json'
$nextMarker=Join-Path $folder "away-$PID.tmp"
do{
    if($player.HasExited){throw 'Paused player exited while in the background.'}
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
        catch [IO.IOException]{
            if(($_.Exception.GetBaseException().HResult -band 0xffff) -notin 32,33){throw}
            # A progress reader may hold the old snapshot. The next sample will replace it.
            $away.markerContentions=1+[int]$away.markerContentions
        }
    }
    if($ms -ge 1000*$AwaySeconds -and (!$ReturnGate -or (Test-Path -LiteralPath $ReturnGate))){break}
    Start-Sleep -Milliseconds 1000
}while($true)
$away.responsive=[GpuiWindowKeys]::Responsive($handle,$player.Id)
$null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
Reveal-Transport
$null=Wait-For {Find-Control 'Play' -Type $button} 'paused glyph after the background dwell'
$returned=Get-PaintedGlyph 'Play' 'returned-paused'
$after=Read-Position
Record-Check ([Math]::Abs($after-$before) -lt 1 -and (Get-GlyphDistance $pausedGlyph $returned) -lt .10) 'Paused position and drawn Play glyph survived the floating-window background interval'
Click-PlayerControl 'Play' $button -StayOnControl
$playing=Get-PaintedGlyph 'Pause' 'returned-playing'
Record-Check ((Get-GlyphDistance $returned $playing) -gt .10) 'Physical Play changed the painted glyph'
Click-PlayerControl 'Pause' $button -StayOnControl
$again=Get-PaintedGlyph 'Play' 'returned-again'
Record-Check ((Get-GlyphDistance $returned $again) -lt .10) 'Physical Pause restored the painted Play glyph'
function Read-PaintedClock([string]$tag){
    $slider=Find-Control 'Playback position' -Type ([System.Windows.Automation.ControlType]::Slider)
    $bar=$slider.Current.BoundingRectangle
    $img=Join-Path $folder "$tag-window.png"
    Save-PaintedWindow (Join-Path $folder "$tag-window.json") $img ($box[2]-$box[0]) ($box[3]-$box[1])
    $bitmap=[Drawing.Bitmap]::new($img)
    try{
        $sx=$bitmap.Width/($box[2]-$box[0]);$sy=$bitmap.Height/($box[3]-$box[1])
        $center=($bar.Top+$bar.Height/2-$box[1])*$sy
        $bounds=[Drawing.Rectangle]::FromLTRB([int](6*$scale*$sx),[int]($center-11*$scale*$sy),
            [int](($bar.Left-$box[0]-3*$scale)*$sx),[int]($center+11*$scale*$sy))
        $crop=$bitmap.Clone($bounds,$bitmap.PixelFormat)
        try{
            $crop.Save((Join-Path $folder "$tag-clock.png"))
            $mask=[Collections.Generic.List[byte]]::new()
            for($yy=0;$yy -lt $crop.Height;$yy++){for($xx=0;$xx -lt $crop.Width;$xx++){
                $p=$crop.GetPixel($xx,$yy);$mask.Add([byte]([Math]::Min($p.R,[Math]::Min($p.G,$p.B)) -ge 130))
            }}
            return ,$mask.ToArray()
        }finally{$crop.Dispose()}
    }finally{$bitmap.Dispose();Remove-Item -LiteralPath $img}
}
$clockBefore=Read-PaintedClock 'before-skip'
$at=Read-Position
Click-PlayerControl 'Skip forward 30 seconds' $button -StayOnControl
$null=Wait-For { [Math]::Abs((Read-Position)-$at-30) -lt 1 } 'forward skip acknowledgement'
$clockForward=Read-PaintedClock 'after-forward'
$forward=Read-Position
Click-PlayerControl 'Skip back 10 seconds' $button -StayOnControl
$null=Wait-For { [Math]::Abs((Read-Position)-$forward+10) -lt 1 } 'backward skip acknowledgement'
$clockBack=Read-PaintedClock 'after-backward'
Record-Check ((Get-GlyphDistance $clockBefore $clockForward) -gt .001 -and (Get-GlyphDistance $clockForward $clockBack) -gt .001) 'The elapsed clock visibly changed on both physical skips'
Add-Type -Path "$PSScriptRoot/FilmFrames.cs"
Reveal-Transport
$slider=Find-Control 'Playback position' -Type ([System.Windows.Automation.ControlType]::Slider)
$sb=$slider.Current.BoundingRectangle
$w=$box[2]-$box[0];$h=$box[3]-$box[1]
$region=@([int]($box[0]+.16*$w),[int]($box[1]+.30*$h),[int](.68*$w),[int](.33*$h))
$lastFrame=$null;$held=$false
try{
    foreach($fraction in .131,.658){
        $px=[int]($sb.Left+10*$scale+($sb.Width-20*$scale)*$fraction);$py=[int]($sb.Top+$sb.Height/2)
        if(!$held){
            $held=[GpuiWindowKeys]::BeginScrub($handle,$player.Id,$px,$py)
            if(!$held){throw 'Cannot start held seek after the background dwell.'}
            $null=Wait-For { [GpuiWindowKeys]::CaptureFor($handle,$player.Id) -ne [IntPtr]::Zero } 'seek bar capture'
        }
        elseif([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$px,$py) -ne $handle){throw 'Held seek is covered.'}
        try{
            $null=Wait-For {[FilmFrames]::ThumbAt($handle,$px,$py,$scale)} 'painted thumb at the physical pointer' 2500
        }catch{
            $proof.seekObservation=@{target=@($px,$py);pointer=[GpuiWindowKeys]::PhysicalPointer()
                hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$px,$py);position=(Read-Position)
                foreground=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id);capture=[GpuiWindowKeys]::CaptureFor($handle,$player.Id).ToInt64()}
            throw
        }
        Start-Sleep -Milliseconds 550
        $scene=[FilmFrames]::Sample($handle,$region[0],$region[1],$region[2],$region[3])
        if($lastFrame){Record-Check (([FilmFrames]::Difference($lastFrame,$scene) -gt 3) -and [GpuiWindowKeys]::LeftHeld()) 'Both thumb and decoded movie changed during the held drag after the background dwell'}
        $lastFrame=$scene
    }
}finally{if($held){[GpuiWindowKeys]::EndScrub()}}
foreach($heading in 'Media','Playback','Audio','Video','Subtitle','View'){
    Click-PlayerControl $heading $item -StayOnControl
    $null=Wait-For {Find-Control $heading -Type $menu} "visible $heading menu after the background dwell"
    Click-PlayerControl $heading $item -StayOnControl
    $null=Wait-For {!(Find-Control $heading -Type $menu)} "dismissed $heading menu"
    $proof.checks.Add("$heading opened and dismissed after the background dwell")
}
Click-PlayerControl 'Back' $button -StayOnControl
$null=Wait-For {Find-Control 'Music library' -Enabled} 'library after physical Back'
$null=Invoke-Control 'Music library'
$null=Wait-For {Find-Control 'Add folder' -Enabled} 'library page after return'
$proof.checks.Add('Physical Back returned to the library and navigation responded')

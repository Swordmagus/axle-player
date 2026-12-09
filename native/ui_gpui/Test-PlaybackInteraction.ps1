# Runs in the hash-checked Test-UI owner/fixture session. All captures exclude unrelated windows.
Add-Type -AssemblyName System.Drawing.Common
. "$PSScriptRoot/tests/PlaybackGlyph.ps1"
if($ReturnFromApp -or $PausedAway){. "$PSScriptRoot/tests/AppSwitchCover.ps1"}
$button=[System.Windows.Automation.ControlType]::Button
$item=[System.Windows.Automation.ControlType]::MenuItem
$menu=[System.Windows.Automation.ControlType]::Menu
$proof.clicks=[Collections.Generic.List[object]]::new()
$proof.observations=[Collections.Generic.List[object]]::new()
$proof.issues=[Collections.Generic.List[string]]::new()
$proof.glyphSamplerSha256=(Get-FileHash $DialogSampler).Hash
$proof.priorTopmost=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
$proof.dpi=[GpuiWindowKeys]::GetDpiForWindow($handle)
$scale=$proof.dpi/96.0
$work=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$true)
Set-Client ([int][Math]::Min(960*$scale,$work[2]-$work[0])) ([int][Math]::Min(540*$scale,$work[3]-$work[1]))
[GpuiWindowKeys]::KeepOnMonitor($handle,$player.Id)
$box=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
$cxScreen=[int](($box[0]+$box[2])/2)
$cyScreen=[int](($box[1]+$box[3])/2)
$engineName=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
$null=Wait-For {Select-String -LiteralPath $trace -SimpleMatch "video-ready $engineName" -Quiet} 'decoded video' 18000
function Reveal-Transport{
    $y=$box[3]-[int](26*$scale)
    # Two distinct positions also reveal after reactivation at an unchanged pointer coordinate.
    foreach($x in ($cxScreen-32),($cxScreen-16)){
        if([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$y) -ne $handle){throw 'Transport is covered.'}
        Start-Sleep -Milliseconds 30
    }
}
function Record-Check([bool]$ok,[string]$message){
    if($ok){$proof.checks.Add($message)}else{$proof.issues.Add($message)}
}
function Measure-PlayerScene([string]$tag){
    $frameFile=Join-Path $folder "$tag-frame.png"
    $receipt=Join-Path $folder "$tag-frame.json"
    $w=$box[2]-$box[0];$h=$box[3]-$box[1]
    Save-PaintedWindow $receipt $frameFile $w $h
    $r=Get-Content -Raw -LiteralPath $receipt|ConvertFrom-Json
    $bmp=[Drawing.Bitmap]::new($frameFile)
    try{
        $sx=$bmp.Width/$w;$sy=$bmp.Height/$h
        $pixel=$bmp.GetPixel([int]($bmp.Width/2),[int]($bmp.Height*.46))
        $titleInk=0
        for($y=[int](8*$sy*$scale);$y -lt [int](25*$sy*$scale);$y++){
            for($x=[int](88*$sx*$scale);$x -lt [int](167*$sx*$scale);$x++){
                $col=$bmp.GetPixel($x,$y)
                if([Math]::Min($col.R,[Math]::Min($col.G,$col.B)) -ge 128){$titleInk++}
            }
        }
        $top=[Math]::Max($pixel.R,[Math]::Max($pixel.G,$pixel.B))
        $code=if($top -lt 12){'black'}else{
            -join @(if($pixel.R -gt $top*.55){'R'};if($pixel.G -gt $top*.55){'G'};if($pixel.B -gt $top*.55){'B'})
        }
        return [ordered]@{tag=$tag;center=@($pixel.R,$pixel.G,$pixel.B);color=$code;titleInk=$titleInk;wgcTime=$r.wgcSystemRelative100ns;receipt=(Split-Path $receipt -Leaf)}
    }finally{$bmp.Dispose();Remove-Item -LiteralPath $frameFile}
}
Send-OwnedKey 0x24
if(!$PausedAway){Reveal-Transport}
$root=Wait-AccessiblePlayer 'More options'
if(Find-Control 'Pause' -Type $button){$null=Invoke-Control 'Pause' $button}
$null=Wait-For {Find-Control 'Play' -Type $button} 'paused player'
if($PausedAway){
    . "$PSScriptRoot/tests/PausedReturn.ps1"
}elseif($FilmScrub){
    . "$PSScriptRoot/tests/FilmScrub.ps1"
}elseif($ScrubDrag){
    . "$PSScriptRoot/tests/ScrubGesture.ps1"
}else{
    $pausedGlyph=Get-PaintedGlyph 'Play' 'before-play'
    $shown=Measure-PlayerScene 'paused-title'
    $proof.observations.Add($shown)
    $null=Invoke-Control 'Play' $button
    $playingGlyph=Get-PaintedGlyph 'Pause' 'before-pause'
    $reference=Get-GlyphDistance $pausedGlyph $playingGlyph
    if($reference -lt .10){throw 'Play and Pause references have indistinguishable pixel masks.'}
    $null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
    if([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$cxScreen,$cyScreen) -ne $handle){
        throw 'The playing picture is covered.'
    }
    if(![GpuiWindowKeys]::ClickOwnedControl($handle,$player.Id,$cxScreen,$cyScreen,1)){throw 'The verified picture missed its neutral click.'}
    $null=Wait-For {[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)} 'player activation on the neutral click'
    $proof.park=[ordered]@{x=$cxScreen;y=$cyScreen;firstPosition=(Read-Position)
        owner=$handle.ToInt64();pid=$player.Id;resampled=$false}
    $focused=[System.Windows.Automation.AutomationElement]::FocusedElement
    $proof.park.initialUiaFocus=if($focused -and $focused.Current.ProcessId -eq $player.Id){$focused.Current.Name}else{$null}
    $parkTimer=[Diagnostics.Stopwatch]::StartNew()
    $steady=[Diagnostics.Stopwatch]::StartNew()
    $previousPointer=[GpuiWindowKeys]::PhysicalPointer()
    do {
        Start-Sleep -Milliseconds 100
        $at=[GpuiWindowKeys]::PhysicalPointer()
        $proof.park.pointer=$at
        $proof.park.foreground=[PlayerReturnWindow]::Foreground()
        $overPicture=[Math]::Abs($at[0]-$cxScreen) -lt 120*$scale -and [Math]::Abs($at[1]-$cyScreen) -lt 90*$scale
        $proof.park.resampled=$overPicture -and [PlayerReturnWindow]::Parked($handle,$at[0],$at[1]) -and $proof.park.foreground -eq $handle.ToInt64()
        if(!$proof.park.resampled -or $at[0] -ne $previousPointer[0] -or $at[1] -ne $previousPointer[1]){$steady.Restart()}
        $previousPointer=$at
        if($parkTimer.ElapsedMilliseconds -gt 14000){throw 'The active playback picture did not have a stationary pointer for the idle test.'}
    }while($steady.ElapsedMilliseconds -lt 4300)
    $proof.park.steadyMs=$steady.ElapsedMilliseconds
    $idle=Measure-PlayerScene 'playing-idle'
    $idle.titleBarAccessible=[bool](Find-Control 'Playback menu bar')
    $idle.transportAccessible=[bool](Find-Control 'More options')
    $proof.observations.Add($idle)
    Record-Check ($shown.titleInk -gt 4 -and $idle.titleInk -lt .20*$shown.titleInk -and !$idle.titleBarAccessible -and !$idle.transportAccessible) 'Both playback bars disappear visually and from accessibility when idle'
    Reveal-Transport
    $startPosition=Read-Position
    $proof.park.afterPosition=$startPosition
    Record-Check ($startPosition-$proof.park.firstPosition -gt 1) 'Playback advances during the parked idle sample'
    $null=Invoke-Control 'More options' $button
    $null=Wait-For {Find-Control 'Properties' -Type $item} 'More before the task switch'
    Invoke-ReturnCover $handle $player $box $AwaySeconds
    $null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
    Reveal-Transport
    $null=Wait-For {Find-Control 'Pause' -Type $button} 'playing transport on return'
    $position=Read-Position
    $proof.away.positionBefore=$startPosition;$proof.away.positionAfter=$position
    Record-Check ($position-$startPosition -gt .75*$AwaySeconds) 'Native playback advanced while the player was in the background'
    Record-Check (!(Find-Control 'Properties' -Type $item) -and [GpuiWindowKeys]::CaptureFor($handle,$player.Id) -eq [IntPtr]::Zero) 'Return dismisses the old popup and releases input capture'
    if(Find-Control 'Properties' -Type $item){Send-OwnedKey 0x1b}
    $glyph=Get-PaintedGlyph 'Pause' 'returned-playing'
    Record-Check ((Get-GlyphDistance $playingGlyph $glyph) -lt $reference/2) 'Playing glyph matches the captured pause bars after reactivation'
    Click-PlayerControl 'Pause' $button
    $glyph=Get-PaintedGlyph 'Play' 'returned-paused'
    $pos1=Read-Position;Start-Sleep -Milliseconds 300;$pos2=Read-Position
    Record-Check ((Get-GlyphDistance $pausedGlyph $glyph) -lt $reference/2 -and [Math]::Abs($pos2-$pos1) -lt .1) 'Physical Pause repaints the Play glyph and stops the clock'
    Click-PlayerControl 'View' $item -StayOnControl
    $null=Wait-For {Find-Control 'View' -Type $menu} 'View opened after returning'
    Click-PlayerControl 'View' $item -StayOnControl
    $null=Wait-For {!(Find-Control 'View' -Type $menu)} 'View dismissed after returning'
    Click-PlayerControl 'More options' $button
    $null=Wait-For {Find-Control 'Properties' -Type $item} 'More options reopened'
    Record-Check (@([GpuiWindowKeys]::MenuWindows($handle,$player.Id)).Count -gt 0) 'Bottom-right menu opens a visible owned popup after returning'
    Send-OwnedKey 0x1b
    Click-PlayerControl 'Back' $button
    $null=Wait-For {Find-Control 'Music library' -Enabled} 'library navigation after returning'
    $null=Invoke-Control 'Music library'
    $null=Wait-For {Find-Control 'Add folder' -Enabled} 'music library page after navigation'
    $proof.checks.Add('Library navigation responds after the background interval')
}
if($proof.issues.Count){throw ($proof.issues -join '. ')}

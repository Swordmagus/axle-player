# Runs inside Test-UI.ps1 against the exact playback HWND and its accessible controls.
$button=[System.Windows.Automation.ControlType]::Button
$menuItem=[System.Windows.Automation.ControlType]::MenuItem
$menuRole=[System.Windows.Automation.ControlType]::Menu
$engineName=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
$null=Wait-For { Select-String -LiteralPath $trace -SimpleMatch "video-ready $engineName" -Quiet } 'decoded video' 19000
Send-OwnedKey 0x24
$root=Wait-AccessiblePlayer 'More options'
$proof.priorTopmost=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
$proof.dpi=[GpuiWindowKeys]::GetDpiForWindow($handle)
$scale=$proof.dpi/96.0
$work=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$true)
Set-Client ([int][Math]::Min(960*$scale,$work[2]-$work[0])) ([int][Math]::Min(540*$scale,$work[3]-$work[1]))
[GpuiWindowKeys]::KeepOnMonitor($handle,$player.Id)
$proof.clicks=[Collections.Generic.List[object]]::new()
if($DialogSampler){
    Add-Type -AssemblyName System.Drawing.Common
    $proof.glyphSamplerSha256=(Get-FileHash -LiteralPath $DialogSampler).Hash
    $proof.glyphDistances=@{}
}
function Get-PaintedGlyph($name,$tag) {
    $control=Wait-For {Find-Control $name -Type $button} "painted $name button"
    $b=$control.Current.BoundingRectangle
    $client=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
    $w=$client[2]-$client[0];$h=$client[3]-$client[1]
    $temp=Join-Path $folder "$tag-frame.png"
    $receipt=Join-Path $folder "$tag-frame.json"
    $player.Refresh()
    & $DialogSampler sample $player.Id $handle.ToInt64() $shell $player.MainWindowTitle $w $h $receipt $temp | Out-Null
    if($LASTEXITCODE){throw "Player WGC capture failed for $tag."}
    $frame=[Drawing.Bitmap]::new($temp)
    try{
        $cx=($b.Left+$b.Width/2-$client[0])*$frame.Width/$w
        $cy=($b.Top+$b.Height/2-$client[1])*$frame.Height/$h
        $rx=10*$scale*$frame.Width/$w
        $ry=10*$scale*$frame.Height/$h
        $crop=[Drawing.Rectangle]::new([int]($cx-$rx),[int]($cy-$ry),[int](2*$rx),[int](2*$ry))
        $icon=$frame.Clone($crop,$frame.PixelFormat)
        try{
            $icon.Save((Join-Path $folder "$tag-glyph.png"))
            $mask=foreach($y in 0..23){foreach($x in 0..23){
                $p=$icon.GetPixel([int][Math]::Floor(($x+0.5)*$icon.Width/24),[int][Math]::Floor(($y+0.5)*$icon.Height/24))
                [int]([Math]::Min($p.R,[Math]::Min($p.G,$p.B)) -ge 150)
            }}
        }finally{$icon.Dispose()}
    }finally{$frame.Dispose()}
    Remove-Item -LiteralPath $temp
    return ,$mask
}
function Get-GlyphDistance($first,$second){
    return (@(for($i=0;$i -lt $first.Count;$i++){if($first[$i] -ne $second[$i]){$i}}).Count / $first.Count)
}
function Click-PlayerControl($name,$type,[int]$hit=1) {
    $item=Wait-For {Find-Control $name -Type $type -Enabled} "visible $name"
    $bounds=$item.Current.BoundingRectangle
    $x=[int]($bounds.Left+$bounds.Width/2)
    $y=[int]($bounds.Top+$bounds.Height/2)
    $ok=[GpuiWindowKeys]::ClickOwnedControl($handle,$player.Id,$x,$y,$hit)
    $proof.clicks.Add([ordered]@{name=$name;x=$x;y=$y;ownedClick=$ok;maximized=[GpuiWindowKeys]::IsZoomed($handle);capture=[GpuiWindowKeys]::CaptureFor($handle,$player.Id).ToInt64()})
    if(!$ok){throw "Physical click on $name missed its expected window or hit region."}
}
if(Find-Control 'Pause' -Type $button){$null=Invoke-Control 'Pause' $button}
$null=Wait-For {Find-Control 'Play' -Type $button} 'paused video'
if($DialogSampler){
    $referencePlay=Get-PaintedGlyph 'Play' 'before-play'
    Click-PlayerControl 'Play' $button
    $referencePause=Get-PaintedGlyph 'Pause' 'before-pause'
    $separation=Get-GlyphDistance $referencePlay $referencePause
    $proof.glyphDistances.reference=$separation
    if($separation -lt 0.10){throw 'The two captured reference icons are visually indistinguishable.'}
    Click-PlayerControl 'Pause' $button
    $null=Wait-For {Find-Control 'Play' -Type $button} 'paused for the caption test'
}
foreach($heading in 'View','Audio','Playback','Subtitle','Media','Video'){
    Click-PlayerControl $heading $menuItem
    $null=Wait-For {Find-Control $heading -Type $menuRole} "$heading opened"
    Click-PlayerControl 'Maximize' $button 9
    $null=Wait-For {[GpuiWindowKeys]::IsZoomed($handle) -and (Find-Control 'Restore down' -Type $button)} 'native maximization and updated icon'
    Click-PlayerControl 'Restore down' $button 9
    $null=Wait-For {![GpuiWindowKeys]::IsZoomed($handle) -and (Find-Control 'Maximize' -Type $button)} 'native restoration and updated icon'
    $menuStayedOpen=[bool](Find-Control $heading -Type $menuRole)
    if($DialogSampler -and $heading -eq 'View'){
        $observed=Get-PaintedGlyph 'Play' 'restored-play'
        $proof.glyphDistances.restoredPlay=Get-GlyphDistance $referencePlay $observed
        if($proof.glyphDistances.restoredPlay -gt $separation/2){throw 'The restored Play button is painted with the wrong icon.'}
    }
    Click-PlayerControl 'Play' $button
    $null=Wait-For {Find-Control 'Pause' -Type $button} 'Pause shown after physical Play click'
    if($DialogSampler -and $heading -eq 'View'){
        $observed=Get-PaintedGlyph 'Pause' 'restored-pause'
        $proof.glyphDistances.restoredPause=Get-GlyphDistance $referencePause $observed
        if($proof.glyphDistances.restoredPause -gt $separation/2){throw 'The restored Pause button is painted with the wrong icon.'}
    }
    $start=Read-Position
    $null=Wait-For {(Read-Position) -gt $start+0.10} 'media clock advancing after restoration'
    Click-PlayerControl 'Pause' $button
    $null=Wait-For {Find-Control 'Play' -Type $button} 'Play shown after physical Pause click'
    $paused=Read-Position
    Start-Sleep -Milliseconds 230
    if([Math]::Abs((Read-Position)-$paused) -gt 0.10){throw 'Playback clock still advances with the Play icon shown.'}
    if($menuStayedOpen -or [GpuiWindowKeys]::CaptureFor($handle,$player.Id) -ne [IntPtr]::Zero){throw "The $heading menu or its mouse capture survived the caption action."}
    $proof.checks.Add("$heading, caption maximize/restore, physical Play/Pause and media clock agree")
}
if($CaptionSoak){
    # Repeat the reported sequence while decoding continuously, then probe both
    # the menu and transport for the length of the freeze seen in the recording.
    Click-PlayerControl 'Play' $button
    Click-PlayerControl 'View' $menuItem
    $null=Wait-For {Find-Control 'View' -Type $menuRole} 'View during playback'
    Click-PlayerControl 'Maximize' $button 9
    $null=Wait-For {[GpuiWindowKeys]::IsZoomed($handle) -and !(Find-Control 'View' -Type $menuRole)} 'closed View on maximized player'
    Click-PlayerControl 'Restore down' $button 9
    $null=Wait-For {![GpuiWindowKeys]::IsZoomed($handle)} 'restored playing window'
    $watch=[Diagnostics.Stopwatch]::StartNew()
    $proof.soak=[Collections.Generic.List[object]]::new()
    foreach($second in 0,10,20,30){
        $delay=[int](1000*$second-$watch.ElapsedMilliseconds)
        if($delay -gt 0){Start-Sleep -Milliseconds $delay}
        # Reveal by a real move after auto-hide. Validate ownership at this location.
        $box=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
        $x=[int](($box[0]+$box[2])/2);$y=$box[3]-[int](30*$scale)
        if(![GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$y)){throw 'The transport is covered during the playing-window check.'}
        Click-PlayerControl 'Pause' $button
        $null=Wait-For {Find-Control 'Play' -Type $button} 'paused during timed check'
        Click-PlayerControl 'View' $menuItem
        $null=Wait-For {Find-Control 'View' -Type $menuRole} 'responsive View during timed check'
        Click-PlayerControl 'View' $menuItem
        $null=Wait-For {!(Find-Control 'View' -Type $menuRole)} 'responsive View dismissal'
        Click-PlayerControl 'Play' $button
        $null=Wait-For {Find-Control 'Pause' -Type $button} 'resumed during timed check'
        $pos=Read-Position
        $null=Wait-For {(Read-Position) -gt $pos+0.10} 'advancing clock during timed check'
        $proof.soak.Add(@{elapsedMs=$watch.ElapsedMilliseconds;position=$pos})
    }
    $proof.checks.Add('View, Play and Pause accept physical clicks throughout the 30 seconds after restoring during playback')
}

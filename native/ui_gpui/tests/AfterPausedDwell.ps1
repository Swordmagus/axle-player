$away.responsive=[GpuiWindowKeys]::Responsive($handle,$player.Id)
$null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
$proof.interruptedGestures=[Collections.Generic.List[object]]::new()
function Confirm-PlayerForeground {
    if([PausedPlayerDesktop]::ExternalForeground($player.Id)){
        $null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
        $null=Wait-For {![PausedPlayerDesktop]::ExternalForeground($player.Id)} 'owned player foreground'
    }
}
function Click-ReturnedControl($name,$kind){
    for($attempt=1;$attempt -le 12;$attempt++){
        Confirm-PlayerForeground
        $prior=$proof.clicks.Count
        try{
            Click-PlayerControl $name $kind -StayOnControl
            return
        }catch{
            # A false receipt is written only before SendInput. Repeating a delivered click would toggle twice.
            if($attempt -eq 12 -or $proof.clicks.Count -ne ($prior+1)){throw}
            $click=$proof.clicks[$prior]
            if($click.name -ne $name -or $click.ownedClick -ne $false){throw}
            Start-Sleep -Milliseconds 170
        }
    }
}
function Test-ExternalGesture($sample,$ownerPid,$x,$y){
    return $sample.externalForeground -or $sample.hit[1] -ne $ownerPid -or
        $sample.pointer[0] -ne $x -or $sample.pointer[1] -ne $y
}
Confirm-PlayerForeground
Reveal-Transport
$null=Wait-For {Find-Control 'Play' -Type $button} 'paused glyph after the background dwell'
$returned=Get-PaintedGlyph 'Play' 'returned-paused'
$after=Read-Position
Record-Check ([Math]::Abs($after-$before) -lt 1 -and (Get-GlyphDistance $pausedGlyph $returned) -lt .10) 'Paused position and drawn Play glyph survived the floating-window background interval'
Click-ReturnedControl 'Play' $button
$playing=Get-PaintedGlyph 'Pause' 'returned-playing'
Record-Check ((Get-GlyphDistance $returned $playing) -gt .10) 'Physical Play changed the painted glyph'
Click-ReturnedControl 'Pause' $button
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
Click-ReturnedControl 'Skip forward 30 seconds' $button
$null=Wait-For { [Math]::Abs((Read-Position)-$at-30) -lt 1 } 'forward skip acknowledgement'
$clockForward=Read-PaintedClock 'after-forward'
$forward=Read-Position
Click-ReturnedControl 'Skip back 10 seconds' $button
$null=Wait-For { [Math]::Abs((Read-Position)-$forward+10) -lt 1 } 'backward skip acknowledgement'
$clockBack=Read-PaintedClock 'after-backward'
Record-Check ((Get-GlyphDistance $clockBefore $clockForward) -gt .001 -and (Get-GlyphDistance $clockForward $clockBack) -gt .001) 'The elapsed clock visibly changed on both physical skips'
foreach($heading in 'Media','Playback','Audio','Video','Subtitle','View'){
    Click-ReturnedControl $heading $item
    $null=Wait-For {Find-Control $heading -Type $menu} "visible $heading menu after the background dwell"
    Click-ReturnedControl $heading $item
    $null=Wait-For {!(Find-Control $heading -Type $menu)} "dismissed $heading menu"
    $proof.checks.Add("$heading opened and dismissed after the background dwell")
}
Add-Type -Path "$PSScriptRoot/FilmFrames.cs"
$w=$box[2]-$box[0];$h=$box[3]-$box[1]
$region=@([int]($box[0]+.16*$w),[int]($box[1]+.30*$h),[int](.68*$w),[int](.33*$h))
for($attempt=1;$attempt -le 5;$attempt++){
    Confirm-PlayerForeground
    Reveal-Transport
    $slider=Find-Control 'Playback position' -Type ([System.Windows.Automation.ControlType]::Slider)
    $sb=$slider.Current.BoundingRectangle
    $lastFrame=$null;$held=$false
    try{
        foreach($fraction in .131,.658){
            $px=[int]($sb.Left+10*$scale+($sb.Width-20*$scale)*$fraction);$py=[int]($sb.Top+$sb.Height/2)
            if(!$held){
                $held=[GpuiWindowKeys]::BeginScrub($handle,$player.Id,$px,$py)
                if(!$held){throw 'Cannot start held seek after the background dwell.'}
                $null=Wait-For {[GpuiWindowKeys]::CaptureFor($handle,$player.Id) -ne [IntPtr]::Zero} 'seek bar capture'
            }elseif([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$px,$py) -ne $handle){throw 'Held seek is covered.'}
            $null=Wait-For {
                if([PausedPlayerDesktop]::ExternalForeground($player.Id)){throw 'Another process took foreground during the held seek.'}
                [FilmFrames]::ThumbAt($handle,$px,$py,$scale)
            } 'painted thumb at the physical pointer' 2500
            Start-Sleep -Milliseconds 550
            if([PausedPlayerDesktop]::ExternalForeground($player.Id) -or
               [GpuiWindowKeys]::CaptureFor($handle,$player.Id) -eq [IntPtr]::Zero){throw 'The physical gesture lost foreground or capture.'}
            $scene=[FilmFrames]::Sample($handle,$region[0],$region[1],$region[2],$region[3])
            if($lastFrame){Record-Check (([FilmFrames]::Difference($lastFrame,$scene) -gt 3) -and [GpuiWindowKeys]::LeftHeld()) 'Both thumb and decoded movie changed during the held drag after the background dwell'}
            $lastFrame=$scene
        }
        break
    }catch{
        $observation=@{target=@($px,$py);pointer=[GpuiWindowKeys]::PhysicalPointer();attempt=$attempt
            hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$px,$py);position=(Read-Position)
            externalForeground=[PausedPlayerDesktop]::ExternalForeground($player.Id)
            capture=[GpuiWindowKeys]::CaptureFor($handle,$player.Id).ToInt64()}
        $proof.seekObservation=$observation
        if(!(Test-ExternalGesture $observation $player.Id $px $py) -or $attempt -eq 5){throw}
        $proof.interruptedGestures.Add($observation)
    }finally{if($held){[GpuiWindowKeys]::EndScrub()}}
    Start-Sleep -Milliseconds (500*$attempt)
}
Click-ReturnedControl 'Back' $button
$null=Wait-For {Find-Control 'Music library' -Enabled} 'library after physical Back'
$null=Invoke-Control 'Music library'
$null=Wait-For {Find-Control 'Add folder' -Enabled} 'library page after return'
$proof.checks.Add('Physical Back returned to the library and navigation responded')

$away.responsive=[GpuiWindowKeys]::Responsive($handle,$player.Id)
$proof.interruptedGestures=[Collections.Generic.List[object]]::new()
$proof.captionActivations=[Collections.Generic.List[object]]::new()
function Confirm-PlayerForeground([switch]$Expose) {
    if(!$Expose -and [GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){return}
    $null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
    if([GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){return}

    # Windows can expose the player without granting a background process focus.
    # Use the blank title area only if it is still a native HTCAPTION hit on this
    # exact HWND. Never repeat a delivered click or substitute a transport action.
    for($attempt=1;$attempt -le 8;$attempt++){
        Start-Sleep -Milliseconds 180
        if([GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){return}
        $heading=Find-Control 'View' -Type $item -Enabled
        $minimize=Find-Control 'Minimize' -Type $button -Enabled
        if(!$heading -or !$minimize){continue}
        try{
            $v=$heading.Current.BoundingRectangle
            $m=$minimize.Current.BoundingRectangle
        }catch [System.Windows.Automation.ElementNotAvailableException]{continue}
        if($v.IsEmpty -or $m.IsEmpty -or $m.Left-$v.Right -le 8*$scale){continue}
        $tx=[int](($v.Right+$m.Left)/2)
        $ty=[int]($m.Top+$m.Height/2)
        if([GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){return}
        if([GpuiWindowKeys]::ClickVerifiedCaption($handle,$player.Id,$tx,$ty)){
            $proof.captionActivations.Add(@{point=@($tx,$ty);attempt=$attempt})
            break
        }
    }
    $null=Wait-For {[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)} 'the tested player window to own the foreground'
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
function Read-MenuRowPixels($bounds,[switch]$Closed){
    $inset=[Math]::Max(3,[int]($bounds.Height*.15))
    $left=[int]($bounds.Left+$inset);$top=[int]($bounds.Top+$inset)
    $width=[int][Math]::Min($bounds.Width-2*$inset,175*$scale)
    $height=[int]($bounds.Height-2*$inset)
    if($width -lt 12 -or $height -lt 6){throw 'The menu row has no visible interior.'}
    $hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,($left+[int]($width/2)),($top+[int]($height/2)))
    if(!$hit[2]){throw 'Another window covers the menu sample.'}
    $surface=[IntPtr]::new($hit[0])
    if($Closed -and $surface -ne $handle){return}
    $rgb=[FilmFrames]::Sample($surface,$left,$top,$width,$height)
    $light=for($i=0;$i -lt $rgb.Length;$i+=3){
        [int](.2126*$rgb[$i]+.7152*$rgb[$i+1]+.0722*$rgb[$i+2])
    }
    $range=$light | Measure-Object -Minimum -Maximum
    [pscustomobject]@{pixels=$rgb;inkRange=$range.Maximum-$range.Minimum;owner=$surface.ToInt64()
        bounds=@($left,$top,$width,$height)}
}
Confirm-PlayerForeground -Expose
if($DragTitle){
    # An inactive window can need a real caption click for focus. A second
    # press in the same spot inside the user's double-click interval would
    # maximize the client instead of exercising the position-only move loop.
    if($proof.captionActivations.Count){
        Add-Type -AssemblyName System.Windows.Forms
        $proof.captionSettleMs=[Windows.Forms.SystemInformation]::DoubleClickTime+80
        Start-Sleep -Milliseconds $proof.captionSettleMs
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
            throw 'Foreground changed after focusing the caption.'
        }
    }
    $viewBox=(Find-Control 'View' -Type $item -Enabled).Current.BoundingRectangle
    $minBox=(Find-Control 'Minimize' -Type $button -Enabled).Current.BoundingRectangle
    if($minBox.Left-$viewBox.Right -lt 32*$scale){throw 'No blank caption space for an owned drag.'}
    $xx=[int](($minBox.Left+$viewBox.Right)/2)
    $yy=[int]($minBox.Top+$minBox.Height/2)
    $original=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
    if([GpuiWindowKeys]::HitCode($handle,$player.Id,$xx,$yy) -ne 2){throw 'Expected an actual HTCAPTION hit.'}
    $held=[GpuiWindowKeys]::BeginScrub($handle,$player.Id,$xx,$yy)
    if(!$held){throw 'Title drag did not acquire the verified player.'}
    try{
        Start-Sleep -Milliseconds 110
        for($step=1;$step -le 22;$step++){
            if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id) -or
              [GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,($xx+5*$step),($yy+2*$step)) -ne $handle){
                throw 'Lost the owner during the real drag.'
            }
            Start-Sleep -Milliseconds 17
        }
    }finally{[GpuiWindowKeys]::EndScrub()}
    Start-Sleep -Milliseconds 230
    $dragged=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
    $proof.titleDrag=@{before=$original;after=$dragged}
    # UIA reports screen coordinates. Capture crops and the next pointer move
    # must use the actual new client origin even when width and height match.
    $box=$dragged
    $cxScreen=[int](($box[0]+$box[2])/2)
    $cyScreen=[int](($box[1]+$box[3])/2)
    if([Math]::Abs($dragged[0]-$original[0]) -lt 50 -or
        $dragged[2]-$dragged[0] -ne $original[2]-$original[0] -or
        $dragged[3]-$dragged[1] -ne $original[3]-$original[1]){throw 'Title drag did not move the unchanged client.'}
    $proof.checks.Add('Physical title drag moved the client without changing either dimension')
}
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
Add-Type -Path "$PSScriptRoot/FilmFrames.cs"
$proof.menuPaint=[Collections.Generic.List[object]]::new()
foreach($heading in 'Media','Playback','Audio','Video','Subtitle','View'){
    $headingBounds=(Find-Control $heading -Type $item).Current.BoundingRectangle
    Click-ReturnedControl $heading $item
    $menuSurface=Wait-For {Find-Control $heading -Type $menu} "visible $heading menu after the background dwell"
    $entries=$menuSurface.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        [System.Windows.Automation.Condition]::TrueCondition)
    $entry=$entries | Where-Object {
        $c=$_.Current
        $c.Name -and !$c.IsOffscreen -and $c.ProcessId -eq $player.Id -and
            $c.BoundingRectangle.Width -ge 40*$scale -and $c.BoundingRectangle.Height -ge 12*$scale -and
            $c.BoundingRectangle.Height -le 52*$scale
    } | Select-Object -First 1
    if(!$entry){throw "No visible row to sample for $heading."}
    $rowName=$entry.Current.Name
    $rowBox=Wait-For {
        # The flyout window can be recreated while its reveal animation settles.
        # Keep the same row name and owner when reacquiring the accessible node.
        $live=Find-Control $heading -Type $menu
        if(!$live){return}
        $row=$live.FindFirst([System.Windows.Automation.TreeScope]::Descendants,
            [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::NameProperty,$rowName))
        if(!$row -or $row.Current.ProcessId -ne $player.Id){return}
        $first=$row.Current.BoundingRectangle
        if(!$first -or $first.IsEmpty){return}
        Start-Sleep -Milliseconds 45
        $next=$row.Current.BoundingRectangle
        if($next -and $first.Equals($next) -and $next.Top -ge $headingBounds.Bottom-1 -and
           $next.Left -ge $box[0] -and $next.Right -le $box[2] -and $next.Bottom -le $box[3]){return $next}
    } "stable $heading row below the title bar"
    $openPixels=Wait-For {
        $sample=Read-MenuRowPixels $rowBox
        if($sample.inkRange -ge 18){$sample}
    } "painted row content inside $heading"
    Click-ReturnedControl $heading $item
    $null=Wait-For {!(Find-Control $heading -Type $menu)} "dismissed $heading menu"
    $closedPixels=Wait-For {
        $sample=Read-MenuRowPixels $rowBox -Closed
        if($sample -and [FilmFrames]::Difference($openPixels.pixels,$sample.pixels) -ge 3){$sample}
    } "visibly dismissed $heading row on the paused player"
    $difference=[FilmFrames]::Difference($openPixels.pixels,$closedPixels.pixels)
    $proof.menuPaint.Add([ordered]@{heading=$heading;row=$rowName;bounds=$openPixels.bounds
        opened=$openPixels.owner;dismissed=$closedPixels.owner;inkRange=$openPixels.inkRange
        difference=$difference;openRgb=[Convert]::ToBase64String($openPixels.pixels)
        closedRgb=[Convert]::ToBase64String($closedPixels.pixels)})
    if($difference -lt 3){throw "$heading reported an open menu while the sampled player pixels stayed the same."}
    $proof.checks.Add("$heading opened and dismissed after the background dwell")
}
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

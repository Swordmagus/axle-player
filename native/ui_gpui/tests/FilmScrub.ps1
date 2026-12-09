# Match a held seek against independently committed, settled pictures from the
# same movie and renderer. HDR desktop conversion can differ between renderers.
Add-Type -Path "$PSScriptRoot/FilmFrames.cs"
$sliderType=[System.Windows.Automation.ControlType]::Slider
$slider=Find-Control 'Playback position' -Type $sliderType -Enabled
$sb=$slider.Current.BoundingRectangle
$duration=$slider.GetCurrentPattern([System.Windows.Automation.RangeValuePattern]::Pattern).Current.Maximum
if($duration -lt 120){throw 'The film must cover at least two minutes of seekable content.'}
$w=$box[2]-$box[0];$h=$box[3]-$box[1]
$region=@([int]($box[0]+.16*$w),[int]($box[1]+.30*$h),[int](.68*$w),[int](.33*$h))
$y=[int]($sb.Top+$sb.Height/2)
$inset=10*$scale
$travel=$sb.Width-2*$inset
$targets=@(foreach($f in .131,.658,.347,.816,.495){
    $x=[int][Math]::Round($sb.Left+$inset+$travel*$f)
    [ordered]@{x=$x;seconds=(($x-$sb.Left-$inset)/$travel*$duration);fraction=$f}
})
$grab=[GpuiWindowKeys]::PhysicalPointer()
$lastPointer=$null
$refs=[Collections.Generic.List[byte[]]]::new()
$proof.references=[Collections.Generic.List[object]]::new()
$proof.seeks=[Collections.Generic.List[object]]::new()
$proof.duration=$duration;$proof.region=$region
function Sample-Film {return ,([FilmFrames]::Sample($handle,$region[0],$region[1],$region[2],$region[3]))}
function Check-ScrubImage([int]$id,[string]$tag,[Diagnostics.Stopwatch]$watch,[byte[]]$old){
    $changed=$null;$matched=$null;$settled=$null;$thumb=$null;$best=[double]::PositiveInfinity;$samples=0
    $windowStart=$watch.Elapsed.TotalMilliseconds
    do{
        if($null -eq $thumb -and [FilmFrames]::ThumbAt($handle,$targets[$id].x,$y,$scale)){$thumb=$watch.Elapsed.TotalMilliseconds}
        $frame=Sample-Film;$when=$watch.Elapsed.TotalMilliseconds;$samples++
        if($null -eq $changed -and [FilmFrames]::Difference($old,$frame) -gt $limits[$id]){$changed=$when}
        $error=[FilmFrames]::Difference($refs[$id],$frame)
        $best=[Math]::Min($best,$error)
        if($null -eq $matched -and $error -lt $limits[$id]){$matched=$when}
        if($null -eq $settled -and $error -lt .18){$settled=$when}
        if($null -ne $matched -and $null -ne $thumb -and ($null -ne $settled -or $when-$matched -gt 650)){break}
        Start-Sleep -Milliseconds 6
    }while($watch.Elapsed.TotalMilliseconds-$windowStart -lt 2400)
    $held=[GpuiWindowKeys]::LeftHeld()
    $proof.seeks.Add([ordered]@{mode=$tag;targetSeconds=$targets[$id].seconds;held=$held;samples=$samples;
        firstThumbMs=$thumb;firstChangedMs=$changed;firstMatchingMs=$matched;firstStrictMatchMs=$settled;distance=$best;threshold=$limits[$id]})
    Record-Check ($held -and $null -ne $matched -and $null -ne $thumb) "$tag paints both the thumb and the settled scene for target $id before mouse-up"
}
try{
    if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
        $null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
        if(![GpuiWindowKeys]::ClickOwnedControl($handle,$player.Id,$cxScreen,$cyScreen,1)){
            throw 'The player could not receive the neutral activation click.'
        }
        $null=Wait-For {[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)} 'physical activation before seeking'
        Reveal-Transport
        if(Find-Control 'Pause' -Type $button){$null=Invoke-Control 'Pause' $button}
    }
    foreach($tgt in $targets){
        if(![GpuiWindowKeys]::BeginScrub($handle,$player.Id,$tgt.x,$y)){
            $proof.pointerFailure=@{target=@($tgt.x,$y);pointer=[GpuiWindowKeys]::PhysicalPointer()
                hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$tgt.x,$y);leftHeld=[GpuiWindowKeys]::LeftHeld()
                foreground=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id);capture=[GpuiWindowKeys]::CaptureFor($handle,$player.Id).ToInt64()}
            throw 'Cannot click the owned seek bar for a reference.'
        }
        try{
            $null=Wait-For { [GpuiWindowKeys]::CaptureFor($handle,$player.Id) -ne [IntPtr]::Zero } 'thumb capture on reference click'
            $heldAt=Read-Position
            $physical=[GpuiWindowKeys]::PhysicalPointer()
            if($physical[0] -ne $tgt.x -or $physical[1] -ne $y){
                throw "Pointer moved during reference capture from ($($tgt.x),$y) to ($($physical -join ','))."
            }
        }finally{[GpuiWindowKeys]::EndScrub()}
        $lastPointer=@($tgt.x,$y)
        $tolerance=[Math]::Max(1.1,1.5*$duration/$travel)
        try{$null=Wait-For { [Math]::Abs((Read-Position)-$tgt.seconds) -lt $tolerance } 'committed reference target' 7000}
        catch{throw "Reference at x=$($tgt.x) on rail $sb expected $($tgt.seconds)s, held value $heldAt, released value $(Read-Position)s."}
        # The clock can move first. Require a settled decoded scene after the
        # generous decoder allowance, and distinguish every reference below.
        Start-Sleep -Milliseconds 950
        $frame=Sample-Film
        Start-Sleep -Milliseconds 135
        $settled=Sample-Film
        if([FilmFrames]::Difference($settled,$frame) -gt 2){Start-Sleep -Milliseconds 900;$settled=Sample-Film}
        $refs.Add($settled)
        $proof.references.Add(@{fraction=$tgt.fraction;targetSeconds=$tgt.seconds;clock=(Read-Position);
            rgb24x14=[Convert]::ToBase64String($settled)})
    }
    $limits=@(for($i=0;$i -lt $refs.Count;$i++){
        $nearest=[double]::PositiveInfinity
        for($j=0;$j -lt $refs.Count;$j++){if($j -ne $i){$nearest=[Math]::Min($nearest,[FilmFrames]::Difference($refs[$i],$refs[$j]))}}
        if($nearest -lt 3.0){throw "Settled references are indistinguishable at $i (distance $nearest)."}
        [Math]::Min(8.0,.30*$nearest)
    })
    foreach($mode in 'paused','playing'){
        Reveal-Transport
        if($mode -eq 'playing'){Click-PlayerControl 'Play' $button -StayOnControl}
        $buttonName=if($mode -eq 'playing'){'Pause'}else{'Play'}
        $null=Wait-For {Find-Control $buttonName -Type $button} "$mode start"
        $held=$false
        try{
            foreach($id in 0,1,2,3){
                $old=Sample-Film
                $px=$targets[$id].x
                $watch=[Diagnostics.Stopwatch]::StartNew()
                if(!$held){
                    if(![GpuiWindowKeys]::BeginScrub($handle,$player.Id,$px,$y)){throw 'Cannot start the owned physical drag.'}
                    $held=$true
                }elseif([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$px,$y) -ne $handle){throw 'Seek movement is covered.'}
                $lastPointer=@($px,$y)
                Check-ScrubImage $id $mode $watch $old
            }
            # Observe decoded intermediate scenes throughout a continuous sweep.
            $moving=[Collections.Generic.List[object]]::new()
            $moveClock=[Diagnostics.Stopwatch]::StartNew()
            $lastScene=-1
            foreach($waypoint in 0,2,4,1,3,1,4,2,0,2,4,1,3,1,4,2){
                $px=$targets[$waypoint].x
                $moveTime=$moveClock.Elapsed.TotalMilliseconds
                if([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$px,$y) -ne $handle){throw 'Continuous sweep was covered.'}
                $lastPointer=@($px,$y)
                $changes=[Collections.Generic.List[object]]::new()
                do{
                    $observed=Sample-Film;$bestId=-1;$bestDistance=[double]::PositiveInfinity
                    for($n=0;$n -lt $refs.Count;$n++){
                        $dist=[FilmFrames]::Difference($refs[$n],$observed)
                        if($dist -lt $limits[$n] -and $dist -lt $bestDistance){$bestId=$n;$bestDistance=$dist}
                    }
                    if($bestId -ge 0 -and $bestId -ne $lastScene){
                        $changes.Add(@{scene=$bestId;ms=$moveClock.Elapsed.TotalMilliseconds;distance=$bestDistance});$lastScene=$bestId
                    }
                    if($moveClock.Elapsed.TotalMilliseconds-$moveTime -lt 70){Start-Sleep -Milliseconds 6}
                }while($moveClock.Elapsed.TotalMilliseconds-$moveTime -lt 70)
                $moving.Add(@{id=$waypoint;ms=$moveTime;sceneChanges=$changes.ToArray()})
            }
            $seen=@($moving | ForEach-Object {$_.sceneChanges} | Where-Object {$null -ne $_})
            $proof.seeks.Add(@{mode="$mode-continuous";moves=$moving.ToArray();changedScenes=$seen.Count})
            Record-Check ($seen.Count -ge 3 -and [GpuiWindowKeys]::LeftHeld()) "Decoded scenes keep changing during the 16-movement $mode sweep"
            # Finish with reversals faster than the preview cadence and hold the last requested scene.
            $sweep=[Collections.Generic.List[object]]::new()
            $sweepClock=[Diagnostics.Stopwatch]::StartNew()
            foreach($id in 0,3,1,2,0,4){
                $px=$targets[$id].x;$old=Sample-Film
                $watch=[Diagnostics.Stopwatch]::StartNew()
                if([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$px,$y) -ne $handle){throw 'Rapid sweep was covered.'}
                $lastPointer=@($px,$y)
                $sweep.Add(@{id=$id;ms=$sweepClock.Elapsed.TotalMilliseconds})
                if($id -ne 4){Start-Sleep -Milliseconds 23}
            }
            Check-ScrubImage 4 "$mode-reversal" $watch $old
            $proof.seeks.Add(@{mode="$mode-sweep";moves=$sweep.ToArray()})
        }finally{if($held){[GpuiWindowKeys]::EndScrub()}}
        $null=Wait-For {Find-Control $buttonName -Type $button} "preserved $mode state after release"
        $after=Read-Position;Start-Sleep -Milliseconds 550;$delta=(Read-Position)-$after
        $expected=$targets[4].seconds
        $stateOk=if($mode -eq 'paused'){[Math]::Abs($delta) -lt .2}else{$delta -gt .15}
        $proof.seeks.Add(@{mode="$mode-release";expected=$expected;position=$after;delta=$delta})
        Record-Check ($stateOk -and [Math]::Abs($after-$expected) -lt [Math]::Max(1.5,1.1*$duration/$travel)) "Release preserves the $mode clock and final scene location"
    }
}finally{
    if($lastPointer){[GpuiWindowKeys]::RestorePointer($lastPointer[0],$lastPointer[1],$grab[0],$grab[1])}
}

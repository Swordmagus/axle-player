# The fixture has six equal blue, red, green, magenta, yellow and cyan sections.
$sliderType=[System.Windows.Automation.ControlType]::Slider
$proof.seeks=[Collections.Generic.List[object]]::new()
$grab=[GpuiWindowKeys]::PhysicalPointer()
$lastPointer=$null
function Get-VideoCode{
    $c=[GpuiWindowKeys]::SampleVideoPixel($handle,$player.Id,$cxScreen,$cyScreen)
    if($c -lt 0){return 'unavailable'}
    $r=$c -band 255;$g=($c -shr 8) -band 255;$b=($c -shr 16) -band 255
    $max=[Math]::Max($r,[Math]::Max($g,$b))
    if($max -lt 12){return 'black'}
    return (-join @(if($r -gt $max*.55){'R'};if($g -gt $max*.55){'G'};if($b -gt $max*.55){'B'}))
}
foreach($mode in 'paused','playing'){
    Reveal-Transport
    if($mode -eq 'playing'){Click-PlayerControl 'Play' $button}
    $stateButton=if($mode -eq 'paused'){'Play'}else{'Pause'}
    $null=Wait-For {Find-Control $stateButton -Type $button} "$mode transport"
    $slider=Find-Control 'Playback position' -Type $sliderType -Enabled
    $sb=$slider.Current.BoundingRectangle
    $duration=$slider.GetCurrentPattern([System.Windows.Automation.RangeValuePattern]::Pattern).Current.Maximum
    if([Math]::Abs($duration-300) -gt 1){throw 'Use the six-band, 300-second optical fixture.'}
    $y=[int]($sb.Top+$sb.Height/2);$held=$false
    try{
        foreach($target in @(@(.25,'R'),@(.76,'RG'),@(.43,'G'),@(.59,'RB'))){
            $fraction=$target[0];$color=$target[1];$x=[int]($sb.Left+$sb.Width*$fraction)
            $watch=[Diagnostics.Stopwatch]::StartNew()
            if(!$held){
                if(![GpuiWindowKeys]::BeginScrub($handle,$player.Id,$x,$y)){throw 'The owned seek bar could not receive the physical button-down.'}
                $held=$true
            }elseif([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$y) -ne $handle){throw 'The seek movement was covered.'}
            $lastPointer=@($x,$y)
            $firstMs=$null
            do{
                if((Get-VideoCode) -eq $color){$firstMs=$watch.Elapsed.TotalMilliseconds;break}
                Start-Sleep -Milliseconds 5
            }while($watch.ElapsedMilliseconds -lt 600)
            $tag="$mode-$color"
            $scene=Measure-PlayerScene $tag
            $physical=[GpuiWindowKeys]::LeftHeld()
            $proof.seeks.Add(@{tag=$tag;target=$fraction;held=$physical;expectedColor=$color;shown=$scene;firstComposedPixelMs=$firstMs})
            Record-Check ($physical -and $scene.color -eq $color) "Decoded picture shows $color at $fraction while the pointer is still held ($mode)"
        }
        # Deliver the final movement and button-up immediately, outside the rail but inside our own client.
        $x=[int]($sb.Left+$sb.Width*.92);$upY=$y-[int](30*$scale)
        if([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$upY) -ne $handle){throw 'Final seek position is covered.'}
        $lastPointer=@($x,$upY)
    }finally{if($held){[GpuiWindowKeys]::EndScrub()}}
    Reveal-Transport
    $null=Wait-For {Find-Control $stateButton -Type $button} "preserved $mode playback after release"
    $null=Wait-For {[Math]::Abs((Read-Position)-276) -lt 4} 'final timeline position'
    $final=Measure-PlayerScene "$mode-release"
    $p=Read-Position;Start-Sleep -Milliseconds 350;$delta=(Read-Position)-$p
    $proof.seeks.Add(@{tag="$mode-release";expectedColor='GB';shown=$final;position=$p;delta=$delta})
    $stateOK=if($mode -eq 'paused'){[Math]::Abs($delta) -lt .12}else{$delta -gt .10}
    Record-Check ($final.color -eq 'GB' -and $stateOK) "Final seek paints cyan and preserves $mode clock on release outside the rail"
}
if($lastPointer){[GpuiWindowKeys]::RestorePointer($lastPointer[0],$lastPointer[1],$grab[0],$grab[1])}

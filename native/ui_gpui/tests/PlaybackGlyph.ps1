function Save-PaintedWindow([string]$Receipt,[string]$Image,[int]$Width,[int]$Height) {
    $player.Refresh()
    $start=[Diagnostics.ProcessStartInfo]::new($DialogSampler)
    $start.UseShellExecute=$false
    $start.CreateNoWindow=$true
    $start.RedirectStandardOutput=$true
    foreach($value in 'sample',$player.Id,$handle.ToInt64(),$shell,$player.MainWindowTitle,$Width,$Height,$Receipt,$Image){
        $start.ArgumentList.Add([string]$value)
    }
    $captureProcess=[Diagnostics.Process]::Start($start)
    try {
        $null=$captureProcess.StandardOutput.ReadToEnd()
        $captureProcess.WaitForExit()
        if($captureProcess.ExitCode){throw "Owned window capture failed for $Receipt."}
    }finally{$captureProcess.Dispose()}
}
function Get-PaintedGlyph($name,$tag) {
    $client=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
    $w=$client[2]-$client[0];$h=$client[3]-$client[1]
    $last=$null
    $clock=[Diagnostics.Stopwatch]::StartNew()
    do {
        $control=Find-Control $name -Type $button
        if($control){
            $b=$control.Current.BoundingRectangle
            $inside= !$b.IsEmpty -and $b.Width -ge 20*$scale -and $b.Height -ge 20*$scale -and
                $b.Left -ge $client[0] -and $b.Right -le $client[2] -and
                $b.Top -ge $client[1] -and $b.Bottom -le $client[3]
            if($inside -and $null -ne $last -and $last.Equals($b)){break}
            $last=if($inside){$b}else{$null}
        }else{$last=$null}
        if($clock.ElapsedMilliseconds -ge 5000){throw "Visible $name glyph did not settle in the client. Last bounds $b, client $($client -join ',')."}
        Start-Sleep -Milliseconds 50
    }while($true)
    $temp=Join-Path $folder "$tag-frame.png"
    $receipt=Join-Path $folder "$tag-frame.json"
    Save-PaintedWindow $receipt $temp $w $h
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
function Click-PlayerControl($name,$type,[int]$hit=1,[switch]$StayOnControl) {
    $item=Wait-For {Find-Control $name -Type $type -Enabled} "visible $name"
    $bounds=$item.Current.BoundingRectangle
    $x=[int]($bounds.Left+$bounds.Width/2)
    $y=[int]($bounds.Top+$bounds.Height/2)
    if($StayOnControl -and [GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$y) -ne $handle){
        throw "The pointer cannot reach the verified $name target."
    }
    $ok=[GpuiWindowKeys]::ClickOwnedControl($handle,$player.Id,$x,$y,$hit)
    $proof.clicks.Add([ordered]@{name=$name;x=$x;y=$y;ownedClick=$ok;maximized=[GpuiWindowKeys]::IsZoomed($handle);foreground=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id);capture=[GpuiWindowKeys]::CaptureFor($handle,$player.Id).ToInt64()})
    if(!$ok){
        $actual=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$x,$y)
        $native=[GpuiWindowKeys]::HitCode($handle,$player.Id,$x,$y)
        $foreground=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)
        throw "Physical click on $name missed its expected target at ($x,$y). Window $($actual[0]), process $($actual[1]), native hit $native, expected $hit, player foreground $foreground."
    }
}

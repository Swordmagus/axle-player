# Invoked by Test-UI.ps1 -LibraryCheckbox with its isolated, populated Video library.
$ErrorActionPreference='Stop'
if(!('CheckboxWindowInput' -as [type])){
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class CheckboxWindowInput {
    [StructLayout(LayoutKind.Sequential)] struct Point { public int X,Y; }
    [StructLayout(LayoutKind.Sequential)] struct Rect { public int L,T,R,B; }
    [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr value);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd,out uint id);
    [DllImport("user32.dll")] static extern bool GetCursorPos(out Point point);
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr hwnd,uint kind);
    [DllImport("user32.dll")] static extern bool ScreenToClient(IntPtr hwnd,ref Point point);
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr hwnd,out Rect rect);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd,StringBuilder value,int size);
    [DllImport("user32.dll",EntryPoint="PostMessageW")] static extern bool Post(IntPtr hwnd,uint msg,IntPtr key,IntPtr data);
    [DllImport("user32.dll")] static extern uint MapVirtualKey(uint code,uint kind);
    [StructLayout(LayoutKind.Sequential)] struct Contrast { public uint bytes,flags; public IntPtr scheme; }
    [DllImport("user32.dll",EntryPoint="SystemParametersInfoW")] static extern bool GetPreference(uint op,uint size,ref Contrast value,uint flags);
    public static bool HighContrast() {
        var value=new Contrast {bytes=(uint)Marshal.SizeOf(typeof(Contrast))};
        if(!GetPreference(0x0042,value.bytes,ref value,0)) throw new InvalidOperationException("Cannot read High Contrast.");
        return (value.flags&1)!=0;
    }
    static bool Owned(IntPtr hwnd,uint pid,bool physical) {
        var name=new StringBuilder(64);
        return hwnd!=IntPtr.Zero && GetWindowThreadProcessId(hwnd,out uint actual)!=0 && actual==pid &&
            GetClassName(hwnd,name,name.Capacity)!=0 && name.ToString()=="Zed::Window" && (!physical || GetForegroundWindow()==hwnd);
    }
    public static bool Mouse(IntPtr hwnd,uint pid,int x,int y,uint msg,bool left,bool physical) {
        var p=new Point {X=x,Y=y};
        if(!Owned(hwnd,pid,physical) || (msg!=0x200 && msg!=0x201 && msg!=0x202)) return false;
        if(physical && (!GetCursorPos(out var actual) || actual.X!=x || actual.Y!=y || GetAncestor(WindowFromPoint(p),2)!=hwnd)) return false;
        if(!ScreenToClient(hwnd,ref p) || !GetClientRect(hwnd,out var r) || p.X<0 || p.Y<0 || p.X>=r.R || p.Y>=r.B) return false;
        return Post(hwnd,msg,(IntPtr)(left?1:0),(IntPtr)((p.Y<<16)|(p.X&65535)));
    }
    public static bool Space(IntPtr hwnd,uint pid,bool down,bool physical) {
        long state=1L|((long)MapVirtualKey(32,0)<<16);
        return Owned(hwnd,pid,physical) && Post(hwnd,down?0x100u:0x101u,(IntPtr)32,(IntPtr)(down?state:state|(3L<<30)));
    }
}
'@
}
$samples=@{}
$previewWhite=@{}
$physical=$CheckboxInput -eq 'Physical'
$proof.checkboxInput=$CheckboxInput
$proof.checkboxMouseEvents=[Collections.Generic.List[object]]::new()
$proof.checkboxStates=[Collections.Generic.List[object]]::new()
$proof.checkboxDeltas=[Collections.Generic.List[object]]::new()
$proof.checkboxDriverSha256=(Get-FileHash -LiteralPath $PSCommandPath).Hash
$proof.checkboxSamplerSha256=(Get-FileHash -LiteralPath $DialogSampler).Hash
$linked=@($build.inputHashes|Where-Object {$_.Path.Replace('\','/').EndsWith('/ui_gpui/src/library_ui/mod.rs')})
if($linked.Count -ne 1){throw 'Missing unique library rendering source in the shell receipt.'}
$proof.checkboxSourceSha256=$linked[0].Hash
$proof.checkboxHighContrast=[CheckboxWindowInput]::HighContrast()

function Control-Rect([string]$Name){
    $element=Wait-For {Find-Control $Name -Enabled} "owned $Name"
    $r=$element.Current.BoundingRectangle
    if($r.IsEmpty -or ![double]::IsFinite($r.X+$r.Y+$r.Width+$r.Height) -or $r.Width -lt 2 -or $r.Height -lt 2){
        throw "Invalid screen bounds for $Name ($r)."
    }
    $r
}
function Point-At([string]$Name,[double]$YFraction=0.5){
    $r=Control-Rect $Name
    $x=[int][Math]::Floor($r.X+$r.Width*.5);$y=[int][Math]::Floor($r.Y+$r.Height*$YFraction)
    if($physical -and ![GpuiWindowKeys]::HoverPhysical($handle,$player.Id,$x,$y)){throw "Pointer target outside the visible verified player: $Name at $x,$y."}
    $pointer.last=@($x,$y)
    $pointer.target=$Name
    Send-Mouse 0x200 $pointer.down
}
function Send-Mouse([uint32]$Message,[bool]$Left){
    $x,$y=$pointer.last
    $box=[GpuiWindowKeys]::ClientBox($handle)
    $sent=[CheckboxWindowInput]::Mouse($handle,$player.Id,$x,$y,$Message,$Left,$physical)
    $proof.checkboxMouseEvents.Add([ordered]@{hwnd=$handle.ToInt64();pid=$player.Id;target=$pointer.target;message=('0x{0:X4}' -f $Message);
        left=$Left;sent=$sent;screenXY=@($x,$y);clientXY=@(($x-$box[0]),($y-$box[1]));foreground=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)})
    if(!$sent){throw "Could not send mouse message $Message to owned $($pointer.target) at $x,$y in $CheckboxInput mode."}
}
function Click-Part([bool]$Down){
    if($Down){Send-Mouse 0x201 $true}else{Send-Mouse 0x202 $false}
    $pointer.down=$Down
}
function Expect-Selection([bool]$On){
    $null=Wait-For {Test-Selected 'Select Alpha' $On ([System.Windows.Automation.ControlType]::CheckBox)} "Alpha checkbox toggled=$On"
}
function Save-State([string]$Name,[switch]$Actions){
    Start-Sleep -Milliseconds 140
    $client=[GpuiWindowKeys]::ClientBox($handle)
    $width=$client[2]-$client[0];$height=$client[3]-$client[1]
    $bounds=[ordered]@{alpha=Control-Rect 'Select Alpha';zulu=Control-Rect 'Select Zulu'}
    if($Actions){$bounds.play=Control-Rect 'Play Alpha';$bounds.more=Control-Rect 'More options for Alpha'}
    $png=Join-Path $folder "$Name.png";$json=Join-Path $folder "$Name.json"
    $player.Refresh()
    & $DialogSampler sample $player.Id $handle.ToInt64() $shell $player.MainWindowTitle $width $height $json $png | Out-Null
    if($LASTEXITCODE){throw "Owned WGC failed for $Name ($LASTEXITCODE)."}
    $receipt=Get-Content -LiteralPath $json -Raw|ConvertFrom-Json
    $previewWhite[$Name]=[double]$receipt.preview.referenceWhiteNits
    if(!($previewWhite[$Name] -gt 0)){throw "Missing preview calibration at $Name"}
    $proof.checkboxActiveHdr=[bool]$receipt.display.activeHdr
    if($receipt.pid -ne $player.Id -or $receipt.hwnd -ne $handle.ToInt64() -or ($receipt.clientScreen -join ',') -ne ($client -join ',')){
        throw "Capture ownership or geometry changed at $Name. WGC HWND $($receipt.hwnd), client $($receipt.clientScreen -join ','); expected $handle, $($client -join ',')."
    }
    $actual=[GpuiWindowKeys]::Pointer()
    if($physical -and ($actual -join ',') -ne ($pointer.last -join ',')){
        throw "Physical pointer moved at $Name. Expected $($pointer.last -join ','), observed $($actual -join ',')."
    }
    $image=[Drawing.Bitmap]::new($png)
    $state=@{};$boxes=[ordered]@{}
    try{
        foreach($entry in $bounds.GetEnumerator()){
            $r=$entry.Value
            if($r.X -lt $client[0] -or $r.Y -lt $client[1] -or $r.Right -gt $client[2]+1 -or $r.Bottom -gt $client[3]+1){throw "Control outside captured client: $($entry.Key) $r."}
            $boxes[$entry.Key]=@($r.X,$r.Y,$r.Width,$r.Height)
            $pixels=[int[]]::new(26*26)
            for($y=0;$y -lt 26;$y++){
                for($x=0;$x -lt 26;$x++){
                    $sx=[Math]::Floor(($r.Left-$client[0]+($x+.5)*$r.Width/26)*$image.Width/$width)
                    $sy=[Math]::Floor(($r.Top-$client[1]+($y+.5)*$r.Height/26)*$image.Height/$height)
                    $pixels[$y*26+$x]=$image.GetPixel([int]$sx,[int]$sy).ToArgb()
                }
            }
            $state[$entry.Key]=$pixels
        }
        $proof.checkboxStates.Add([ordered]@{name=$Name;png=[IO.Path]::GetFileName($png);sha256=(Get-FileHash -LiteralPath $png).Hash;
            input=$CheckboxInput;pointer=$actual;targetScreen=$pointer.last;physicalScreen=$actual;foreground=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id);
            dpi=$receipt.dpi;clientScreen=$client;previewSize=@($image.Width,$image.Height);controlScreen=$boxes})
    }finally{$image.Dispose()}
    $samples[$Name]=$state
}
function Difference([string]$From,[string]$To,[string]$Item,[string]$Area,[int]$Codes,[double]$Min,[double]$Max=1){
    $a=$samples[$From][$Item];$b=$samples[$To][$Item];$n=0;$changed=0
    for($y=0;$y -lt 26;$y++){for($x=0;$x -lt 26;$x++){
        $edge=[Math]::Min([Math]::Min($x,25-$x),[Math]::Min($y,25-$y))
        if(($Area -eq 'ring' -and $edge -gt 1) -or ($Area -eq 'inside' -and $edge -lt 6)){continue}
        $i=$y*26+$x;$d=0
        foreach($shift in 0,8,16){$d=[Math]::Max($d,[Math]::Abs((($a[$i] -shr $shift) -band 255)-(($b[$i] -shr $shift) -band 255)))}
        $n++;if($d -ge $Codes){$changed++}
    }}
    $fraction=$changed/$n
    $proof.checkboxDeltas.Add([ordered]@{from=$From;to=$To;control=$Item;area=$Area;srgb8Delta=$Codes;changed=$changed;pixels=$n;fraction=$fraction})
    if($fraction -lt $Min -or $fraction -gt $Max){throw "$Item $Area ($From to $To): $changed/$n pixels differ by $Codes; expected fraction $Min to $Max."}
}

function Face-BrightnessStep([string]$From,[string]$To,[double]$Reference){
    $a=$samples[$From].alpha;$b=$samples[$To].alpha
    $linear=0..255|ForEach-Object {$v=$_/255.0;if($v -le .04045){$v/12.92}else{[Math]::Pow(($v+.055)/1.055,2.4)}}
    $steps=foreach($y in 6..19){foreach($x in 6..19){
        $i=26*$y+$x;$delta=0.0
        foreach($channel in @(@(16,.2126),@(8,.7152),@(0,.0722))){
            $shift=$channel[0]
            $after=$linear[($b[$i] -shr $shift) -band 255]*$previewWhite[$To]
            $before=$linear[($a[$i] -shr $shift) -band 255]*$previewWhite[$From]
            $delta+=$channel[1]*($after-$before)
        }
        $delta
    }}
    $sorted=@($steps|Sort-Object);$median=($sorted[97]+$sorted[98])/2
    # Each PNG was normalized to the white logged by its sampler. Decode to
    # absolute luminance before comparing with the recorded reference delta.
    $step=$median
    $proof.checkboxDeltas.Add([ordered]@{from=$From;to=$To;control='alpha';area='inside';pixels=$steps.Count;captureWhiteBefore=$previewWhite[$From];captureWhiteAfter=$previewWhite[$To];referenceStepNits=$Reference;observedStepNits=$step})
    if($step -le 0 -or ($proof.checkboxActiveHdr -and [Math]::Abs($step-$Reference) -gt .55)){
        throw "Unchecked face brightness ($From to $To) changed by $step nits at reference white; expected a positive step ($Reference ±0.55 for HDR)."
    }
}

$context=[CheckboxWindowInput]::SetThreadDpiAwarenessContext([IntPtr](-4))
if(!$context.ToInt64()){throw 'Cannot establish per-monitor physical coordinates.'}
$pointer=[ordered]@{original=$null;last=$null;target=$null;down=$false}
try{
    $pointer.original=[GpuiWindowKeys]::Pointer()
    $dpi=[GpuiWindowKeys]::GetDpiForWindow($handle);$work=[GpuiWindowKeys]::Work($handle)
    Set-Client ([Math]::Min([int](940*$dpi/96),$work[2]-$work[0]-12)) ([Math]::Min([int](690*$dpi/96),$work[3]-$work[1]-12))
    $root=Wait-AccessiblePlayer 'Video library'
    $null=Invoke-Control 'Video library'
    $null=Wait-For {Find-Control 'Select Alpha' -Enabled} 'the populated gallery'
    if($physical){
        $null=[GpuiWindowKeys]::ActivateOwned($handle,$player.Id)
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){$root.SetFocus()}
        $null=Wait-For {[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)} 'the verified player foreground'
    }
    Point-At 'Music library';Expect-Selection $false
    Start-Sleep -Milliseconds 400
    Save-State cold -Actions
    Point-At 'Alpha' 0.35;Save-State body -Actions
    Point-At 'Select Alpha';Save-State direct -Actions
    Point-At 'Play Alpha';Save-State overPlay -Actions
    Point-At 'More options for Alpha';Save-State overMore -Actions
    foreach($state in 'body','direct','overPlay','overMore'){
        foreach($item in 'alpha','play','more'){Difference cold $state $item all 8 .04}
    }
    $proof.checks.Add('Window pixels show all three card controls while the pointer is over the body or any individual control')
    Point-At 'Select Alpha';Click-Part $true;Save-State down;Expect-Selection $false
    if($LibraryTheme -eq 'Dark' -and !$proof.checkboxHighContrast){
        Face-BrightnessStep body direct 1.96
        Face-BrightnessStep direct down .83
        $proof.checks.Add('Unchecked hover and press brighten the face, with recording-relative steps verified on HDR')
    }
    Click-Part $false;Expect-Selection $true
    Point-At 'Music library';Save-State selected
    Difference cold selected alpha inside 12 .35
    Difference cold selected zulu all 8 .04
    $null=Wait-For {Find-Control 'Play next' -Enabled} 'the batch action bar'
    Point-At 'Select Alpha';Save-State checkedHover
    Click-Part $true;Save-State checkedPress;Expect-Selection $true
    if($proof.checkboxHighContrast){
        Difference selected checkedHover alpha inside 8 0 .045
        Difference checkedHover checkedPress alpha inside 8 0 .045
    }else{
        Difference selected checkedHover alpha inside 2 .25
        Difference checkedHover checkedPress alpha inside 2 .25
    }
    Point-At 'Alpha' .35;Click-Part $false;Expect-Selection $true
    Point-At 'Music library';Save-State canceled
    Difference selected canceled alpha all 8 0 .045
    $proof.checks.Add('Press waits for release, checked feedback follows the active palette, and drag-out cancels without playing')
    Point-At 'Select Alpha';Click-Part $true;Click-Part $false;Expect-Selection $false
    Point-At 'Music library'
    if($physical){(Find-Control 'Alpha' -Enabled).SetFocus()}
    else{
        # Focus the card inside its own GPUI tree. Releasing outside cancels
        # playback without asking UIA or Windows for foreground activation.
        Point-At 'Alpha' .35;Click-Part $true;Point-At 'Music library';Click-Part $false
    }
    Send-OwnedKey 0x09
    if($physical){
        $null=Wait-For {(Find-Control 'Select Alpha' -Enabled).Current.HasKeyboardFocus} 'keyboard focus on the Alpha checkbox'
    }
    $proof.checkboxUiaFocus=(Find-Control 'Select Alpha' -Enabled).Current.HasKeyboardFocus
    Save-State focused
    Difference cold focused alpha ring 12 .14
    if(![CheckboxWindowInput]::Space($handle,$player.Id,$true,$physical)){throw 'Owned Space down failed.'}
    Start-Sleep -Milliseconds 140
    Expect-Selection $false
    if(![CheckboxWindowInput]::Space($handle,$player.Id,$false,$physical)){throw 'Owned Space up failed.'}
    Expect-Selection $true
    $null=Invoke-Control 'Clear selection';Expect-Selection $false
    Point-At 'Music library';Save-State cleared -Actions
    foreach($item in 'alpha','play','more'){Difference cold cleared $item all 8 0 .045}
    $proof.checks.Add('Tab reveals the focus ring, Space activates once on release, and clearing restores idle pixels')
}finally{
    if($physical -and $pointer.last){[GpuiWindowKeys]::RestorePointer($pointer.last[0],$pointer.last[1],$pointer.original[0],$pointer.original[1])}
    $null=[CheckboxWindowInput]::SetThreadDpiAwarenessContext($context)
}

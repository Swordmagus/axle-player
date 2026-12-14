# Test-UI.ps1 -LibraryMenus provides receipt, instance, input and cleanup checks.
$button=[System.Windows.Automation.ControlType]::Button
$item=[System.Windows.Automation.ControlType]::MenuItem
Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class LibraryMenuPlacement {
    [StructLayout(LayoutKind.Sequential)] struct Rect {public int l,t,r,b;}
    [StructLayout(LayoutKind.Sequential)] struct Mon {public int size;public Rect monitor, work;public uint flags;}
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h,out uint p);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h,StringBuilder s,int n);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h,out Rect r);
    [DllImport("user32.dll")] static extern IntPtr MonitorFromRect(ref Rect r,uint f);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern bool GetMonitorInfo(IntPtr h,ref Mon m);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h,IntPtr z,int x,int y,int w,int ht,uint flags);
    static void Own(IntPtr h,uint pid) {var name=new StringBuilder(80);
        if(h==IntPtr.Zero||pid==0||GetWindowThreadProcessId(h,out var p)==0||p!=pid||GetClassName(h,name,80)==0||name.ToString()!="Zed::Window")throw new InvalidOperationException("Player identity changed.");}
    public static int[] Outer(IntPtr h,uint pid) {Own(h,pid);var old=SetThreadDpiAwarenessContext((IntPtr)(-4));try {
        if(!GetWindowRect(h,out var r))throw new InvalidOperationException("Window bounds unavailable.");return new[]{r.l,r.t,r.r,r.b};
    }finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}}
    public static int[] Work(int[] b) {var old=SetThreadDpiAwarenessContext((IntPtr)(-4));try {
        var r=new Rect{l=b[0],t=b[1],r=b[2],b=b[3]};var m=new Mon{size=Marshal.SizeOf<Mon>()};
        if(!GetMonitorInfo(MonitorFromRect(ref r,2),ref m))throw new InvalidOperationException("Monitor work area unavailable.");
        return new[]{m.work.l,m.work.t,m.work.r,m.work.b};
    }finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}}
    public static void Move(IntPtr h,uint pid,int x,int y) {Own(h,pid);var old=SetThreadDpiAwarenessContext((IntPtr)(-4));try {
        if(!SetWindowPos(h,IntPtr.Zero,x,y,0,0,0x215))throw new InvalidOperationException("Owned reposition failed.");
    }finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}}
}
'@
$checks=[ordered]@{theme=$LibraryTheme;shell=$build.shellSha256;worker=$build.workerSha256;bridge=$build.bridgeSha256;
    pid=$player.Id;hwnd=$handle.ToInt64();input='Physical owned hover, keyboard messages and UI Automation';
    samplerSha256=(Get-FileHash -LiteralPath $DialogSampler).Hash;states=[ordered]@{};placement=[ordered]@{}}
$proof.libraryMenuScriptSha256=(Get-FileHash -LiteralPath $PSCommandPath).Hash
function Read-Box([string]$Name,[System.Windows.Automation.ControlType]$Type) {
    $element=Wait-For {Find-Control $Name -Enabled -Type $Type} $Name
    $r=$element.Current.BoundingRectangle
    if($r.IsEmpty -or ![double]::IsFinite($r.X+$r.Y+$r.Width+$r.Height) -or $r.Width -lt 2 -or $r.Height -lt 2){throw "Invalid geometry for $Name."}
    return ,@([int][Math]::Round($r.Left),[int][Math]::Round($r.Top),[int][Math]::Round($r.Right),[int][Math]::Round($r.Bottom))
}
function Point-At([string]$Name,[System.Windows.Automation.ControlType]$Type) {
    $r=Read-Box $Name $Type
    $x=[int](($r[0]+$r[2])/2);$y=[int](($r[1]+$r[3])/2)
    $cl=[GpuiWindowKeys]::ClientBox($handle)
    if($x -lt $cl[0] -or $x -ge $cl[2] -or $y -lt $cl[1] -or $y -ge $cl[3] -or
        ![GpuiWindowKeys]::HoverPhysical($handle,$player.Id,$x,$y)){throw "Owned pointer could not reach $Name."}
}
function Snapshot([string]$Name,[Collections.IDictionary]$Targets){
    Start-Sleep -Milliseconds 275
    $cl=[GpuiWindowKeys]::ClientBox($handle)
    $w=$cl[2]-$cl[0];$h=$cl[3]-$cl[1]
    $regions=[ordered]@{}
    foreach($key in $Targets.Keys){
        $spec=$Targets[$key];$r=Read-Box $spec[0] $spec[1]
        if($r[0] -lt $cl[0]-1 -or $r[1] -lt $cl[1]-1 -or $r[2] -gt $cl[2]+1 -or $r[3] -gt $cl[3]+1){throw "$key is outside the verified client."}
        $regions[$key]=@(($r[0]-$cl[0]),($r[1]-$cl[1]),($r[2]-$cl[0]),($r[3]-$cl[1]))
    }
    $patches=[ordered]@{}
    foreach($key in $regions.Keys){
        $r=$regions[$key]
        $fx,$fy=if($key -eq 'sort'){@(.50,.19)}elseif($key -eq 'trigger'){@(.50,.22)}else{@(.76,.50)}
        $x=[int][Math]::Floor($r[0]+$fx*($r[2]-$r[0]))-4
        $y=[int][Math]::Floor($r[1]+$fy*($r[3]-$r[1]))-2
        $patches[$key]=[int[]]@($x,$y,8,4)
    }
    $tileRight=$null
    if($Name -in 'playlistRest','playlistHover','playlistOpen'){
        # The elevated menu casts a shadow on the button. Sample exposed page
        # beyond the tile at the same height to measure that light loss.
        $tile=Read-Box 'Menu sample' ([System.Windows.Automation.ControlType]::ListItem)
        $tileRight=$tile[2]-$cl[0]
        $x=$tileRight+[int][Math]::Ceiling(20*[GpuiWindowKeys]::GetDpiForWindow($handle)/96.)
        if($x+8 -gt $w){throw 'No exposed page patch beside the playlist tile.'}
        $patches['shadowReference']=[int[]]@($x,$patches['trigger'][1],8,4)
    }
    # Group nearby swatches into one owned WGC frame. At higher DPI two far
    # rows may need separate crops under the sampler's fixed 768 x 192 bound.
    $pending=@($patches.Keys|Sort-Object {$patches[$_][1]})
    $raw=[ordered]@{};$part=0
    while($pending.Count){
        $keys=@($pending[0]);$box=$patches[$keys[0]].Clone()
        foreach($key in @($pending|Select-Object -Skip 1)){
            $p=$patches[$key]
            $l=[Math]::Min($box[0],$p[0]);$t=[Math]::Min($box[1],$p[1])
            $bw=[Math]::Max($box[0]+$box[2],$p[0]+8)-$l;$bh=[Math]::Max($box[1]+$box[3],$p[1]+4)-$t
            if($bw -le 768 -and $bh -le 192){$keys+=@($key);$box=[int[]]@($l,$t,$bw,$bh)}
        }
        $stem=if($part){ "$Name-$part" }else{ $Name }
        $json=Join-Path $folder "$stem.json";$png=Join-Path $folder "$stem.png"
        $player.Refresh()
        & $DialogSampler sample $player.Id $handle.ToInt64() $shell $player.MainWindowTitle $w $h $json $png @box | Out-Null
        if($LASTEXITCODE){throw "Cropped FP16 WGC failed at $stem ($LASTEXITCODE). Use HdrWindowSampler-VolumeDpi.exe with -LibraryMenus."}
        $take=Get-Content -LiteralPath $json -Raw|ConvertFrom-Json
        if($take.pid -ne $player.Id -or $take.hwnd -ne $handle.ToInt64() -or ($cl -join ',') -ne ($take.clientScreen -join ',') -or
            $take.sampleFormat -ne 'DXGI_FORMAT_R16G16B16A16_FLOAT' -or ($take.volumeRoi.xywh -join ',') -ne ($box -join ',') -or
            $take.volumeRoi.words.Length -ne 16*$box[2]*$box[3]){throw "Capture provenance, format or requested FP16 crop changed at $stem."}
        $hash=(Get-FileHash -LiteralPath $json).Hash
        foreach($key in $keys){$raw[$key]=@{file="$stem.json";sha256=$hash;xywh=$patches[$key]}}
        $pending=@($pending|Where-Object {$_ -notin $keys});$part++
    }
    $checks.states[$Name]=@{client=@($w,$h);regions=$regions;raw=$raw;tileRight=$tileRight}
    $checks|ConvertTo-Json -Depth 8|Set-Content -LiteralPath (Join-Path $folder 'library-menu-states.json')
}
function Close-Menu([string]$Row,[System.Windows.Automation.ControlType]$Role=$item){
    Send-OwnedKey 0x1b
    $null=Wait-For {!(Find-Control $Row -Type $Role)} "dismissal of $Row"
}
function Check-Placement([string]$Name,[string]$Trigger,[string]$Row,[bool]$Below){
    $ar=Read-Box $Trigger $button
    $node=Wait-For {Find-Control $Row -Type $item} $Row
    $walker=[System.Windows.Automation.TreeWalker]::RawViewWalker
    for($i=0;$node -and $i -lt 10;$i++){
        if($node.Current.ControlType -eq [System.Windows.Automation.ControlType]::Menu){break}
        $node=$walker.GetParent($node)
    }
    if(!$node -or $node.Current.ControlType -ne [System.Windows.Automation.ControlType]::Menu -or $node.Current.ProcessId -ne $player.Id){throw "Missing owned menu geometry at $Name."}
    $r=$node.Current.BoundingRectangle
    if($r.IsEmpty -or ![double]::IsFinite($r.X+$r.Y+$r.Width+$r.Height)){throw "Invalid menu bounds at $Name."}
    $dpiNow=[GpuiWindowKeys]::GetDpiForWindow($handle);$s=$dpiNow/96.
    $client=[GpuiWindowKeys]::ClientBox($handle);$work=[LibraryMenuPlacement]::Work([int[]]$ar)
    $l=[Math]::Max($client[0],$work[0])+8*$s;$t=[Math]::Max($client[1],$work[1])+8*$s
    $right=[Math]::Min($client[2],$work[2])-8*$s;$bottom=[Math]::Min($client[3],$work[3])-8*$s
    $w=[Math]::Min(218*$s,$right-$l)
    $ideal=($ar[0]+$ar[2]-$w)/2;$x=[Math]::Clamp($ideal,$l,$right-$w)
    $y=if($Below){$ar[3]+4*$s}else{$ar[1]-4*$s-$r.Height}
    $tol=[Math]::Max(2.,1.4*$s)
    $fits=$r.Left -ge $l-$tol -and $r.Top -ge $t-$tol -and $r.Right -le $right+$tol -and $r.Bottom -le $bottom+$tol
    $valid=$fits -and [Math]::Abs($r.Width-$w) -le $tol -and [Math]::Abs($r.Left-$x) -le $tol -and [Math]::Abs($r.Top-$y) -le $tol
    $checks.placement[$Name]=@{trigger=$ar;work=$work;client=$client;dpi=$dpiNow;below=$Below;unclampedLeft=$ideal;
        idealXYWH=@($x,$y,$w,$r.Height);actual=@($r.X,$r.Y,$r.Width,$r.Height);fits=$fits;pass=$valid}
    $checks|ConvertTo-Json -Depth 8|Set-Content -LiteralPath (Join-Path $folder 'library-menu-states.json')
    if(!$valid){throw "Failed recorded menu width, 4 DIP gap or centered/clamped placement at $Name. See library-menu-states.json."}
}
$dpi=[GpuiWindowKeys]::GetDpiForWindow($handle);$scale=$dpi/96.;$work=[GpuiWindowKeys]::Work($handle)
$checks.dpi=$dpi
Set-Client ([Math]::Min([int](920*$scale),$work[2]-$work[0]-16)) ([Math]::Min([int](680*$scale),$work[3]-$work[1]-80))
$root=Wait-AccessiblePlayer 'Video library'
$null=Invoke-Control 'Video library'
$null=Wait-For {Find-Control 'Alpha' -Enabled} 'scanned Alpha'
$sort='Sort by A–Z';$sortOnly=@{sort=@($sort,$button)}
Point-At 'Video library' $button
Snapshot sortRest $sortOnly
Point-At $sort $button
Snapshot sortHover $sortOnly
$null=Invoke-Control $sort $button
$sortChoice=[System.Windows.Automation.ControlType]::RadioButton
$rows=@{sort=@($sort,$button);ascending=@('A–Z',$sortChoice);descending=@('Z–A',$sortChoice);idle=@('Newest first',$sortChoice)}
Point-At 'Z–A' $sortChoice
Snapshot sortPointer $rows
Send-OwnedKey 0x24
Snapshot sortKeyboard $rows
$null=Invoke-Control 'Z–A' $sortChoice
$null=Wait-For {Find-Control 'Sort by Z–A' -Enabled} 'selected descending sort'
$proof.checks.Add('Sort opens, responds to owned pointer and Home, and applies descending order.')

$more='More options for Alpha'
Point-At 'Alpha' $null
$null=Wait-For {Find-Control $more -Enabled -Type $button} 'card command trigger'
Mark-LibraryCapture 'card-baseline'
Wait-LibraryCapture
Mark-LibraryCapture 'card-open'
$null=Invoke-Control $more $button
$null=Wait-For {Find-Control 'Play next' -Enabled -Type $item} 'card context panel'
Snapshot cardMenu @{trigger=@($more,$button);first=@('Play',$item);last=@('Add to play queue',$item)}
Mark-LibraryCapture 'card-settled'
Check-Placement cardAbove $more 'Play next' $false
Close-Menu 'Play next'
$proof.checks.Add('A real video card opens its own menu, exposes queue commands and dismisses with Escape.')

$original=[LibraryMenuPlacement]::Outer($handle,$player.Id)
$ar=Read-Box $more $button;$work=[LibraryMenuPlacement]::Work([int[]]$ar)
try {
    # Put only the verified test player partly above/right of its work area.
    # The actual button stays visible, with enough room below and a clamped right edge.
    $dx=($work[2]-[int](40*$scale))-[int](($ar[0]+$ar[2])/2)
    $dy=($work[1]+[int](40*$scale))-$ar[1]
    [LibraryMenuPlacement]::Move($handle,$player.Id,($original[0]+$dx),($original[1]+$dy))
    $null=Wait-For {$r=Read-Box $more $button;[Math]::Abs($r[1]-$work[1]-40*$scale) -le 3*$scale} 'visible button near work-area top'
    $null=Invoke-Control $more $button
    Snapshot cardFlipped @{trigger=@($more,$button);first=@('Play',$item);last=@('Add to play queue',$item)}
    Check-Placement cardFlipped $more 'Play next' $true
    Close-Menu 'Play next'
} finally {
    [LibraryMenuPlacement]::Move($handle,$player.Id,$original[0],$original[1])
}
$proof.checks.Add('The same card flips below and clamps horizontally on its monitor, then the test restores its window.')

$null=Invoke-Control 'Playlists'
$more='More options for Menu sample';$one=@{trigger=@($more,$button)}
Point-At 'Playlists' $button
Snapshot playlistRest $one
Point-At $more $button
Snapshot playlistHover $one
$null=Invoke-Control $more $button
Point-At 'Add files' $item
Snapshot playlistOpen @{trigger=@($more,$button);row=@('Add files',$item)}
Check-Placement playlistAbove $more 'Add files' $false
Close-Menu 'Add files'
$proof.checks.Add('Real playlist More remains visible over the tile, opens its commands and dismisses.')

Set-Client ([int](460*$scale)) ([int](360*$scale))
$root=Wait-AccessiblePlayer 'Navigation'
if(!(Find-Control 'Video library' -Type $button)){$null=Invoke-Control 'Navigation' $button}
$null=Invoke-Control 'Video library'
$null=Invoke-Control 'Sort by Z–A' $button
Snapshot compactSort @{first=@('A–Z',$sortChoice);last=@('Oldest first',$sortChoice)}
Close-Menu 'A–Z' $sortChoice
$proof.checks.Add('At 460 by 360 DIPs both ends of Sort stay inside the owned client.')
$checks|ConvertTo-Json -Depth 8|Set-Content -LiteralPath (Join-Path $folder 'library-menu-states.json')
$scoreLog=@(& python -B (Join-Path $PSScriptRoot 'tests/Score-LibraryMenus.py') $folder 2>&1)
$scoreExit=$LASTEXITCODE
foreach($line in $scoreLog){Write-Host $line}
if($scoreExit){
    $detail=@($scoreLog|Where-Object { "$_" -like 'FAIL*' })
    if(!$detail){$detail=@($scoreLog|Select-Object -Last 3)}
    throw "Library menu optical assertions failed ($scoreExit). $($detail -join ' / ') See library-menu-optics.json."
}
$proof.checks.Add('Themed trigger, retained matte, signed row transfer and card menu alignment passed optical checks.')

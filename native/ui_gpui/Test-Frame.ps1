#Requires -Version 7
# Run on the reserved Windows test desktop. Opens one player without media.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$OutputDirectory
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

Add-Type -TypeDefinition @'
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using H = System.IntPtr;

public sealed class PlayerFrameProbe {
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect {
        public int Left, Top, Right, Bottom;
        public int Width => Right-Left;
        public int Height => Bottom-Top;
        public override string ToString() => $"{Left},{Top} {Width}x{Height}";
    }
    [StructLayout(LayoutKind.Sequential)] struct Point { public int X,Y; }
    [StructLayout(LayoutKind.Sequential)] struct MonitorInfo { public int Size; public Rect Monitor, Work; public uint Flags; }
    [StructLayout(LayoutKind.Sequential)] struct Placement { public int Size; public uint Flags,Show; public Point Min,Max; public Rect Normal; }
    public sealed class Sample {
        // Screen pixels except NormalWorkspace, which is in placement coordinates.
        public Rect Outer, Client, Visible, Monitor, Work, NormalWorkspace;
        public int Dpi; public uint Style, Show, PlacementFlags;
        public bool Zoomed, NonRude;
        public override string ToString() => $"{Outer}/{Client}/{Visible}/{NormalWorkspace}/{Style}/{Zoomed}/{NonRude}";
    }
    [DllImport("user32.dll")] public static extern H SetThreadDpiAwarenessContext(H value);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern H FindWindowW(string cls, string title);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern H GetPropW(H w, string prop);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(H w, out uint pid);
    [DllImport("user32.dll")] static extern H GetAncestor(H w, uint which);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(H w);
    [DllImport("user32.dll")] static extern bool IsZoomed(H w);
    [DllImport("user32.dll")] static extern bool IsIconic(H w);
    [DllImport("user32.dll")] static extern uint GetWindowLongW(H w, int idx);
    [DllImport("user32.dll")] static extern int GetDpiForWindow(H w);
    [DllImport("user32.dll")] static extern bool GetClientRect(H w, out Rect r);
    [DllImport("user32.dll")] static extern bool ClientToScreen(H w, ref Point p);
    [DllImport("user32.dll")] static extern bool GetWindowRect(H w, out Rect r);
    [DllImport("user32.dll")] static extern bool GetWindowPlacement(H w, ref Placement p);
    [DllImport("user32.dll")] static extern H MonitorFromWindow(H w, uint flags);
    [DllImport("user32.dll")] static extern bool GetMonitorInfoW(H monitor, ref MonitorInfo info);
    [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(H w, int attr, out Rect r, int size);
    [DllImport("user32.dll")] static extern bool PostMessageW(H w, uint msg, H arg, H data);
    [DllImport("user32.dll")] static extern H SendMessageTimeoutW(H w, uint msg, H arg, H data, uint flags, uint ms, out H answer);
    [DllImport("user32.dll")] static extern bool SetWindowPos(H w, H after, int x, int y, int width, int height, uint flags);

    readonly Process player;
    readonly string title;
    public H Window {get; private set;}
    public PlayerFrameProbe(Process player, string title) { this.player=player; this.title=title; }
    public bool Locate() {
        if (player.HasExited) return false;
        H w=FindWindowW("Zed::Window",title);
        if (w==H.Zero || (Window!=H.Zero && Window!=w) ||
            GetWindowThreadProcessId(w,out uint id)==0 || id!=player.Id ||
            GetAncestor(w,2)!=w || !IsWindowVisible(w)) return false;
        Window=w; return true;
    }
    H Owned() {
        if (!Locate()) throw new Exception("Owned player window unavailable.");
        return Window;
    }
    public Sample Read() {
        H w=Owned();
        var s=new Sample { Dpi=GetDpiForWindow(w), Style=GetWindowLongW(w,-16),
                           Zoomed=IsZoomed(w), NonRude=GetPropW(w,"NonRudeHWND")!=H.Zero };
        var m=new MonitorInfo { Size=Marshal.SizeOf<MonitorInfo>() };
        var p=new Placement { Size=Marshal.SizeOf<Placement>() };
        var origin=new Point();
        if (s.Dpi==0 || IsIconic(w) || !GetWindowRect(w,out s.Outer) ||
            !GetClientRect(w,out Rect r) || !ClientToScreen(w,ref origin) ||
            !GetMonitorInfoW(MonitorFromWindow(w,2),ref m) || !GetWindowPlacement(w,ref p) ||
            DwmGetWindowAttribute(w,9,out s.Visible,Marshal.SizeOf<Rect>())!=0)
            throw new Exception("Window geometry unavailable.");
        s.Client=new Rect {Left=origin.X, Top=origin.Y, Right=origin.X+r.Width, Bottom=origin.Y+r.Height};
        s.Monitor=m.Monitor; s.Work=m.Work; s.NormalWorkspace=p.Normal; s.Show=p.Show; s.PlacementFlags=p.Flags;
        return s;
    }
    public void Position(int x,int y,int width,int height) {
        // ASYNCWINDOWPOS, NOACTIVATE, NOZORDER
        if (!SetWindowPos(Owned(),H.Zero,x,y,width,height,0x4014)) throw new Exception("Resize failed.");
    }
    void Post(uint msg, int arg, int data=0) {
        if (!PostMessageW(Owned(),msg,(H)arg,(H)data)) throw new Exception("Window request failed.");
    }
    public void Command(bool maximize) => Post(0x112,maximize ? 0xF030 : 0xF120);
    public void Close() => Post(0x10,0);
    public void F11() {
        Post(0x100,0x7a,0x00570001);
        Post(0x101,0x7a,unchecked((int)0xc0570001));
    }
    int Send(uint msg, int x, int y) {
        int packed=(checked((short)x)&0xffff) | (checked((short)y)<<16);
        if (SendMessageTimeoutW(Owned(),msg,H.Zero,(H)packed,2,750,out H answer)==H.Zero)
            throw new Exception("Timed out probing the owned window.");
        return answer.ToInt32();
    }
    // GPUI's drag and button regions use the last mouse position.
    public void CenterHover(Rect r) => Send(0x200,r.Width/2,r.Height/2);
    public int Hit(int x,int y) => Send(0x84,x,y);
}
'@

function Assert-Inputs {
    foreach ($pair in $hashes.GetEnumerator()) {
        if ((Get-FileHash -LiteralPath $pair.Key).Hash -ne $pair.Value) {
            throw "Hash mismatch for $($pair.Key)."
        }
    }
}
function Check([string]$Name, [bool]$Passed) {
    $report.checks[$Name]=$Passed
    if (!$Passed) { Write-Warning "Failed $Name" }
}
function Wait-Stage([string]$Name, [scriptblock]$Ready) {
    $timer=[Diagnostics.Stopwatch]::StartNew()
    $previous=''; $matches=0
    do {
        Start-Sleep -Milliseconds 80
        $s=$probe.Read()
        $report.geometry[$Name]=$s
        if ((& $Ready $s) -and $previous -eq $s.ToString()) {
            if ((++$matches) -ge 3) { return $s }
        } else { $matches=0 }
        $previous=$s.ToString()
    } while ($timer.Elapsed.TotalSeconds -lt 4)
    throw "Timed out waiting for $Name ($previous)."
}
function Check-Hits([string]$Name, $s, [bool]$Full) {
    $r=$s.Outer
    $probe.CenterHover($s.Client)
    $xs=@(($r.Left+1),($r.Left+[int]($r.Width/2)),($r.Right-2))
    $ys=@(($r.Top+1),($r.Top+[int]($r.Height/2)),($r.Bottom-2))
    # HTTOPLEFT, HTTOP, HTTOPRIGHT, HTLEFT, HTCLIENT, HTRIGHT, HTBOTTOMLEFT, HTBOTTOM, HTBOTTOMRIGHT
    $codes=@(13,12,14,10,1,11,16,15,17)
    $i=0
    foreach ($y in $ys) {
        foreach ($x in $xs) {
            $expected=if ($Full) {1} else {$codes[$i]}
            $actual=$probe.Hit($x,$y)
            $report.hits+=@(@{stage=$Name;x=$x;y=$y;actual=$actual;expected=$expected})
            Check "$Name hit $x,$y" ($expected -eq $actual)
            $i++
        }
    }
}
function Check-Return([string]$Name, $Before, $After) {
    foreach ($field in 'Client','Visible','Outer','NormalWorkspace','Zoomed','Show','Monitor','Dpi','NonRude') {
        Check "$Name $field" ($Before.$field.ToString() -eq $After.$field.ToString())
    }
}
function Check-F11([string]$Name, $Before) {
    $probe.F11()
    $full=Wait-Stage "$Name F11" {param($s) !$s.NonRude}
    foreach ($field in 'Client','Visible','Outer','Monitor') {
        Check "$Name full $field" ($full.$field.ToString() -eq $Before.Monitor.ToString())
    }
    Check-Hits "$Name full" $full $true
    $probe.F11()
    $after=Wait-Stage "$Name return" {param($s) $s.NonRude}
    Check-Return "$Name return" $Before $after
}

$BuildReceipt=(Resolve-Path -LiteralPath $BuildReceipt).Path
$build=Get-Content -Raw -LiteralPath $BuildReceipt | ConvertFrom-Json
$shell=(Resolve-Path -LiteralPath $build.shell).Path
if ([IO.Path]::GetFileName($shell) -ne 'MediaPlayer.GPUI.exe') { throw 'Expected the project GPUI shell.' }
$hashes=[ordered]@{}
foreach ($path in $BuildReceipt,$PSCommandPath) { $hashes[$path]=(Get-FileHash -LiteralPath $path).Hash }
$hashes[$shell]=$build.shellSha256
$hashes[(Join-Path (Split-Path $shell) 'MediaPlayer.PlaybackBridge.dll')]=$build.bridgeSha256
foreach ($suffix in 'src/main.rs','src/controls/mod.rs','gpui_windows/player.patch','gpui_windows/video_plane.rs') {
    $rows=@($build.inputHashes | Where-Object { $_.Path.Replace('\','/').EndsWith("/ui_gpui/$suffix") })
    if ($rows.Count -ne 1) { throw "Missing or ambiguous input $suffix." }
    $hashes[$rows[0].Path]=$rows[0].Hash
}
Assert-Inputs
if (Test-Path -LiteralPath $OutputDirectory) { throw 'Choose a fresh output directory.' }
$out=(New-Item -ItemType Directory -Path $OutputDirectory).FullName
$title="Player frame $(New-Guid)"
$report=[ordered]@{
    hashes=$hashes;title=$title;geometry=[ordered]@{};checks=[ordered]@{};hits=@()
    exit=$null;closed=$false;failures=@()
}
$start=[Diagnostics.ProcessStartInfo]::new($shell)
$start.WorkingDirectory=$build.cache
$start.UseShellExecute=$false
foreach ($arg in '--test-window-title',$title,'--profile-root',"$out/profile",'--trace',"$out/player.log") {
    $start.ArgumentList.Add($arg)
}
$previousDpi=[PlayerFrameProbe]::SetThreadDpiAwarenessContext([IntPtr](-4))
if ($previousDpi -eq [IntPtr]::Zero) { throw 'Per-monitor DPI context unavailable.' }
$player=$probe=$null
try {
    $player=[Diagnostics.Process]::Start($start)
    $report.playerPid=$player.Id
    $probe=[PlayerFrameProbe]::new($player,$title)
    $timer=[Diagnostics.Stopwatch]::StartNew()
    while (!$probe.Locate()) {
        if ($player.HasExited -or $timer.Elapsed.TotalSeconds -ge 10) { throw 'No owned player window.' }
        Start-Sleep -Milliseconds 50
    }
    if ($player.MainModule.FileName -ne $shell) { throw 'Unexpected player image.' }
    $report.hwnd=$probe.Window.ToInt64()
    $initial=Wait-Stage 'Initial' {param($s) !$s.Zoomed -and $s.NonRude}
    $area=$initial.Work
    $minW=[int][math]::Floor(390*$initial.Dpi/96)
    $minH=[int][math]::Floor(300*$initial.Dpi/96)
    $w=[math]::Max($minW+16,[int]($area.Width*0.61))
    $h=[math]::Max($minH+16,[int]($area.Height*0.64))
    if ($area.Width -le $w -or $area.Height -le $h) { throw 'Insufficient work area.' }
    $x=$area.Left+[int](($area.Width-$w)*0.27)
    $y=$area.Top+[int](($area.Height-$h)*0.35)
    $probe.Position($x,$y,$w,$h)
    $normal=Wait-Stage 'Floating' {param($s) $s.Outer.Width -eq $w -and $s.Outer.Height -eq $h}
    Check 'Floating position' ($normal.Outer.Left -eq $x -and $normal.Outer.Top -eq $y)
    Check 'Floating all client' ($normal.Client.ToString() -eq $normal.Outer.ToString())
    Check 'Floating visible bounds' ($normal.Client.ToString() -eq $normal.Visible.ToString())
    Check-Hits 'Floating' $normal $false
    Check-F11 'Floating' $normal

    $probe.Command($true)
    $max=Wait-Stage 'Maximized' {param($s) $s.Zoomed -and $s.NonRude}
    Check 'Maximized client fills work area' ($max.Client.ToString() -eq $normal.Work.ToString())
    Check 'Maximized normal placement' ($max.NormalWorkspace.ToString() -eq $normal.NormalWorkspace.ToString())
    Check-F11 'Maximized' $max
    $probe.Command($false)
    $restored=Wait-Stage 'Restored' {param($s) !$s.Zoomed -and $s.NonRude}
    Check-Return 'Restored' $normal $restored
    Check-Hits 'Restored' $restored $false

    # Exercise actual minimum track enforcement with an undersize request.
    $probe.Position($x,$y,32,32)
    $small=Wait-Stage 'Minimum' {param($s) $s.Outer.Width -lt $w}
    Check 'Minimum client width' ($small.Client.Width -eq $minW)
    Check 'Minimum client height' ($small.Client.Height -eq $minH)
    $probe.Position($x,$y,$w,$h)
    $after=Wait-Stage 'Resized' {param($s) $s.Outer.Width -eq $w -and $s.Outer.Height -eq $h}
    Check-Return 'Resized' $normal $after
} catch {
    $report.failures+="$($_.Exception.Message) $($_.ScriptStackTrace)"
} finally {
    try {
        if ($player) {
            if ($probe -and $probe.Locate() -and $player.MainModule.FileName -eq $shell) {
                $probe.Close()
                $report.closed=$true
            }
            if ($player.WaitForExit(7000)) { $report.exit=$player.ExitCode }
            Check 'Owned graceful exit' ($report.closed -and $report.exit -eq 0)
            $player.Dispose()
        }
        Assert-Inputs
    } catch { $report.failures+=$_.Exception.Message }
    $null=[PlayerFrameProbe]::SetThreadDpiAwarenessContext($previousDpi)
    $report.failures+=@($report.checks.Keys | Where-Object { !$report.checks[$_] })
    $report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath "$out/result.json"
    Write-Host "Window measurements saved in $out/result.json"
}
if ($report.failures.Count) { throw ($report.failures -join [Environment]::NewLine) }
Write-Host "$($report.checks.Count) owned-window checks passed."

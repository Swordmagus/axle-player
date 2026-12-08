#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$FrameProbe,
    [string]$Compiler = 'clang++',
    [Parameter(Mandatory)][string]$BlueFixture,
    [Parameter(Mandatory)][string]$OrangeFixture,
    [ValidateSet('vlc','mpc-native')][string]$Engine = 'vlc'
)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class MenuOptics {
    [StructLayout(LayoutKind.Sequential)] public struct Rect {public int left,top,right,bottom;}
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h,out Rect r);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h,IntPtr after,int x,int y,int w,int t,uint flags);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h,out uint pid);
    [DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr h,uint what);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h,uint msg,IntPtr wp,IntPtr lp);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
    [StructLayout(LayoutKind.Sequential)] public struct Point {public int x,y;}
    [StructLayout(LayoutKind.Sequential)] struct MouseData {public int dx,dy;public uint data,flags,time;public UIntPtr extra;}
    [StructLayout(LayoutKind.Sequential)] struct Input {public uint type;public MouseData mouse;}
    [DllImport("user32.dll")] static extern uint SendInput(uint count,Input[] items,int size);
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern bool GetCursorPos(out Point p);
    [DllImport("user32.dll")] static extern bool SetCursorPos(int x,int y);
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point p);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr h,uint mode);
    [DllImport("user32.dll")] static extern short GetAsyncKeyState(int k);
    [DllImport("user32.dll")] static extern int GetSystemMetrics(int m);
    [DllImport("user32.dll")] static extern IntPtr SendMessage(IntPtr h,uint m,IntPtr wp,IntPtr lp);
    public static bool Activate(IntPtr h,uint pid){
        if(GetWindowThreadProcessId(h,out uint id)==0 || id!=pid || !SetWindowPos(h,new IntPtr(-1),0,0,0,0,0x13))return false;
        SetForegroundWindow(h);
        if(GetForegroundWindow()==h)return true;
        if(!GetWindowRect(h,out Rect rect)||!GetCursorPos(out Point before))return false;
        var p=new Point{x=rect.left+(rect.right-rect.left)*2/3,y=rect.top+(int)(GetDpiForWindow(h)*16/96)};
        System.Threading.Thread.Sleep(12);
        if(!GetCursorPos(out Point idle)||Math.Abs(idle.x-before.x)>1||Math.Abs(idle.y-before.y)>1||
           GetAncestor(WindowFromPoint(p),2)!=h||(GetAsyncKeyState(1)&0x8000)!=0||(GetAsyncKeyState(2)&0x8000)!=0)return false;
        int hit=SendMessage(h,0x84,IntPtr.Zero,new IntPtr((p.y<<16)|(p.x&65535))).ToInt32();
        if(hit!=2)return false;
        var packet=new Input[3];
        packet[0].mouse.flags=0xc001;
        packet[0].mouse.dx=(int)(((p.x-GetSystemMetrics(76))*65536L+32768)/GetSystemMetrics(78));
        packet[0].mouse.dy=(int)(((p.y-GetSystemMetrics(77))*65536L+32768)/GetSystemMetrics(79));
        packet[1].mouse.flags=2;packet[2].mouse.flags=4;
        if(SendInput(3,packet,Marshal.SizeOf(typeof(Input)))!=3)return false;
        for(int i=0;i<40&&GetForegroundWindow()!=h;i++)System.Threading.Thread.Sleep(5);
        if(GetCursorPos(out Point after)&&after.x==p.x&&after.y==p.y)SetCursorPos(before.x,before.y);
        return GetForegroundWindow()==h;
    }
    public static bool OwnedPopup(IntPtr popup,IntPtr owner,uint pid) {
        return popup!=IntPtr.Zero && GetWindowThreadProcessId(popup,out uint actual)!=0 && actual==pid &&
            GetWindow(popup,4)==owner && IsWindowVisible(popup);
    }
}
'@
function Wait-ForValue([scriptblock]$Read,[string]$Label){
    $timer=[Diagnostics.Stopwatch]::StartNew()
    do{$v=& $Read;if($v){return $v};Start-Sleep -Milliseconds 20}while($timer.Elapsed.TotalSeconds -lt 12)
    throw "Timed out waiting for $Label"
}
$receiptPath=(Resolve-Path -LiteralPath $BuildReceipt).Path
$build=Get-Content -Raw -LiteralPath $receiptPath|ConvertFrom-Json
if((Get-FileHash -LiteralPath $build.shell).Hash -ne $build.shellSha256){throw 'Executable differs from its receipt'}
if(Test-Path -LiteralPath $OutputDirectory){throw 'Choose a fresh output directory'}
$dest=(New-Item -ItemType Directory -Path $OutputDirectory).FullName
if($FrameProbe){
    $probe=(Resolve-Path -LiteralPath $FrameProbe).Path
}else{
    $probe=Join-Path $dest 'MenuFrames.exe'
    & $Compiler -std=c++20 -O2 -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DNTDDI_VERSION=0x0A00000B -municode -static '-Wl,--no-insert-timestamp' "$PSScriptRoot/tests/MenuFrames.cpp" -o $probe -ld3d11 -ldxgi -luser32
    if($LASTEXITCODE){throw 'Menu frame probe compilation failed'}
}
$payload=[ordered]@{shell=$build.shell;shellSha256=$build.shellSha256;engine=$Engine;
    buildReceiptSha256=(Get-FileHash -LiteralPath $receiptPath).Hash;testSha256=(Get-FileHash -LiteralPath $PSCommandPath).Hash;
    frameProbeSha256=(Get-FileHash -LiteralPath $probe).Hash;cases=@()}
foreach($case in @(@('blue',$BlueFixture),@('orange',$OrangeFixture))){
    $clip=(Resolve-Path -LiteralPath $case[1]).Path
    $dir=(New-Item -ItemType Directory -Path (Join-Path $dest $case[0])).FullName
    $trace=Join-Path $dir 'playback.log'
    $title="Menu presentation test $Engine $($case[0])"
    $start=[Diagnostics.ProcessStartInfo]::new($build.shell)
    $start.UseShellExecute=$false
    $start.WorkingDirectory=$build.cache
    foreach($arg in '--backend',$Engine,'--open',$clip,'--runtime-root',$build.cache,'--worker',$build.worker,
        '--trace',$trace,'--profile-root',"$dir/profile",'--test-window-title',$title){$start.ArgumentList.Add($arg)}
    $player=[Diagnostics.Process]::Start($start)
    try{
        $main=Wait-ForValue {$player.Refresh();if($player.MainWindowHandle -ne [IntPtr]::Zero){$player.MainWindowHandle}} 'player window'
        $mark=if($Engine -eq 'vlc'){'vlc'}else{'directshow'}
        $null=Wait-ForValue {if(Test-Path -LiteralPath $trace){Select-String -LiteralPath $trace -SimpleMatch "video-ready $mark" -Quiet}} 'active engine'
        if($player.MainModule.FileName -ne $build.shell){throw 'Unexpected process image'}
        if(![MenuOptics]::SetWindowPos($main,[IntPtr]::new(-1),0,0,0,0,0x13)){throw 'Could not expose the test player'}
        $activated=[MenuOptics]::Activate($main,$player.Id)
        $root=[Windows.Automation.AutomationElement]::FromHandle($main)
        $find=[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty,'More options')
        $button=Wait-ForValue {$root.FindFirst([Windows.Automation.TreeScope]::Descendants,$find)} 'More options'
        $trigger=$button.Current.BoundingRectangle
        $x=[int]($trigger.Left+$trigger.Width/2);$y=[int]($trigger.Top+$trigger.Height/2)
        $expand=$null
        if($button.TryGetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern,[ref]$expand)){$expand.Expand()}
        else{$button.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()}
        $pattern='^transport-popup 0 hwnd ([0-9a-f]+) owner'
        $popup=Wait-ForValue {
            $last=Select-String -LiteralPath $trace -Pattern $pattern|Select-Object -Last 1
            if($last){$candidate=[IntPtr][Convert]::ToInt64($last.Matches[0].Groups[1].Value,16)
                if([MenuOptics]::OwnedPopup($candidate,$main,$player.Id)){$candidate}}
        } 'first owned More pane'
        $rect=[MenuOptics+Rect]::new()
        if(![MenuOptics]::GetWindowRect($popup,[ref]$rect)){throw 'Missing menu geometry'}
        $null=[MenuOptics]::PostMessage($main,0x100,[IntPtr]27,[IntPtr]1)
        $null=[MenuOptics]::PostMessage($main,0x101,[IntPtr]27,[IntPtr]1)
        $null=Wait-ForValue {![MenuOptics]::IsWindowVisible($popup)} 'calibration pane to close'
        Start-Sleep -Milliseconds 150
        $measure=[Diagnostics.ProcessStartInfo]::new($probe)
        $measure.UseShellExecute=$false;$measure.CreateNoWindow=$true;$measure.WindowStyle='Hidden';$measure.RedirectStandardError=$true
        foreach($arg in $player.Id,$main.ToInt64(),$build.shell,$dir,$x,$y,$rect.left,$rect.top,$rect.right,$rect.bottom,$title){$measure.ArgumentList.Add([string]$arg)}
        $worker=[Diagnostics.Process]::Start($measure)
        try{if(!$worker.WaitForExit(6000)){$worker.Kill();throw 'Menu probe timed out'}
            if($worker.ExitCode){throw $worker.StandardError.ReadToEnd()}}
        finally{$worker.Dispose()}
        $second=Select-String -LiteralPath $trace -Pattern $pattern|Select-Object -Last 1
        $opened=[IntPtr][Convert]::ToInt64($second.Matches[0].Groups[1].Value,16)
        if(![MenuOptics]::OwnedPopup($opened,$main,$player.Id)){throw 'Measured click did not open the owned menu'}
        $target=[MenuOptics+Rect]::new()
        if(![MenuOptics]::GetWindowRect($opened,[ref]$target) -or $target.left -ne $rect.left -or $target.top -ne $rect.top -or
           $target.right -ne $rect.right -or $target.bottom -ne $rect.bottom){throw 'Reopened menu has different sample coordinates'}
        $payload.cases+=@([ordered]@{color=$case[0];fixtureSha256=(Get-FileHash -LiteralPath $clip).Hash;
                activated=$activated;playerPid=$player.Id;hwnd=$main.ToInt64();popup=$opened.ToInt64();dpi=[MenuOptics]::GetDpiForWindow($main);
                bounds=@($rect.left,$rect.top,$rect.right,$rect.bottom);trigger=@($x,$y);
                framesSha256=(Get-FileHash -LiteralPath "$dir/menu-frames.csv").Hash})
    }finally{
        $null=$player.CloseMainWindow()
        if(!$player.WaitForExit(5500)){$player.Kill($true);$player.WaitForExit()}
        $player.Dispose()
        $payload|ConvertTo-Json -Depth 5|Set-Content -LiteralPath "$dest/result.json"
    }
}
& python -B "$PSScriptRoot/tests/Score-MenuPresentation.py" $dest --check
if($LASTEXITCODE){throw 'Menu presentation did not pass the paired HDR comparison'}

#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt, [Parameter(Mandatory)][string]$ExpectedShell,
    [Parameter(Mandatory)][ValidateSet(96,120,144,168,192,240)][int]$ExpectedDpi,
    [Parameter(Mandatory)][string]$OutputDirectory, [Parameter(Mandatory)][string]$SamplerReceipt,
    [Parameter(Mandatory)][string]$BlueFixture, [Parameter(Mandatory)][string]$OrangeFixture,
    [ValidateSet('vlc','mpc-native')][string]$Engine='vlc', [switch]$Preflight,
    [switch]$RequireHighContrast, [switch]$RequireReducedMotion
)
$ErrorActionPreference='Stop'
$receiptPath=(Resolve-Path -LiteralPath $BuildReceipt).Path
$build=Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json
function Check-Sha([string]$File,[string]$Sha){
    if($Sha -notmatch '^[A-Fa-f0-9]{64}$' -or (Get-FileHash -LiteralPath $File).Hash -ne $Sha){throw "Changed or unpinned input $File"}
}
if($ExpectedShell -ne $build.shellSha256){throw 'The receipt must match the explicit executable pin'}
Check-Sha $build.shell $ExpectedShell
Check-Sha (Join-Path (Split-Path $build.shell) 'MediaPlayer.PlaybackBridge.dll') $build.bridgeSha256
$samplerReceiptPath=(Resolve-Path -LiteralPath $SamplerReceipt).Path
$sampler=Join-Path (Split-Path -Parent $samplerReceiptPath) 'PopupMotion.exe'
$scorer=Join-Path $PSScriptRoot 'tests/Score-PopupMotion.py'
$buildSampler=Get-Content -LiteralPath $samplerReceiptPath -Raw | ConvertFrom-Json
Check-Sha $sampler $buildSampler.samplerSha256
Check-Sha (Join-Path $PSScriptRoot 'tests/PopupMotion.cpp') $buildSampler.sourceSha256
$blue=(Resolve-Path -LiteralPath $BlueFixture).Path
$orange=(Resolve-Path -LiteralPath $OrangeFixture).Path
$proof=[ordered]@{shellSha256=$build.shellSha256;bridgeSha256=$build.bridgeSha256;receiptSha256=(Get-FileHash $receiptPath).Hash;engine=$Engine;
    expectedDpi=$ExpectedDpi;requireHighContrast=[bool]$RequireHighContrast;requireReducedMotion=[bool]$RequireReducedMotion;
    sampler=$buildSampler;testSha256=(Get-FileHash -LiteralPath $PSCommandPath).Hash;scorerSha256=(Get-FileHash -LiteralPath $scorer).Hash;cases=@()}
if($Preflight){$proof;return}
if(Test-Path -LiteralPath $OutputDirectory){throw 'Choose a fresh output directory'}
$out=[IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputDirectory)).FullName
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class GpuiPopupMotion {
    [StructLayout(LayoutKind.Sequential)] public struct Rect {public int left,top,right,bottom;}
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h,out Rect r);
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
    public static bool GetPhysicalRect(IntPtr h,out Rect r){
        var old=SetThreadDpiAwarenessContext(new IntPtr(-4));
        try{return GetWindowRect(h,out r);}finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h,out uint id);
    [DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr h,uint which);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h,IntPtr after,int x,int y,int w,int height,uint flags);
    [StructLayout(LayoutKind.Sequential)] struct MonitorInfo {public uint size;public Rect monitor,work;public uint flags;}
    [DllImport("user32.dll")] static extern IntPtr MonitorFromWindow(IntPtr h,uint flags);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern bool GetMonitorInfo(IntPtr m,ref MonitorInfo info);
    [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr h);
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] static extern void SwitchToThisWindow(IntPtr h,bool alternate);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    public static string PlaceForCapture(IntPtr h,uint pid,uint dpi){
        var old=SetThreadDpiAwarenessContext(new IntPtr(-4));
        try{
            if(GetWindowThreadProcessId(h,out uint actual)==0||actual!=pid||GetDpiForWindow(h)!=dpi)throw new Exception("Unexpected owner PID or monitor DPI");
            var mon=new MonitorInfo{size=(uint)Marshal.SizeOf(typeof(MonitorInfo))};
            if(!GetMonitorInfo(MonitorFromWindow(h,2),ref mon))throw new Exception("No owner monitor work area");
            var area=mon.work;int aw=area.right-area.left,ah=area.bottom-area.top;
            int margin=(int)dpi/3;
            int width=Math.Min(aw-2*margin,(int)Math.Round(1000*dpi/96.0)),height=Math.Min(ah-2*margin,(int)Math.Round(690*dpi/96.0));
            if(width<700*dpi/96.0||height<420*dpi/96.0)throw new Exception("Insufficient visible work area");
            int left=area.left+(aw-width)/3,top=area.top+(ah-height)/3;
            SwitchToThisWindow(h,true);SetForegroundWindow(h);
            if(!SetWindowPos(h,new IntPtr(-1),left,top,width,height,0x240))throw new Exception("Could not pin and place the verified test owner");
            return String.Format("owner {0}, foreground {1}, client target {2},{3},{4},{5}",h,GetForegroundWindow(),left,top,width,height);
        }finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h,uint m,IntPtr w,IntPtr l);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr h,StringBuilder caption,int count);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h,StringBuilder name,int count);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr h,uint mode);
    public static bool Owned(IntPtr p,IntPtr main,uint pid) {
        return p!=IntPtr.Zero && GetWindowThreadProcessId(main,out uint a)!=0 && a==pid &&
             GetWindowThreadProcessId(p,out uint b)!=0 && b==pid && GetWindow(p,4)==main && IsWindowVisible(p);
    }
    public static bool CloseOwner(IntPtr h,uint pid,string expectedTitle) {
        var title=new StringBuilder(256);var cls=new StringBuilder(128);
        return h!=IntPtr.Zero && GetAncestor(h,2)==h && GetWindowThreadProcessId(h,out uint actual)!=0 && actual==pid &&
            GetWindowText(h,title,256)>0 && title.ToString()==expectedTitle && GetClassName(h,cls,128)>0 && cls.ToString()=="Zed::Window" &&
            PostMessage(h,0x10,IntPtr.Zero,IntPtr.Zero);
    }
}
'@
function Await-Menu([scriptblock]$Read,[string]$Name){
    $clock=[Diagnostics.Stopwatch]::StartNew()
    do{$v=& $Read;if($v){return $v};Start-Sleep -Milliseconds 15}while($clock.Elapsed.TotalSeconds -lt 9)
    throw "Timed out waiting for $Name."
}
function Button([string]$name){
    $c=[Windows.Automation.AndCondition]::new(
        [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty,$name),
        [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ControlTypeProperty,[Windows.Automation.ControlType]::Button))
    $item=$root.FindFirst([Windows.Automation.TreeScope]::Descendants,$c)
    if($item -and $item.Current.ProcessId -eq $player.Id -and $item.Current.IsEnabled -and !$item.Current.IsOffscreen){return $item}
}
function Open-More {
    $item=Await-Menu {Button 'More options'} 'the owned More button'
    $action=$null
    if($item.TryGetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern,[ref]$action)){
        if($action.Current.ExpandCollapseState.ToString() -ne 'Collapsed'){throw 'Expected closed More button'}
        $action.Expand()
    }else{$item.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()}
}
foreach($case in @(@('blue',$blue),@('orange',$orange))){
    $dir=[IO.Directory]::CreateDirectory((Join-Path $out $case[0])).FullName
    $title="Popup motion $Engine $($case[0]) $([guid]::NewGuid().ToString('N').Substring(0,10))"
    $trace=Join-Path $dir 'playback.log';$probe=$null;$main=[IntPtr]::Zero
    $setup=[Diagnostics.ProcessStartInfo]::new($build.shell)
    $setup.UseShellExecute=$false;$setup.WorkingDirectory=$build.cache
    foreach($v in '--backend',$Engine,'--open',$case[1],'--runtime-root',$build.cache,'--worker',$build.worker,
        '--trace',$trace,'--profile-root',(Join-Path $dir 'profile'),'--test-window-title',$title){$setup.ArgumentList.Add($v)}
    $player=[Diagnostics.Process]::Start($setup)
    $run=[ordered]@{color=$case[0];fixtureSha256=(Get-FileHash -LiteralPath $case[1]).Hash;pid=$player.Id;testTitle=$title;
                   processStartTicks=$player.StartTime.ToUniversalTime().Ticks}
    try {
        $main=Await-Menu {$player.Refresh();if($player.MainWindowHandle -ne [IntPtr]::Zero -and $player.MainWindowTitle -eq $title){$player.MainWindowHandle}} 'exact named main HWND'
        $mark=if($Engine -eq 'vlc'){'vlc'}else{'directshow'}
        $null=Await-Menu {if(Test-Path -LiteralPath $trace){Select-String -LiteralPath $trace -SimpleMatch "video-ready $mark" -Quiet}} 'video readiness'
        if($player.MainModule.FileName -ne $build.shell){throw 'Wrong player image'}
        $run.placement=[GpuiPopupMotion]::PlaceForCapture($main,$player.Id,$ExpectedDpi)
        $root=[Windows.Automation.AutomationElement]::FromHandle($main)
        $pause=Await-Menu {Button 'Pause'} 'playing fixture'
        $pause.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
        $null=Await-Menu {Button 'Play'} 'paused fixture'
        Open-More
        $pattern='^transport-popup 0 hwnd ([0-9a-f]+) owner ([0-9a-f]+)$'
        $initial=Await-Menu {
            $last=Select-String -LiteralPath $trace -Pattern $pattern|Select-Object -Last 1
            if($last -and [Convert]::ToInt64($last.Matches[0].Groups[2].Value,16) -eq $main.ToInt64()){
                $h=[IntPtr]::new([Convert]::ToInt64($last.Matches[0].Groups[1].Value,16))
                if([GpuiPopupMotion]::Owned($h,$main,$player.Id)){$h}
            }
        } 'calibration popup'
        $rect=[GpuiPopupMotion+Rect]::new()
        if(![GpuiPopupMotion]::GetPhysicalRect($initial,[ref]$rect)){throw 'No calibration bounds'}
        if(![GpuiPopupMotion]::PostMessage($main,0x100,[IntPtr]27,[IntPtr]1) -or ![GpuiPopupMotion]::PostMessage($main,0x101,[IntPtr]27,[IntPtr]1)){throw 'Could not dismiss calibration popup'}
        $null=Await-Menu {![GpuiPopupMotion]::IsWindowVisible($initial)} 'calibration dismissal'
        $run.owner=$main.ToInt64();$run.calibration=$initial.ToInt64();$run.calibrationScreen=@($rect.left,$rect.top,$rect.right,$rect.bottom)
        $measure=[Diagnostics.ProcessStartInfo]::new($sampler)
        $measure.UseShellExecute=$false;$measure.CreateNoWindow=$true;$measure.RedirectStandardError=$true
        foreach($v in $player.Id,$main.ToInt64(),$build.shell,$title,$dir,$ExpectedDpi,$rect.left,$rect.top,$rect.right,$rect.bottom){$measure.ArgumentList.Add([string]$v)}
        $probe=[Diagnostics.Process]::Start($measure)
        $null=Await-Menu {if($probe.HasExited){throw "Sampler failed before arming. $($probe.StandardError.ReadToEnd())"};Test-Path -LiteralPath (Join-Path $dir 'ready')} 'registered owner-video sample'
        $run.triggerQpc=[Diagnostics.Stopwatch]::GetTimestamp()
        Set-Content -LiteralPath (Join-Path $dir 'trigger') -Value $run.triggerQpc
        Open-More
        if(!$probe.WaitForExit(9000)){throw 'Timed out waiting for native popup samples'}
        if($probe.ExitCode){throw "Sampler exited $($probe.ExitCode). $($probe.StandardError.ReadToEnd())"}
        $native=Get-Content -LiteralPath (Join-Path $dir 'native.json') -Raw|ConvertFrom-Json
        if($native.pid -ne $player.Id -or $native.owner -ne $main.ToInt64() -or
            ![GpuiPopupMotion]::Owned([IntPtr]::new([long]$native.popup),$main,$player.Id)){throw 'Final popup identity changed'}
        $run.popup=$native.popup
        $run.nativeDpi=$native.dpi
        $run.highContrast=$native.highContrast
        $run.animationEnabled=$native.animationEnabled
        $run.fileHashes=[ordered]@{}
        foreach($file in (Get-ChildItem -LiteralPath $dir -File | Where-Object {$_.Name -match '^frame-[0-9]+[.]png$|^(native[.]json|frames[.]csv|ready|trigger)$'})){
            $run.fileHashes[$file.Name]=(Get-FileHash -LiteralPath $file.FullName).Hash
        }
        if($native.dpi -ne $ExpectedDpi -or ($RequireHighContrast -and !$native.highContrast) -or ($RequireReducedMotion -and $native.animationEnabled)){
            throw 'Actual host DPI, contrast or motion differs from the requested check'
        }
    }catch{$run.error=$_.ToString();throw}
    finally{
        if($probe){if(!$probe.HasExited){$probe.Kill();$probe.WaitForExit()};$probe.Dispose()}
        if(!$player.HasExited -and $main -ne [IntPtr]::Zero){
            $run.popupOpenAtClose=[bool]($run.popup -and [GpuiPopupMotion]::Owned([IntPtr]::new([long]$run.popup),$main,$player.Id))
            $run.closeTarget=$main.ToInt64();$run.closeRequestQpc=[Diagnostics.Stopwatch]::GetTimestamp()
            $run.closePathMatched=$player.MainModule.FileName -eq $build.shell
            $run.closePosted=$run.closePathMatched -and [GpuiPopupMotion]::CloseOwner($main,$player.Id,$title)
        }
        if(!$player.WaitForExit(12000)){
            $run.forcedClose=$true
            if(!$player.HasExited){$player.Kill($true);$player.WaitForExit()}
        }
        $run.closeReturnQpc=[Diagnostics.Stopwatch]::GetTimestamp()
        $run.exit=$player.ExitCode;$player.Dispose()
        $run.traceSha256=if(Test-Path -LiteralPath $trace){(Get-FileHash -LiteralPath $trace).Hash}
        $proof.cases+=@($run);$proof|ConvertTo-Json -Depth 6|Set-Content -LiteralPath (Join-Path $out 'result.json') -Encoding utf8
    }
}
if(@($proof.cases|Where-Object {$_.error -or $_.forcedClose -or $_.exit -ne 0 -or !$_.closePosted}).Count){throw 'The verified test player did not close naturally.'}
& python -B $scorer $out
if($LASTEXITCODE){throw 'The registered composed-popup optical check did not pass.'}

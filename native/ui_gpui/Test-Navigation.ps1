#Requires -Version 7
# Runs against the shell in the build receipt. The isolated profile uses the default Zest accent.
# Reuse a compatible helper with -ProbeReceipt, or build it with LLVM-MinGW and C++/WinRT.
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet('Wide','Rail','Drawer')][string[]]$Mode=@('Wide','Rail','Drawer'),
    [string]$ProbeReceipt,
    [string]$Compiler='clang++.exe',
    [string]$WinRTProjection=(Join-Path $PSScriptRoot '../../tools/ui-framework-probe/projection-os'),
    [switch]$CheckOnly
)
$ErrorActionPreference='Stop'
$build=Get-Content -Raw -LiteralPath $BuildReceipt|ConvertFrom-Json
$shell=(Resolve-Path -LiteralPath $build.shell).Path
function Confirm-Hash([string]$Path,[string]$Hash){
    if($Hash -notmatch '^[a-fA-F0-9]{64}$' -or (Get-FileHash -LiteralPath $Path).Hash -ne $Hash){throw "Hash mismatch for $Path"}
}
Confirm-Hash $shell $build.shellSha256
Confirm-Hash $build.worker $build.workerSha256
Confirm-Hash (Join-Path (Split-Path $shell) 'MediaPlayer.PlaybackBridge.dll') $build.bridgeSha256
if(Test-Path -LiteralPath $OutputDirectory){throw 'Choose a fresh output directory.'}
$out=[IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputDirectory)).FullName
$source=Join-Path $PSScriptRoot 'tests/NavigationProbe.cpp'
$scorer=Join-Path $PSScriptRoot 'tests/Score-Navigation.py'
$scorerHash=(Get-FileHash -LiteralPath $scorer).Hash
if(!$ProbeReceipt){
    $headers=(Resolve-Path -LiteralPath $WinRTProjection).Path
    if(!(Test-Path -LiteralPath (Join-Path $headers 'winrt/Windows.Graphics.Capture.h'))){throw 'Provide the C++/WinRT include directory with -WinRTProjection.'}
    $cc=(Get-Command -CommandType Application $Compiler).Source
    $probe=Join-Path $out 'NavigationProbe.exe'
    $sourceHash=(Get-FileHash -LiteralPath $source).Hash
    $flags=@('-std=c++20','-O2','-static','-municode','-fms-extensions','-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-Wl,--no-insert-timestamp')
    & $cc @flags -I $headers $source -ld3d11 -ldxgi -ldwmapi -lole32 -loleaut32 -lruntimeobject -luuid -luser32 -o $probe
    if($LASTEXITCODE){throw "Navigation probe failed to build, exit $LASTEXITCODE."}
    $ProbeReceipt=Join-Path $out 'navigation-probe.json'
    [ordered]@{image='NavigationProbe.exe';exe=(Get-FileHash -LiteralPath $probe).Hash;source=$sourceHash;compiler=(Get-FileHash -LiteralPath $cc).Hash} |
        ConvertTo-Json | Set-Content -LiteralPath $ProbeReceipt
}
$receiptPath=(Resolve-Path -LiteralPath $ProbeReceipt).Path
$binding=Get-Content -Raw -LiteralPath $receiptPath|ConvertFrom-Json
$probe=(Resolve-Path -LiteralPath (Join-Path (Split-Path $receiptPath) $binding.image)).Path
Confirm-Hash $source $binding.source
Confirm-Hash $probe $binding.exe
if($CheckOnly){Write-Host "Verified navigation probe $($binding.exe) and shell $($build.shellSha256).";return}
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class NavClient {
    [StructLayout(LayoutKind.Sequential)] struct P{public int x,y;}
    [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr h,ref P p);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr ctx);
    [DllImport("user32.dll")] static extern bool SystemParametersInfoW(uint f,uint n,out int v,uint a);
    public static bool Animations(){if(!SystemParametersInfoW(0x1042,0,out int v,0))throw new InvalidOperationException("Animation preference unavailable.");return v!=0;}
    public static int[] Origin(IntPtr h){var old=SetThreadDpiAwarenessContext((IntPtr)(-4));try{P o=new P();if(!ClientToScreen(h,ref o))throw new InvalidOperationException("Client origin unavailable.");return new[]{o.x,o.y};}finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}}
}
'@
function Start-Program($Exe,$ArgsList){
    $p=[Diagnostics.ProcessStartInfo]::new($Exe);$p.UseShellExecute=$false;$p.WorkingDirectory=$build.cache
    $p.CreateNoWindow=$true
    foreach($a in $ArgsList){$p.ArgumentList.Add([string]$a)}
    [Diagnostics.Process]::Start($p)
}
function Wait-Nav([scriptblock]$Read,$Label){
    $until=[DateTime]::UtcNow.AddSeconds(8)
    do{if($player.HasExited){throw 'Test player exited.'};$v=& $Read;if($v){return $v};Start-Sleep -Milliseconds 25}while([DateTime]::UtcNow -lt $until)
    throw "Timed out waiting for $Label."
}
function Control($Name){
    $root=[Windows.Automation.AutomationElement]::FromHandle($hwnd)
    $cond=[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty,$Name)
    foreach($el in $root.FindAll([Windows.Automation.TreeScope]::Descendants,$cond)){
        try{if($el.Current.ProcessId -eq $player.Id -and !$el.Current.IsOffscreen -and $el.Current.IsEnabled -and
            $el.Current.ControlType -eq [Windows.Automation.ControlType]::Button){return $el}}catch [Windows.Automation.ElementNotAvailableException]{}
    }
}
function Action($Element){
    $a=$null
    if($Element.TryGetCurrentPattern([Windows.Automation.InvokePattern]::Pattern,[ref]$a)){$a.Invoke()}
    elseif($Element.TryGetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern,[ref]$a)){$a.Select()}
    else{throw 'Owned control has no navigation action.'}
}
function Open-Drawer([switch]$Record){
    # A page Invoke returns before GPUI replaces the expanded drawer in the UIA tree.
    # Open only the collapsed header toggle after the old navigation rows disappear.
    $state=@{sent=$false;last='';errors=[Collections.Generic.List[string]]::new()}
    $proof.drawerOpens.Add($state)
    $null=Wait-Nav {
        try {
            $toggle=Control 'Navigation';$pattern=$null
            if(!$toggle -or !$toggle.TryGetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern,[ref]$pattern)){return}
            $state.last=$pattern.Current.ExpandCollapseState.ToString()
            if($state.sent){return ($state.last -eq 'Expanded' -and (Control 'Home') -and (Control 'Video library'))}
            if($state.last -ne 'Collapsed' -or (Control 'Home')){return}
            $before=[Diagnostics.Stopwatch]::GetTimestamp();$pattern.Expand()
            $after=[Diagnostics.Stopwatch]::GetTimestamp();$state.sent=$true
            if($Record){$proof.events.Add(@{target='Navigation';before=$before;after=$after})}
        } catch {
            $failure=$_.Exception.GetBaseException()
            if($failure -isnot [Windows.Automation.ElementNotAvailableException] -and $failure -isnot [InvalidOperationException]){throw}
            $state.errors.Add(('0x{0:X8} {1}' -f $failure.HResult,$failure.Message))
            if($state.errors.Count -ge 3){throw}
        }
    } 'a collapsed Navigation control and the subsequent expanded drawer rows'
}
function Click-Nav($Name){
    $e=Wait-Nav {Control $Name} $Name
    $start=[Diagnostics.Stopwatch]::GetTimestamp();Action $e
    $proof.events.Add(@{target=$Name;before=$start;after=[Diagnostics.Stopwatch]::GetTimestamp()})
}
foreach($kind in $Mode){
    $dir=[IO.Directory]::CreateDirectory((Join-Path $out $kind)).FullName
    $title="Navigation $kind $($build.shellSha256.Substring(0,8))";$profile=Join-Path $dir 'profile'
    $proof=[ordered]@{shell=$build.shellSha256;worker=$build.workerSha256;bridge=$build.bridgeSha256;probe=$binding.exe;probeSource=$binding.source;scorer=$scorerHash;
        mode=$kind;animations=[NavClient]::Animations();frequency=[Diagnostics.Stopwatch]::Frequency;events=[Collections.Generic.List[object]]::new();drawerOpens=[Collections.Generic.List[object]]::new();error=$null}
    $reader=$null;$player=Start-Program $shell @('--profile-root',$profile,'--test-window-title',$title)
    try{
        $hwnd=Wait-Nav {$player.Refresh();if($player.MainWindowTitle -ceq $title){$player.MainWindowHandle}} 'owned title'
        if($player.MainModule.FileName -ne $shell){throw 'Live player path changed.'}
        $proof.pid=$player.Id;$proof.hwnd=$hwnd.ToInt64();$proof.dpi=[NavClient]::GetDpiForWindow($hwnd);$s=$proof.dpi/96.
        $w=@{Wide=1230;Rail=760;Drawer=460}[$kind]
        & $probe resize $player.Id $hwnd.ToInt64() $shell $title ([int]($w*$s)) ([int](620*$s))|Out-Null
        if($LASTEXITCODE){throw 'Cannot resize the verified HWND.'}
        if($kind -eq 'Drawer'){Open-Drawer}
        $origin=[NavClient]::Origin($hwnd);$proof.rows=[ordered]@{}
        foreach($name in 'Home','Music library','Video library'){
            $e=Wait-Nav {Control $name} $name;$b=$e.Current.BoundingRectangle
            if($b.IsEmpty -or ![double]::IsFinite($b.X+$b.Y+$b.Height) -or $b.Height -lt 10){throw "Invalid row bounds for $name."}
            $proof.rows[$name]=@(($b.X-$origin[0]),($b.Y-$origin[1]),$b.Width,$b.Height)
        }
        $homeRow=$proof.rows['Home'];$last=$proof.rows['Video library']
        $x=[int][Math]::Floor($homeRow[0]+.5*$s);$y=[int][Math]::Floor($homeRow[1]);$length=[int][Math]::Ceiling($last[1]+$last[3]-$y)
        $reader=Start-Program $probe @($player.Id,$hwnd.ToInt64(),$shell,$title,$dir,$x,$y,$length)
        $null=Wait-Nav {if($reader.HasExited){throw "WGC setup exited $($reader.ExitCode)."};Test-Path "$dir/armed"} 'first WGC frame'
        Start-Sleep -Milliseconds 120
        if($kind -eq 'Drawer'){
            foreach($dest in 'Music library','Video library','Home'){
                Click-Nav $dest;Open-Drawer -Record;Start-Sleep -Milliseconds 700
            }
        }else{
            Click-Nav 'Music library';Start-Sleep -Milliseconds 700
            Click-Nav 'Video library';Start-Sleep -Milliseconds 700
            Click-Nav 'Home';Start-Sleep -Milliseconds 95
            Click-Nav 'Video library';Start-Sleep -Milliseconds 700
            Click-Nav 'Home';Start-Sleep -Milliseconds 750
        }
    }catch{$proof.error=$_.Exception.Message}
    finally{
        [IO.File]::WriteAllText("$dir/stop",'')
        if($reader){if(!$reader.WaitForExit(5000)){$reader.Kill();$reader.WaitForExit();$proof.error+=' WGC did not stop.'};$proof.captureExit=$reader.ExitCode;$reader.Dispose()}
        if(!$player.HasExited){$null=$player.CloseMainWindow();if(!$player.WaitForExit(7000)){$player.Kill();$player.WaitForExit();$proof.error+=' Player did not close.'}}
        $proof.exit=$player.ExitCode;$player.Dispose()
        $proof|ConvertTo-Json -Depth 6|Set-Content -LiteralPath "$dir/result.json"
    }
    if($proof.error -or $proof.exit -ne 0 -or $proof.captureExit -ne 0){throw "$kind $($proof.error) (exit $($proof.exit), capture $($proof.captureExit))"}
    Confirm-Hash $scorer $scorerHash
    & python -B $scorer $dir --shell-sha256 $build.shellSha256|Out-Host
    if($LASTEXITCODE){throw "$kind navigation optics did not pass."}
}

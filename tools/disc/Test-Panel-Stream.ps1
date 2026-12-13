[CmdletBinding()]
param([string]$Receipt,[string]$Out,[string]$Source,[string]$Backend='vlc',[ValidateSet('Disc','Panel','Files','Alert','Vsr','DiscPicker','Network','Fallback','Stream')][string]$Mode='Panel',[string]$Second)
$ErrorActionPreference='Stop'
. "$PSScriptRoot/Owned-Window.ps1"
Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class OwnedPicker {
    delegate bool Visit(IntPtr window, IntPtr p);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent,Visit visitor,IntPtr p);
    [DllImport("user32.dll")] static extern int GetDlgCtrlID(IntPtr window);
    [DllImport("user32.dll")] static extern IntPtr GetParent(IntPtr window);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window,out uint pid);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr window,StringBuilder text,int len);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr window,uint message,IntPtr a,string b,uint flags,uint timeout,out IntPtr result);
    [DllImport("user32.dll")] static extern bool PostMessageW(IntPtr window,uint message,IntPtr a,IntPtr b);
    public static bool TypeAddress(IntPtr h,uint owner,int port){
        if(port <= 0 || port>65535)return false;
        foreach(var ch in "http://127.0.0.1:"+port+"/sample.mp4"){
            if(!Matches(h,owner) || !PostMessageW(h,258,(IntPtr)ch,(IntPtr)1))return false;
        }
        return true;
    }
    static string Class(IntPtr h) {var t=new StringBuilder(80); GetClassName(h,t,80);return t.ToString();}
    static bool Matches(IntPtr h,uint owner) {return GetWindowThreadProcessId(h,out uint pid)!=0 && pid==owner;}
    public static string Set(IntPtr dialog,uint pid,string value) {
        if(!Matches(dialog,pid) || Class(dialog)!="#32770")return "bad owner";
        var report=new StringBuilder();
        IntPtr field=IntPtr.Zero, button=IntPtr.Zero;
        EnumChildWindows(dialog,delegate(IntPtr h,IntPtr p) {
            if(!Matches(h,pid))return true;
            string name=Class(h); int id=GetDlgCtrlID(h);
            if(name=="Button" && id==1)button=h;
            if(name=="Edit") {
                var parent=GetParent(h);var combo=GetParent(parent);
                report.Append(" Edit/"+id+" "+Class(parent)+"/"+GetDlgCtrlID(parent)+" "+Class(combo)+"/"+GetDlgCtrlID(combo));
                if(Class(parent)=="ComboBox" && (GetDlgCtrlID(parent)==1148 || GetDlgCtrlID(combo)==1148))field=h;
                if(id==1152 && parent==dialog)field=h;
            }
            return true;
        },IntPtr.Zero);
        if(field==IntPtr.Zero || button==IntPtr.Zero)return "missing "+report+" submit="+button;
        if(!Matches(field,pid) || SendMessageTimeout(field,0x0c,IntPtr.Zero,value,2,1800,out var ok)==IntPtr.Zero || ok==IntPtr.Zero)return "write rejected";
        if(!Matches(button,pid)||!PostMessageW(button,0xF5,IntPtr.Zero,IntPtr.Zero))return "submit failed";
        return "submitted";
    }
}
'@
Add-Type -AssemblyName System.Drawing.Common
$build=Get-Content $Receipt -Raw|ConvertFrom-Json
$shell=$build.shell
$bin=Split-Path $shell
if((Get-FileHash $shell).Hash -ne $build.shellSha256 -or (Get-FileHash "$bin/MediaPlayer.PlaybackBridge.dll").Hash -ne $build.bridgeSha256 -or (Get-FileHash $build.worker).Hash -ne $build.workerSha256){throw 'Release hash mismatch'}
$folder=(New-Item -ItemType Directory -Path $Out).FullName
$trace="$folder/trace.txt"
$proof=[ordered]@{mode=$Mode;pin=$Backend;shell=$build.shellSha256;bridge=$build.bridgeSha256;worker=$build.workerSha256;start=(Get-Date).ToUniversalTime().ToString("o");checks=[Collections.Generic.List[string]]::new();error=$null}
$run=[Diagnostics.ProcessStartInfo]::new($shell)
$run.WorkingDirectory=$build.cache
$run.UseShellExecute=$false
foreach($arg in @('--backend',$Backend,'--trace',$trace,'--profile-root',"$folder/profile")){$run.ArgumentList.Add($arg)}
if($Mode -eq 'Disc'){$run.ArgumentList.Add('--bluray')}else{$run.ArgumentList.Add('--open')}
$run.ArgumentList.Add($Source)
if($Mode -eq 'Fallback'){$run.ArgumentList.Add('--test-popup-failure')}
$button=[System.Windows.Automation.ControlType]::Button
$menuitem=[System.Windows.Automation.ControlType]::MenuItem
function Save-Client([string]$Name,$Rect){
    if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){return $false}
    $b=if($Rect){$Rect}else{$root.Current.BoundingRectangle}
    $bmp=[Drawing.Bitmap]::new([int]$b.Width,[int]$b.Height)
    try{
        $gr=[Drawing.Graphics]::FromImage($bmp)
        try{$gr.CopyFromScreen([int]$b.Left,[int]$b.Top,0,0,$bmp.Size)}finally{$gr.Dispose()}
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){return $false}
        $bmp.Save("$folder/$Name.png",[Drawing.Imaging.ImageFormat]::Png)
    }finally{$bmp.Dispose()}
    return $true
}
function Tap([string]$Name,$Type=$button){
    $null=Invoke-Control $Name $Type
    $proof.checks.Add("Invoked $Name")
    Start-Sleep -Milliseconds 240
}
function Read-Names {
    @($root.FindAll([System.Windows.Automation.TreeScope]::Subtree,[System.Windows.Automation.Condition]::TrueCondition)|Where-Object {!$_.Current.IsOffscreen}|ForEach-Object {$_.Current.Name}|Where-Object {$_}|Select-Object -First 70)
}
function Choose-File([string]$Path,[string]$SecondFile){
    $wnd=Wait-For {
      $window=$root.FindFirst([System.Windows.Automation.TreeScope]::Children,[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ClassNameProperty,'#32770'))
      if($window -and $window.Current.ProcessId -eq $player.Id){$window}
    } 'owned file picker' 8000
    Start-Sleep -Milliseconds 600
    $Path=(Resolve-Path -LiteralPath $Path).Path
    $value=if($SecondFile){'"'+$Path+'" "'+(Resolve-Path -LiteralPath $SecondFile).Path+'"'}else{$Path}
    $proof.picker=[OwnedPicker]::Set([IntPtr]$wnd.Current.NativeWindowHandle,$player.Id,$value)
    if($proof.picker -ne 'submitted'){throw $proof.picker}
    Start-Sleep -Milliseconds 600
}
$player=[Diagnostics.Process]::Start($run)
try {
    $handle=Wait-For { $player.Refresh(); if($player.MainWindowHandle -ne [IntPtr]::Zero) { $player.MainWindowHandle } } 'the owned window' 14000
    if($player.MainModule.FileName -ne $shell){throw 'Unexpected owner.'}
    $proof.window='window {0} hwnd {1:x}' -f $player.Id,$handle.ToInt64()
    $root=Wait-AccessiblePlayer 'View'
    $null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
    Start-Sleep -Milliseconds 400
    if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
        $v=(Find-Control 'View' -Type $menuitem -Enabled).Current.BoundingRectangle
        $m=(Find-Control 'Minimize' -Type $button -Enabled).Current.BoundingRectangle
        if($m.Left-$v.Right -gt 20){$null=[GpuiWindowKeys]::ClickVerifiedCaption($handle,$player.Id,[int](($m.Left+$v.Right)/2),[int]($m.Top+$m.Height/2))}
        Start-Sleep -Milliseconds 160
    }
    if($Mode -eq 'Alert'){
        $close=Wait-For {Find-Control 'Dismiss error' -Enabled -Type $button} 'error mark' 12000
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
            $v=(Find-Control 'View' -Type $menuitem -Enabled).Current.BoundingRectangle
            $m=(Find-Control 'Minimize' -Type $button -Enabled).Current.BoundingRectangle
            if($m.Left-$v.Right -gt 20){$null=[GpuiWindowKeys]::ClickVerifiedCaption($handle,$player.Id,[int](($m.Left+$v.Right)/2),[int]($m.Top+$m.Height/2))}
        }
        $null=Wait-For {[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)} 'alert foreground' 3600
        Start-Sleep -Milliseconds 200
        $proof.captured=Save-Client 'mark' $close.Current.BoundingRectangle
        $null=Save-Client 'alert'
        Tap 'Dismiss error'
        $null=Wait-For {!(Find-Control 'Dismiss error')} 'dismissed alert'
        if(!$proof.captured){throw 'Window covered'}
    }elseif($Mode -eq 'Fallback'){
        $menu=[System.Windows.Automation.ControlType]::Menu
        foreach($pair in @(@('More options','Speed'),@('Languages and subtitles','Subtitles'))){
            Tap $pair[0]
            $null=Wait-For {Find-Control $pair[1] -Type $menuitem} 'in-client branch'
            Tap $pair[1] $menuitem
            $null=Wait-For {Find-Control $pair[1] -Type $menu} 'child menu'
            $null=Save-Client $pair[1]
            Send-OwnedKey 0x1B
            $null=Wait-For {!(Find-Control $pair[1] -Type $menu) -and (Find-Control $pair[0] -Type $menu)} 'child to parent'
            Send-OwnedKey 0x1B
            $null=Wait-For {!(Find-Control $pair[0] -Type $menu)} 'parent closed'
        }
        if(!(Select-String $trace -Pattern 'native attachment failed' -Quiet)){throw 'Fallback did not run'}
    }elseif($Mode -eq 'Vsr'){
        $proof.buttons=Read-Names
        $null=Save-Client 'controls'
        $vsr=Find-Control 'Enable NVIDIA RTX Video Super Resolution' -Enabled
        if($vsr){
            Tap 'Enable NVIDIA RTX Video Super Resolution'
            $null=Wait-For {Find-Control 'Disable NVIDIA RTX Video Super Resolution' -Enabled} 'renderer enabled'
            Tap 'Disable NVIDIA RTX Video Super Resolution'
            $null=Wait-For {Find-Control 'Enable NVIDIA RTX Video Super Resolution' -Enabled} 'renderer disabled'
        }else{$proof.checks.Add('RTX control hidden')}
    }elseif($Mode -ne 'Disc'){
        Tap 'Media' $menuitem
        if($Mode -eq 'DiscPicker'){
            Tap 'Open disc…' $menuitem
            Tap 'Browse…'
            Choose-File $Second
            Tap 'Play'
                }elseif($Mode -eq 'Stream'){
            Tap 'Open network stream…' $menuitem
            if(![OwnedPicker]::TypeAddress($handle,$player.Id,[int]$Second)){throw "Input target closed"}
            Start-Sleep -Milliseconds 420
            $null=Save-Client 'filled'
            Send-OwnedKey 13
            $null=Wait-For {if(Test-Path $trace){(Select-String -Path $trace -Pattern 'route decision id=2 source=Address .*engine=vlc' -Quiet) -and @(Select-String -Path $trace -Pattern '^video-ready ').Count -eq 2}} 'loopback video ready' 12000
            $proof.checks.Add('Address routes to VLC and picture is ready')
            Tap 'Media' $menuitem
            Tap 'Open multiple files…' $menuitem
            Tap 'Add files…'
            Choose-File $Source
            $null=Wait-For {Find-Control 'Remove' -Enabled} 'file picked after stream'
            Tap 'Play'
            $preferred=if($Backend -eq 'mpc-native'){'directshow'}else{'vlc'}
            $null=Wait-For {(Select-String -Path $trace -Pattern "route decision id=3 source=Local .*engine=$preferred" -Quiet) -and @(Select-String -Path $trace -Pattern '^video-ready ').Count -eq 3} 'initial engine restored' 12000
            $proof.checks.Add("Next local file restored $preferred")
        }elseif($Mode -eq 'Network'){
            Tap 'Open network stream…' $menuitem
            $null=Save-Client 'address'
            Tap 'Play'
            Start-Sleep -Milliseconds 200
            $proof.validation=Read-Names
            Tap 'Cancel'
        }else{
            Tap 'Open multiple files…' $menuitem
            $null=Wait-For {Find-Control 'Add files…' -Enabled} 'Files page'
            $proof.fileCapture=Save-Client "files"
            if($Mode -eq 'Files'){
                Tap 'Add files…'
                Choose-File $Source
                $null=Wait-For {Find-Control 'Remove' -Enabled} 'first picker selection'
                Tap 'Add files…'
                Choose-File $Second
                $null=Wait-For {Find-Control 'Move up' -Enabled} 'second picker selection'
                Tap 'Move up'
                $null=Wait-For {Find-Control 'Move down' -Enabled} 'multiple selection'
                Tap 'Move down'
                $null=Save-Client 'ordered'
                Tap 'Remove'
                $null=Wait-For {Find-Control 'Add subtitle…' -Enabled} 'single item'
                Tap 'Play'
                Start-Sleep -Milliseconds 1250
                $proof.after=Read-Names
                if(Find-Control 'Add files…'){throw 'File list did not close'}
                if(!(Select-String $trace -Pattern 'route decision id=2' -Quiet)){throw 'Missing new media decision'}
            }else{
                foreach($tab in @('Disc','DVD','Blu-ray','Audio CD','SVCD / VCD','Network','Capture device','File')){
                    Tap $tab
                    if($tab -in @('Disc','Network','Capture device')){$null=Save-Client $tab}
                }
                Tap 'Cancel'
                $null=Wait-For {!(Find-Control 'Add files…')} 'dialog closed'
                $null=Wait-For {Find-Control 'View' -Enabled} 'top menu restored'
                if(Find-Control 'Blu-ray top menu'){throw 'Unexpected Blu-ray button'}
            }
        }
    }
    if($Mode -in @('Disc','DiscPicker')){
        $null=Wait-For {if((Find-Control 'Dismiss error') -or (Find-Control 'Blu-ray top menu' -Enabled)){return $true}} 'authored menu or explicit error' 17000
        $proof.names=Read-Names
        $proof.captured=Save-Client 'disc-open'
        if(!(Find-Control 'Blu-ray top menu' -Enabled)){throw 'Disc did not report a navigable title'}
        Tap 'Blu-ray top menu'
        Start-Sleep -Seconds 30
        $null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
        Start-Sleep -Milliseconds 170
        $null=Save-Client 'disc-before'
        foreach($key in 0x28,0x26,0x25,0x27){Send-OwnedKey $key;Start-Sleep -Milliseconds 380}
        $proof.keys=Read-Names
        $null=Save-Client 'disc-nav'
        Start-Sleep -Seconds 5
        Send-OwnedKey 0x28
        Start-Sleep -Milliseconds 640
        $null=Save-Client 'disc-down'
        Send-OwnedKey 0x26
        Start-Sleep -Milliseconds 660
        $null=Save-Client 'disc-up'
        Send-OwnedKey 0x27
        Start-Sleep -Milliseconds 800
        $null=Save-Client 'disc-right'
        Send-OwnedKey 0x25
        Start-Sleep -Milliseconds 550
        Send-OwnedKey 0x0D
        Start-Sleep -Seconds 3
        $null=Save-Client 'disc-activate'
        Start-Sleep -Seconds 10
        $null=Save-Client 'disc-playing'
        Send-OwnedKey 0x50
        Start-Sleep -Seconds 2
        $null=Save-Client 'disc-popup'
        foreach($id in 0..6){
            if(!(Select-String $trace -Pattern "^navigation DiscMenu $id accepted true" -Quiet)){throw "Disc command $id missing"}
            $proof.checks.Add("Disc command $id accepted")
        }
    }
} catch {
    $proof.error="$($_.Exception.Message) $($_.ScriptStackTrace)"
    if($root -and !$player.HasExited -and $Mode -notin @('Files','DiscPicker')){$proof.visible=Read-Names;$null=Save-Client 'on-failure'}
} finally {
    if(!$player.HasExited){
        try{
            $child=$root.FindFirst([System.Windows.Automation.TreeScope]::Children,[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ClassNameProperty,'#32770'))
            if($child -and $child.Current.ProcessId -eq $player.Id){
                $child.GetCurrentPattern([System.Windows.Automation.WindowPattern]::Pattern).Close()
                Start-Sleep -Milliseconds 300
            }
        }catch{ $proof.dialogCloseError=$_.Exception.Message }
        $null=$player.CloseMainWindow()
        if(!$player.WaitForExit(8500)){ $proof.closeTimeout=$true; $player.Kill($true); $player.WaitForExit() }
    }
    $proof.exit=$player.ExitCode
    $proof.finish=(Get-Date).ToUniversalTime().ToString("o")
    $proof|ConvertTo-Json -Depth 6|Set-Content "$folder/result.json"
    $player.Dispose()
}
[pscustomobject]$proof|Select-Object mode,pin,exit,error,@{n='checks';e={$_.checks.Count}}|ConvertTo-Json
if($proof.error -or $proof.exit -or $proof.closeTimeout){exit 1}

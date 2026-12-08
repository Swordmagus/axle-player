#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$Fixture,
    [Parameter(Mandatory)][string]$BoundsTool,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet('vlc','mpc-native')][string[]]$Engine=@('vlc','mpc-native'),
    [switch]$Library,
    [switch]$Compact,
    [switch]$Menus,
    [switch]$Subtitled,
    [switch]$ComponentOnly,
    [string]$FrameTool
)
$ErrorActionPreference='Stop'
if(([int][bool]$Library+[int][bool]$Compact+[int][bool]$Menus) -gt 1){throw 'Choose only one UI workflow.'}
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class GpuiWindowKeys {
    delegate bool WindowVisitor(IntPtr hwnd, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumWindows(WindowVisitor visitor, IntPtr data);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr hwnd);
    [DllImport("user32.dll",EntryPoint="SystemParametersInfoW")] static extern bool SystemParametersInfo(uint action, uint param, out int value, uint flags);
    public static bool ClientAnimations() {
        if (!SystemParametersInfo(0x1042,0,out int enabled,0)) throw new InvalidOperationException("Cannot read client animation preference.");
        return enabled != 0;
    }
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd, StringBuilder name, int length);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr hwnd);
    public static bool IsOwnedForeground(IntPtr hwnd, uint owner) {
        return hwnd != IntPtr.Zero && GetWindowThreadProcessId(hwnd, out uint actual) != 0 &&
            actual == owner && GetForegroundWindow() == hwnd;
    }
    public static bool ActivateOwned(IntPtr hwnd, uint owner) {
        if (hwnd == IntPtr.Zero || GetWindowThreadProcessId(hwnd, out uint actual) == 0 ||
            actual != owner) throw new InvalidOperationException("Player HWND ownership changed.");
        return GetForegroundWindow() == hwnd || SetForegroundWindow(hwnd);
    }
    [DllImport("user32.dll")] static extern uint MapVirtualKey(uint code, uint type);
    [StructLayout(LayoutKind.Sequential)] struct Point { public int X, Y; }
    [DllImport("user32.dll")] static extern bool ScreenToClient(IntPtr hwnd, ref Point point);
    [DllImport("user32.dll", EntryPoint="PostMessageW")] static extern bool PostMessage(IntPtr hwnd, uint message, IntPtr key, IntPtr data);
    public static bool Press(IntPtr hwnd, uint owner, uint key) {
        GetWindowThreadProcessId(hwnd, out uint actual);
        if (actual != owner || actual == 0) return false;
        var down = 1L | ((long)MapVirtualKey(key, 0) << 16);
        return PostMessage(hwnd, 0x100, (IntPtr)key, (IntPtr)down) &&
            PostMessage(hwnd, 0x101, (IntPtr)key, (IntPtr)(down | (3L << 30)));
    }
    public static bool Hover(IntPtr hwnd, uint owner, int screenX, int screenY) {
        GetWindowThreadProcessId(hwnd, out uint actual);
        var point = new Point { X = screenX, Y = screenY };
        if (actual == 0 || actual != owner || !ScreenToClient(hwnd, ref point)) return false;
        return PostMessage(hwnd, 0x200, IntPtr.Zero, (IntPtr)((point.Y << 16) | (point.X & 65535)));
    }
    public static IntPtr FindDialog(uint owner) {
        IntPtr dialog = IntPtr.Zero;
        var name = new StringBuilder(64);
        EnumWindows((window, _) => {
            GetWindowThreadProcessId(window, out uint process);
            if (process != owner || !IsWindowVisible(window)) return true;
            name.Clear();
            if (GetClassName(window, name, name.Capacity) == 0 || name.ToString() != "#32770") return true;
            dialog = window;
            return false;
        }, IntPtr.Zero);
        return dialog;
    }
    public static bool Close(IntPtr hwnd, uint owner) {
        GetWindowThreadProcessId(hwnd, out uint process);
        return process == owner && PostMessage(hwnd, 0x10, IntPtr.Zero, IntPtr.Zero);
    }
}
'@
$build=Get-Content -LiteralPath $BuildReceipt -Raw|ConvertFrom-Json
if($ComponentOnly){
    $Engine=@('mpc-native')
    $build.shell=$build.componentPackage.shell
    $build.cache=$build.componentPackage.root
    $manifest=Get-Content -LiteralPath $build.componentPackage.manifest -Raw | ConvertFrom-Json
    if($manifest.engine -ne 'mpc-native' -or !$manifest.files.Count){throw 'Invalid MPC component manifest.'}
    foreach($file in $manifest.files){
        if((Get-FileHash -LiteralPath (Join-Path $build.cache $file.path)).Hash -ne $file.sha256){
            throw "Changed MPC component $($file.path)"
        }
    }
    if(@(Get-ChildItem -LiteralPath $build.cache -File -Recurse -Filter '*.exe').Count -ne 1){
        throw 'The standalone package must have a single executable.'
    }
}
$Fixture=(Resolve-Path -LiteralPath $Fixture).Path
$BoundsTool=(Resolve-Path -LiteralPath $BoundsTool).Path
if($FrameTool){
    if(!$Library -and !$Menus){throw 'The optional UI capture requires the library or menu workflow.'}
    $FrameTool=(Resolve-Path -LiteralPath $FrameTool).Path
}
$shell=(Resolve-Path -LiteralPath $build.shell).Path
$bridge=Join-Path (Split-Path $shell) 'MediaPlayer.PlaybackBridge.dll'
if ((Get-FileHash -LiteralPath $shell).Hash -ne $build.shellSha256 -or
    (Get-FileHash -LiteralPath $bridge).Hash -ne $build.bridgeSha256) {
    throw 'The candidate does not match its build receipt.'
}
if($Menus){
    foreach($leaf in 'controls.rs','main.rs','menu_bar.rs'){
        $inputs=@($build.inputHashes|Where-Object { $_.Path.Replace('\','/').EndsWith("/ui_gpui/src/$leaf") })
        if($inputs.Count -ne 1 -or (Get-FileHash -LiteralPath $inputs[0].Path).Hash -ne $inputs[0].Hash){
            throw "The linked menu source changed for $leaf."
        }
    }
}
if(Test-Path -LiteralPath $OutputDirectory){throw 'Choose a fresh output directory.'}
$out=[IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($OutputDirectory)).FullName

function Wait-For([scriptblock]$Read, [string]$Description, [int]$Milliseconds=5000) {
    $clock=[Diagnostics.Stopwatch]::StartNew()
    do {
        $value=& $Read
        if($null -ne $value -and $value -ne $false){return $value}
        Start-Sleep -Milliseconds 35
    } while($clock.ElapsedMilliseconds -lt $Milliseconds)
    throw "Timed out waiting for $Description."
}

function Find-Control([string]$Name, [switch]$Enabled, [System.Windows.Automation.ControlType]$Type) {
    $match=[System.Windows.Automation.PropertyCondition]::new(
        [System.Windows.Automation.AutomationElement]::NameProperty,$Name)
    foreach($item in $root.FindAll([System.Windows.Automation.TreeScope]::Descendants,$match)){
        try {
            if($item.Current.ProcessId -eq $player.Id -and !$item.Current.IsOffscreen -and
                (!$Type -or $item.Current.ControlType -eq $Type) -and
                (!$Enabled -or $item.Current.IsEnabled)){return $item}
        } catch [System.Windows.Automation.ElementNotAvailableException] {}
    }
    return $null
}

function Wait-AccessiblePlayer([string]$Control) {
    # GPUI initially exposes just a Window. Reacquire the provider until a
    # player control appears, then keep that root for the rest of the run.
    $proof.uiaAttempts=0
    Wait-For {
        $proof.uiaAttempts++
        $root=[System.Windows.Automation.AutomationElement]::FromHandle($handle)
        if($root.Current.ProcessId -ne $player.Id){throw 'Unexpected accessibility owner.'}
        if(Find-Control $Control){return $root}
    } "the player accessibility tree ($Control) on $($proof.window)"
}

function Invoke-Control([string]$Name, [System.Windows.Automation.ControlType]$Type) {
    $item=Wait-For {Find-Control $Name -Enabled -Type $Type} "enabled $Name"
    $method=$null
    if($item.TryGetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern,[ref]$method)){
        if($method.Current.ExpandCollapseState -eq 'Expanded'){$method.Collapse()}else{$method.Expand()}
    } elseif($item.TryGetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern,[ref]$method)){
        $method.Select()
    } elseif($item.TryGetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern,[ref]$method)){
        $method.Toggle()
    } else {
        $item.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
    }
    return $item
}

function Assert-MenuBar {
    $button=[System.Windows.Automation.ControlType]::Button
    $menuItem=[System.Windows.Automation.ControlType]::MenuItem
    $bar=Wait-For { Find-Control 'Playback menu bar' -Type ([System.Windows.Automation.ControlType]::MenuBar) } 'the default playback menu bar'
    $condition=[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty,$menuItem)
    $items=$bar.FindAll([System.Windows.Automation.TreeScope]::Descendants,$condition)
    $names=@('Media','Playback','Audio','Video','Subtitle','View')
    if($items.Count -ne $names.Count){throw "The playback menu bar exposes $($items.Count) items."}
    $back=(Find-Control 'Back' -Type $button).Current.BoundingRectangle
    $scale=[GpuiWindowKeys]::GetDpiForWindow($handle)/96.0
    $frame=$root.Current.BoundingRectangle
    $lefts=@(176,230,298,350,403,466); $widths=@(54,68,52,53,63,44)
    $last=$bar.Current.BoundingRectangle.Left
    for($i=0;$i -lt $items.Count;$i++){
        $c=$items[$i].Current
        $r=$c.BoundingRectangle
        if($c.Name -ne $names[$i] -or !$c.IsEnabled -or $r.Left -lt $last-1 -or
            [Math]::Abs(($r.Left-$frame.Left)/$scale-$lefts[$i]) -gt 1.5 -or
            [Math]::Abs($r.Width/$scale-$widths[$i]) -gt 1.5 -or
            [Math]::Abs(($r.Top+$r.Height/2)-($back.Top+$back.Height/2)) -gt $scale -or
            $r.Bottom -gt $frame.Top+33*$scale -or !$bar.Current.BoundingRectangle.Contains($r)){
            throw "Invalid heading or bounds at menu index $i."
        }
        $last=$r.Right
    }
    $proof.checks.Add('Six accessible menus share the 32-DIP row with Back at the source positions')
}

function Read-Position {
    return (Find-Control 'Playback position').GetCurrentPattern(
        [System.Windows.Automation.RangeValuePattern]::Pattern).Current.Value
}

function Set-Client([int]$Width,[int]$Height) {
    & $BoundsTool resize $player.Id $handle.ToInt64() $Width $Height | Out-Null
    if($LASTEXITCODE){throw "Owned window resize failed for $Width x $Height with exit code $LASTEXITCODE."}
    Start-Sleep -Milliseconds 120
}

function Send-OwnedKey([uint32]$Code) {
    if(![GpuiWindowKeys]::Press($handle,$player.Id,$Code)){throw 'Could not send a key to the owned player.'}
}

function Test-Menus {
    $button=[System.Windows.Automation.ControlType]::Button
    $menuItem=[System.Windows.Automation.ControlType]::MenuItem
    $scale=[GpuiWindowKeys]::GetDpiForWindow($handle)/96.0
    $traceId=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
    $null=Wait-For { Select-String -LiteralPath $trace -SimpleMatch "video-ready $traceId" -Quiet } 'video readiness' 19000
    Send-OwnedKey 0x24
    $root=Wait-AccessiblePlayer 'More options'
    Set-Client ([int](920*$scale)) ([int](560*$scale))
    $windowBounds=$root.Current.BoundingRectangle
    if(![GpuiWindowKeys]::Hover($handle,$player.Id,[int]($windowBounds.X+$windowBounds.Width/2),[int]($windowBounds.Y+$windowBounds.Height/2))){throw 'Owned picture hover failed.'}
    $null=Wait-For { !(Find-Control 'Playback position') } 'the playing transport to finish hiding' 14000
    Assert-MenuBar
    $proof.checks.Add('Wide playback menu stays visible when the transport is fully hidden')
    Send-OwnedKey 0x24
    $null=Invoke-Control 'Pause' $button
    $null=Wait-For {Find-Control 'Play' -Enabled -Type $button} 'paused transport for clean menu frames'
    function Focused([string]$Name) {
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
            throw 'The owned player lost foreground during the keyboard focus check.'
        }
        $element=Find-Control $Name -Enabled -Type $menuItem
        $element -and $element.Current.HasKeyboardFocus
    }
    function Hover-Heading([string]$Name) {
        $r=(Find-Control $Name -Type $menuItem).Current.BoundingRectangle
        if(![GpuiWindowKeys]::Hover($handle,$player.Id,[int]($r.X+$r.Width/2),[int]($r.Y+$r.Height/2))){throw "Owned hover failed for $Name."}
    }
    # AccessKit reports keyboard focus only while its host has focus. Acquire
    # the exact HWND before F10, then query properties under its UIA root.
    $proof.menuForegroundBefore=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)
    if(!$proof.menuForegroundBefore){
        $null=[GpuiWindowKeys]::ActivateOwned($handle,$player.Id)
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
            try {$root.SetFocus()} catch [System.InvalidOperationException] {}
        }
        $null=Wait-For { [GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id) } 'owned HWND foreground for the keyboard focus check' 2000
    }
    Send-OwnedKey 0x79 # F10
    $null=Wait-For { Focused 'Media' } 'F10 focuses the first menu heading'
    $tipNames=@('M','P','A','V','S','W'); $tipWidths=@(19,15,16,16,15,20)
    $names=@('Media','Playback','Audio','Video','Subtitle','View')
    $frame=$root.Current.BoundingRectangle
    $proof.menuKeyTips=@(for($i=0;$i -lt $tipNames.Count;$i++){
        $tip=Wait-For { Find-Control "Access key $($tipNames[$i])" -Type ([System.Windows.Automation.ControlType]::ToolTip) } "key tip $($tipNames[$i])"
        $r=$tip.Current.BoundingRectangle
        $label=(Find-Control $names[$i] -Type $menuItem).Current.BoundingRectangle
        if([Math]::Abs(($r.Left+$r.Width/2)-($label.Left+$label.Width/2)) -gt 1.5*$scale -or
           [Math]::Abs(($r.Top-$frame.Top)/$scale-32) -gt 1.5 -or
           [Math]::Abs($r.Width/$scale-$tipWidths[$i]) -gt 1.5 -or [Math]::Abs($r.Height/$scale-24) -gt 1.5){
            throw "Incorrect key tip bounds for $($tipNames[$i])."
        }
        [ordered]@{letter=$tipNames[$i];clientXYWH=@([int]($r.X-$frame.X),[int]($r.Y-$frame.Y),[int]$r.Width,[int]$r.Height)}
    })
    $proof.checks.Add('Six keyboard key tips are centered below their title menus')
    Send-OwnedKey 0x25 # Left wraps
    $null=Wait-For { Focused 'View' } 'Left wraps to View'
    Mark-LibraryCapture 'view-baseline'
    Send-OwnedKey 0x27
    $null=Wait-For { Focused 'Media' } 'Right wraps to Media'
    $proof.checks.Add('F10 and left/right wrap within the menu bar')
    if($FrameTool){Start-Sleep -Milliseconds 120}
    Mark-LibraryCapture 'view-open'
    Send-OwnedKey 0x57 # W mnemonic in the active menu bar
    $null=Wait-For {Find-Control 'Tools' -Type $menuItem} 'Tools under the View menu'
    $null=Wait-For {!(Find-Control 'Access key W' -Type ([System.Windows.Automation.ControlType]::ToolTip))} 'key tips to close when View opens'
    Wait-LibraryCapture
    if($FrameTool){
        $popup=(Find-Control 'View' -Type ([System.Windows.Automation.ControlType]::Menu)).Current.BoundingRectangle
        $frame=$root.Current.BoundingRectangle
        $proof.viewPopup=@([int]($popup.Left-$frame.Left),[int]($popup.Top-$frame.Top),[int]$popup.Width,[int]$popup.Height)
        $proof.menuClient=@([int]$frame.Width,[int]$frame.Height)
        $proof.menuDpiScale=$scale
        $proof.clientAnimations=[GpuiWindowKeys]::ClientAnimations()
        Mark-LibraryCapture 'view-settled'
    }
    Hover-Heading 'Audio'
    $null=Wait-For {Find-Control 'Increase volume' -Type $menuItem} 'hover switching from View to Audio'
    Hover-Heading 'Playback'
    $null=Wait-For {Find-Control 'Go to time…' -Type $menuItem} 'hover switching from Audio to Playback'
    Send-OwnedKey 0x24 # Home selects the first enabled Playback command
    Send-OwnedKey 0x27 # Right from a leaf opens the adjacent Audio menu
    $null=Wait-For {Find-Control 'Audio track' -Type $menuItem} 'keyboard switching to Audio'
    Send-OwnedKey 0x27 # Right opens its highlighted Audio track submenu
    $null=Wait-For {Select-String -LiteralPath $trace -SimpleMatch 'menu Some(AudioTracks)' -Quiet} 'Audio track submenu'
    Send-OwnedKey 0x25
    $null=Wait-For {Find-Control 'Increase volume' -Type $menuItem} 'Left returns to Audio'
    Send-OwnedKey 0x1b
    $null=Wait-For {!(Find-Control 'Increase volume' -Type $menuItem)} 'Escape dismisses the popup'
    $proof.checks.Add('Hover switches headings and keyboard traversal enters and exits a real submenu')
    $null=Invoke-Control 'View' $menuItem
    $null=Invoke-Control 'Tools' $menuItem
    $null=Invoke-Control 'Settings' $menuItem
    $engineLabel=if($backend -eq 'vlc'){'VLC'}else{'MPC (LAV + MPC Video Renderer)'}
    $null=Wait-For {Find-Control $engineLabel -Enabled} 'the current engine on the Settings page'
    $null=Invoke-Control 'Now playing' $button
    Assert-MenuBar
    $proof.checks.Add('View > Tools opens the working Settings page and playback can be reopened')
    Set-Client ([int](390*$scale)) ([int](300*$scale))
    $null=Wait-For {Find-Control 'Menus' -Enabled -Type $button} 'collapsed headings in the minimum window'
    $null=Invoke-Control 'Menus' $button
    foreach($name in 'Media','Playback','Audio','Video','Subtitle','View'){
        $null=Wait-For {Find-Control $name -Type $menuItem} "the compact $name group"
    }
    $null=Invoke-Control 'View' $menuItem
    $null=Invoke-Control 'Tools' $menuItem
    $item=Wait-For {Find-Control 'Media properties' -Type $menuItem} 'compact Tools panel'
    if(!$root.Current.BoundingRectangle.Contains($item.Current.BoundingRectangle)){throw 'The nested Tools panel is clipped.'}
    Send-OwnedKey 0x1b
    Send-OwnedKey 0x1b
    $proof.checks.Add('The minimum-width menu exposes six groups and keeps nested commands in bounds')
}

function Mark-LibraryCapture([string]$Label) {
    if($FrameTool){
        Set-Content -LiteralPath "$folder/pulse" -Value ([DateTime]::UtcNow.Ticks)
        "$Label,$([Diagnostics.Stopwatch]::GetTimestamp())" | Add-Content -LiteralPath "$folder/capture-marks.csv"
    }
}

function Wait-LibraryCapture {
    if($FrameTool){ Start-Sleep -Milliseconds 350 }
}

function Test-Selected([string]$Name, [bool]$Selected, [System.Windows.Automation.ControlType]$Type) {
    $box=Find-Control $Name -Enabled -Type $Type
    if(!$box){return $false}
    try {
        $pattern=$null
        if($box.TryGetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern,[ref]$pattern)){
            return $pattern.Current.IsSelected -eq $Selected
        }
        if($box.TryGetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern,[ref]$pattern)){
            return ($pattern.Current.ToggleState -eq 'On') -eq $Selected
        }
        return $false
    } catch [System.Windows.Automation.ElementNotAvailableException] {
        return $false
    }
}

function Read-ProfileText([string]$Path) {
    $file=$null
    try {
        $sharing=[IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete
        $file=[IO.File]::Open($Path,[IO.FileMode]::Open,[IO.FileAccess]::Read,$sharing)
        $reader=[IO.StreamReader]::new($file)
        return $reader.ReadToEnd()
    } catch [IO.IOException] {
        return ''
    } finally {
        if($file){$file.Dispose()}
    }
}

function Test-ProfileRecord([string]$Record) {
    return ((Read-ProfileText $libraryFile) -split '\r?\n') -contains $Record
}

function Test-Compact {
    $menuItem=[System.Windows.Automation.ControlType]::MenuItem
    $button=[System.Windows.Automation.ControlType]::Button
    $proof.rectangles=[ordered]@{}
    $proof.dpi=[GpuiWindowKeys]::GetDpiForWindow($handle)
    if(!$proof.dpi){throw 'Cannot determine player DPI.'}
    $scale=$proof.dpi/96.0
    function Record-Bounds([string]$Label) {
        $r=$root.Current.BoundingRectangle
        $proof.rectangles[$Label]=@($r.X,$r.Y,$r.Width,$r.Height)
        return $r
    }
    function Wait-Size([int]$Width,[int]$Height) {
        $null=Wait-For {
            $r=$root.Current.BoundingRectangle
            [math]::Abs($r.Width-$Width*$scale) -lt 1 -and
                [math]::Abs($r.Height-$Height*$scale) -lt 1
        } "$Width x $Height logical player bounds"
    }
    function Check-Inside([string]$Name,[System.Windows.Automation.ControlType]$Type) {
        $null=Wait-For {
            $item=Find-Control $Name -Enabled -Type $Type
            if(!$item){return $false}
            $frame=$root.Current.BoundingRectangle
            $r=$item.Current.BoundingRectangle
            $proof.rectangles[$Name]=@($r.X,$r.Y,$r.Width,$r.Height)
            $r.Width -gt 0 -and $r.Height -gt 0 -and $frame.Contains($r)
        } "$Name within the owned window"
    }
    function Wait-Mini {
        Wait-Size 450 300
        $null=Wait-For {
            (Find-Control 'Play' -Enabled -Type $button) -and
                !(Find-Control 'Playback position') -and !(Find-Control 'More options') -and
                (Find-Control 'Menus' -Enabled -Type $button) -and !(Find-Control 'Playback menu bar')
        } 'paused Mini player without the full transport'
    }
    $traceId=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
    $null=Wait-For { Select-String -LiteralPath $trace -SimpleMatch "video-ready $traceId" -Quiet } 'video readiness' 19000
    Send-OwnedKey 0x24
    $root=Wait-AccessiblePlayer 'More options'
    $null=Invoke-Control 'Pause' $button
    $null=Wait-For { Find-Control 'Play' -Enabled -Type $button } 'paused video'
    Set-Client ([int](920*$scale)) ([int](560*$scale))
    Wait-Size 920 560
    $original=Record-Bounds 'original'
    Assert-MenuBar
    $null=Invoke-Control 'View' $menuItem
    $null=Invoke-Control 'Mini player' $menuItem
    Wait-Mini
    $mini=Record-Bounds 'mini'
    Check-Inside 'Exit mini player' $button
    $proof.checks.Add('View enters Mini player with paused video')

    Send-OwnedKey 0x7a
    Check-Inside 'Exit fullscreen' $button
    Check-Inside 'More options' $button
    Check-Inside 'Playback position'
    Check-Inside 'Play' $button
    $full=Record-Bounds 'fullscreen'
    if($full.Width -le $mini.Width -or $full.Height -le $mini.Height){throw 'Fullscreen did not enlarge the window.'}
    $proof.checks.Add('F11 from Mini displays the regular fullscreen seek bar and commands while paused')
    Send-OwnedKey 0x7a
    Wait-Mini
    $returned=Record-Bounds 'miniReturn'
    if(!$mini.Equals($returned)){throw 'F11 changed the Mini player size or position.'}
    Send-OwnedKey 0x1b
    Wait-Size 920 560
    Check-Inside 'View' $menuItem
    Check-Inside 'Playback position'
    Check-Inside 'Play' $button
    $restored=Record-Bounds 'restored'
    if(!$original.Equals($restored)){throw 'Leaving Mini changed the original size or position.'}
    $proof.checks.Add('F11 and Escape restore both window rectangles exactly')

    $null=Invoke-Control 'View' $menuItem
    $null=Invoke-Control 'Mini player' $menuItem
    Wait-Mini
    $null=Invoke-Control 'Exit mini player' $button
    Wait-Size 920 560
    if(!$original.Equals((Record-Bounds 'buttonReturn'))){throw 'Exit mini player changed the original rectangle.'}
    $proof.checks.Add('The visible Exit mini player control restores the original rectangle')

    Set-Client ([int][math]::Floor(390*$scale)) ([int][math]::Floor(300*$scale))
    Wait-Size 390 300
    $null=Record-Bounds 'minimum'
    Check-Inside 'Menus' $button
    Check-Inside 'More options' $button
    Check-Inside 'Playback position'
    $null=Invoke-Control 'Menus' $button
    Check-Inside 'View' $menuItem
    $null=Invoke-Control 'View' $menuItem
    Check-Inside 'Now playing' $menuItem
    $null=Invoke-Control 'Now playing' $menuItem
    $null=Wait-For { !(Find-Control 'Now playing' -Type $menuItem) } 'narrow menu dismissal'
    $proof.checks.Add('390 x 300 playback retains its transport and nested title menus')

    $null=Invoke-Control 'Back' $button
    Check-Inside 'Navigation' $button
    Check-Inside 'Open file(s)' $button
    Check-Inside 'Open options' $button
    $null=Invoke-Control 'Open options' $button
    Check-Inside 'Open file(s)…' $menuItem
    Send-OwnedKey 0x1b
    $null=Wait-For { !(Find-Control 'Open file(s)…' -Type $menuItem) } 'Home menu dismissal'
    $null=Invoke-Control 'Navigation' $button
    Check-Inside 'Home' $button
    $null=Invoke-Control 'Home' $button
    Check-Inside 'Open options' $button
    $proof.checks.Add('Minimum-size Home exposes file opening, its flyout and navigation')
}

function Test-Library {
    Set-Client 1440 980
    $root=Wait-AccessiblePlayer 'Music library'
    Mark-LibraryCapture 'music-empty'
    $null=Invoke-Control 'Music library'
    $null=Wait-For {Find-Control 'Add folder' -Enabled} 'empty Music action'
    Wait-LibraryCapture
    $proof.checks.Add('Music empty state has its Add folder action')

    $null=Invoke-Control 'Video library'
    $alpha=Wait-For {Find-Control 'Alpha' -Enabled} 'first video from the saved library'
    $zulu=Wait-For {Find-Control 'Zulu' -Enabled} 'second video from the saved library'
    if($alpha.Current.BoundingRectangle.Left -ge $zulu.Current.BoundingRectangle.Left){
        throw 'A–Z order did not put Alpha before Zulu.'
    }
    $null=Invoke-Control 'Sort by A–Z'
    $null=Invoke-Control 'Z–A'
    $null=Wait-For {Find-Control 'Sort by Z–A' -Enabled} 'descending sort chip'
    $alpha=Find-Control 'Alpha'
    $zulu=Find-Control 'Zulu'
    if($zulu.Current.BoundingRectangle.Left -ge $alpha.Current.BoundingRectangle.Left){
        throw 'Z–A order did not put Zulu before Alpha.'
    }
    $proof.checks.Add('Real scanned videos are reordered by the Sort menu')

    $null=Invoke-Control 'Video folders'
    $null=Invoke-Control 'All folders'
    $null=Invoke-Control $video
    $null=Wait-For {Find-Control ([IO.Path]::GetFileName($video)) -Enabled} 'the selected folder filter'
    $null=Wait-For {Find-Control 'Select Zulu' -Enabled} 'Zulu selection checkbox'
    if(Find-Control 'Bravo'){throw 'Folder selection leaked a video from a different folder.'}
    Mark-LibraryCapture 'video-selection'
    $null=Invoke-Control 'Select Zulu'
    $null=Wait-For { Test-Selected 'Select Zulu' $true } 'the selected Zulu checkbox'
    $null=Wait-For {Find-Control 'Select all' -Enabled} 'the selected Video toolbar'
    Wait-LibraryCapture
    $null=Invoke-Control 'Select all'
    $null=Wait-For { (Test-Selected 'Select Zulu' $true) -and (Test-Selected 'Select Alpha' $true) } 'all visible videos selected'
    $null=Invoke-Control 'Clear selection'
    $null=Wait-For {
        (Test-Selected 'Select Zulu' $false) -and (Test-Selected 'Select Alpha' $false) -and !(Find-Control 'Play next')
    } 'the cleared selection'
    $null=Invoke-Control 'Select Alpha'
    $null=Wait-For { Test-Selected 'Select Alpha' $true } 'the selected Alpha checkbox'
    $null=Invoke-Control 'Play next'
    $null=Wait-For { Test-ProfileRecord "Q`t$video\Alpha.mp4" } 'queue write'
    $null=Invoke-Control 'Select Zulu'
    $null=Wait-For { Test-Selected 'Select Zulu' $true } 'the reselected Zulu checkbox'
    $null=Invoke-Control 'Add to'
    $null=Invoke-Control 'Play queue' ([System.Windows.Automation.ControlType]::MenuItem)
    $null=Wait-For { Test-ProfileRecord "Q`t$video\Zulu.mp4" } 'additional queue write'
    $proof.checks.Add('Folder filter, selection, clear, Play next and Add to queue update the view and profile')

    $null=Invoke-Control 'Play queue'
    $null=Wait-For {Find-Control 'Alpha' -Enabled} 'queued Alpha'
    $null=Wait-For {Find-Control 'Zulu' -Enabled} 'queued Zulu'
    $null=Invoke-Control 'Save as playlist'
    $null=Wait-For {Find-Control 'Create' -Enabled} 'playlist name prompt'
    foreach($key in [char[]]'regression'){Send-OwnedKey ([uint32][char]::ToUpperInvariant($key))}
    $null=Invoke-Control 'Create'
    $null=Wait-For {Find-Control 'Play playlist' -Enabled} 'play saved playlist'
    $list=Wait-For {
        Get-ChildItem -LiteralPath "$profile/userdata/playlists" -Filter '*.m3u8' -ErrorAction SilentlyContinue |
            Where-Object {
                $text=Read-ProfileText $_.FullName
                $text -match 'Alpha\.mp4' -and $text -match 'Zulu\.mp4'
            } | Select-Object -First 1
    } 'saved playlist'
    $null=Wait-For {Find-Control 'Add files' -Enabled} 'add files to saved playlist'
    $proof.checks.Add('Save as playlist writes a playable list with both queue entries')

    $itemType=[System.Windows.Automation.ControlType]::ListItem
    $menuItem=[System.Windows.Automation.ControlType]::MenuItem
    $more="More options for $($list.BaseName)"
    $null=Wait-For {Test-Selected $list.BaseName $true $itemType} 'selected saved playlist'
    $null=Invoke-Control $more
    $null=Wait-For {Find-Control 'Play' -Type $menuItem -Enabled} 'playlist Play command'
    $null=Wait-For {Find-Control 'Add files' -Type $menuItem -Enabled} 'playlist Add files command'
    $null=Wait-For {Find-Control 'Add to play queue' -Type $menuItem -Enabled} 'playlist queue command'
    Send-OwnedKey 0x24 # Home
    Send-OwnedKey 0x28 # Down
    Send-OwnedKey 0x0d # Enter
    $expected=@("Q`t$video\Alpha.mp4","Q`t$video\Zulu.mp4") * 2
    $null=Wait-For {
        $actual=@((Read-ProfileText $libraryFile) -split '\r?\n' | Where-Object {$_ -like "Q`t*"})
        ($actual -join "`n") -ceq ($expected -join "`n")
    } 'playlist appended without removing repeated queue entries'
    $proof.checks.Add('The playlist menu appends both entries in order from the keyboard and preserves the existing queue')

    $search=Wait-For {Find-Control 'Search this page' -Enabled} 'playlist search field'
    $search.SetFocus()
    # UIA can report the application root as focused while the caret
    # receives keys. Keep that observation separate from keyboard routing.
    $timer=[Diagnostics.Stopwatch]::StartNew()
    do {
        $proof.searchFocusReported=(Find-Control 'Search this page').Current.HasKeyboardFocus
        if($proof.searchFocusReported){break}
        Start-Sleep -Milliseconds 35
    } while($timer.ElapsedMilliseconds -lt 450)
    Send-OwnedKey 0x58 # X does not occur in regression
    $null=Wait-For {Find-Control 'No matching playlists'} 'filtered playlist view'
    $search=Find-Control 'Search this page'
    $proof.searchFocusAfterKey=$search.Current.HasKeyboardFocus
    $value=$null
    if($search.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern,[ref]$value) -and
       $value.Current.Value -ne 'x'){throw 'The filter does not match the key sent to Search.'}
    foreach($label in 'Play playlist','Add to play queue','Add files'){
        if(Find-Control $label){throw "The filtered playlist still exposes $label."}
    }
    $null=Invoke-Control 'Clear search'
    $null=Wait-For {Test-Selected $list.BaseName $false $itemType} 'selection reset after the filter hid the row'
    $proof.checks.Add('Filtering a playlist clears its selection and all edit and playback actions')

    $null=Invoke-Control 'New playlist'
    $null=Wait-For {Find-Control 'Create' -Enabled} 'empty playlist name prompt'
    foreach($key in [char[]]'empty'){Send-OwnedKey ([uint32][char]::ToUpperInvariant($key))}
    $null=Invoke-Control 'Create'
    $null=Wait-For {Find-Control 'This playlist is empty. Add files to get started.'} 'empty playlist guidance'
    if((Find-Control 'Play playlist') -or (Find-Control 'Add to play queue')){
        throw 'An empty playlist offers a playback action.'
    }
    $before=(Get-FileHash -LiteralPath "$profile/userdata/playlists/empty.m3u8").Hash
    $null=Invoke-Control 'Add files'
    $dialog=Wait-For {
        $dialogWindow=[GpuiWindowKeys]::FindDialog($player.Id)
        if($dialogWindow -ne [IntPtr]::Zero){$dialogWindow}
    } 'the owned playlist file picker'
    if(![GpuiWindowKeys]::Close($dialog,$player.Id)){throw 'Could not cancel the owned file picker.'}
    $null=Wait-For { [GpuiWindowKeys]::FindDialog($player.Id) -eq [IntPtr]::Zero } 'the canceled file picker'
    if((Get-FileHash -LiteralPath "$profile/userdata/playlists/empty.m3u8").Hash -ne $before){
        throw 'Canceling the picker changed the playlist.'
    }
    $proof.checks.Add('An empty playlist offers Add files and canceling the native picker preserves its bytes')

    $null=Invoke-Control 'Settings'
    $null=Invoke-Control 'App theme'
    $radio=[System.Windows.Automation.ControlType]::RadioButton
    Mark-LibraryCapture 'settings-light'
    $null=Invoke-Control 'Light' $radio
    $null=Wait-For {
        (Test-Selected 'Light' $true $radio) -and (Read-ProfileText "$profile/userdata/theme.txt") -eq '1'
    } 'saved Light theme'
    Wait-LibraryCapture
    Mark-LibraryCapture 'settings-dark'
    $null=Invoke-Control 'Dark' $radio
    $null=Wait-For {
        (Test-Selected 'Dark' $true $radio) -and (Read-ProfileText "$profile/userdata/theme.txt") -eq '0'
    } 'saved Dark theme'
    Wait-LibraryCapture
    $null=Invoke-Control 'Use system setting' $radio
    $null=Wait-For {
        (Test-Selected 'Use system setting' $true $radio) -and (Read-ProfileText "$profile/userdata/theme.txt") -eq '2'
    } 'saved system theme'
    $null=Invoke-Control 'App theme'
    $null=Invoke-Control 'Accent color'
    $null=Invoke-Control 'System accent' $radio
    $null=Wait-For {
        (Test-Selected 'System accent' $true $radio) -and (Read-ProfileText "$profile/userdata/accent.txt") -eq '1'
    } 'saved system accent'
    $null=Invoke-Control 'Zest' $radio
    $null=Wait-For {
        (Test-Selected 'Zest' $true $radio) -and (Read-ProfileText "$profile/userdata/accent.txt") -eq '0'
    } 'saved Zest accent'
    $null=Invoke-Control 'Accent color'
    $proof.checks.Add('Light, Dark, system theme, system accent and Zest persist')

    $null=Invoke-Control 'Remember recent media'
    $null=Wait-For {Test-ProfileRecord "H`t0"} 'disabled recent history'
    if((Read-ProfileText $libraryFile) -match '(?m)^R\t'){throw 'Disabling recent history retained old entries.'}
    $null=Invoke-Control 'Remember recent media'
    $null=Wait-For {Test-ProfileRecord "H`t1"} 'restored history setting'
    $proof.checks.Add('Recent history can be cleared, disabled and reenabled')

    $null=Invoke-Control 'Add video folder'
    $dialog=Wait-For {
        $dialogWindow=[GpuiWindowKeys]::FindDialog($player.Id)
        if($dialogWindow -ne [IntPtr]::Zero){$dialogWindow}
    } 'the owned Add folder picker'
    if(![GpuiWindowKeys]::Close($dialog,$player.Id)){
        throw 'Could not cancel the owned folder picker.'
    }
    $null=Wait-For { [GpuiWindowKeys]::FindDialog($player.Id) -eq [IntPtr]::Zero } 'the canceled folder picker'
    $null=Invoke-Control 'Refresh'
    $null=Wait-For {Find-Control 'Refresh' -Enabled} 'the refreshed Settings action'
    $proof.checks.Add('Settings opens and cancels the native folder picker and refreshes folders')

    $null=Invoke-Control 'Video library locations'
    $null=Invoke-Control "Remove $secondVideo"
    $null=Wait-For { !(Test-ProfileRecord "D`t$secondVideo") } 'saved folder removal'
    $null=Invoke-Control 'Video library'
    $null=Wait-For {Find-Control 'Zulu' -Enabled} 'remaining saved folder'
    if(Find-Control 'Bravo'){throw 'Removing a library folder left its video visible.'}
    $proof.checks.Add('Removing a folder persists and refreshes the gallery')
    foreach($size in @(@(410,525),@(620,770),@(1440,980))) {
        Set-Client $size[0] $size[1]
        $null=Wait-For {Find-Control 'Sort by Z–A' -Enabled} 'the resized sort button'
        $null=Invoke-Control 'Sort by Z–A'
        $row=Wait-For {Find-Control 'A–Z' -Enabled} 'the resized sort menu'
        $window=$root.Current.BoundingRectangle
        $rect=$row.Current.BoundingRectangle
        if($rect.Left -lt $window.Left-2 -or $rect.Right -gt $window.Right+2 -or
           $rect.Top -lt $window.Top-2 -or $rect.Bottom -gt $window.Bottom+2) {
            throw "Sort menu clipped at $($size -join ' x ')."
        }
        Send-OwnedKey 0x1b
        $proof.checks.Add("Video sort menu stays in bounds at $($size -join ' x ')")
    }
}

$results=@(foreach($backend in $Engine) {
    $folder=[IO.Directory]::CreateDirectory((Join-Path $out $backend)).FullName
    $trace=Join-Path $folder 'playback.log'
    $profile=Join-Path $folder 'profile'
    $run=[Diagnostics.ProcessStartInfo]::new($shell)
    $run.WorkingDirectory=$build.cache
    $run.UseShellExecute=$false
    if($Library){
        $video=[IO.Directory]::CreateDirectory((Join-Path $folder 'Videos A')).FullName
        $secondVideo=[IO.Directory]::CreateDirectory((Join-Path $folder 'Videos B')).FullName
        $userdata=[IO.Directory]::CreateDirectory((Join-Path $profile 'userdata')).FullName
        $libraryFile=Join-Path $userdata 'library.txt'
        foreach($leaf in 'Alpha.mp4','Zulu.mp4'){Copy-Item -LiteralPath $Fixture -Destination (Join-Path $video $leaf)}
        Copy-Item -LiteralPath $Fixture -Destination (Join-Path $secondVideo 'Bravo.mp4')
        @("D`t$video","D`t$secondVideo","R`t$Fixture","H`t1")|Set-Content -LiteralPath $libraryFile -Encoding utf8
    }
    $arguments=@('--backend',$backend,'--trace',$trace,'--profile-root',$profile)
    if(!$Library){$arguments+=@('--open',$Fixture)}
    foreach($arg in $arguments){
        $run.ArgumentList.Add($arg)
    }
    $proof=[ordered]@{engine=$backend;checks=[Collections.Generic.List[string]]::new();error=$null;exit=$null}
    $player=[Diagnostics.Process]::Start($run)
    $handle=[IntPtr]::Zero
    $capture=$null
    try {
        $handle=Wait-For { $player.Refresh(); if($player.MainWindowHandle -ne [IntPtr]::Zero) { $player.MainWindowHandle } } 'the owned window' 16000
        if($player.MainModule.FileName -ne $shell){throw 'Unexpected owner.'}
        $proof.window='window {0} hwnd {1:x}' -f $player.Id,$handle.ToInt64()
        $null=Wait-For {
            if(Test-Path -LiteralPath $trace){
                Select-String -LiteralPath $trace -Pattern "^$($proof.window)$" -Quiet
            }
        } "the app's $($proof.window) record"
        if($FrameTool){
            'label,qpc'|Set-Content -LiteralPath "$folder/capture-marks.csv"
            $frame=[Diagnostics.ProcessStartInfo]::new($FrameTool)
            $frame.UseShellExecute=$false
            $frame.CreateNoWindow=$true
            foreach($arg in @($player.Id,$handle.ToInt64(),$folder,1920,1200)){$frame.ArgumentList.Add([string]$arg)}
            $capture=[Diagnostics.Process]::Start($frame)
            $null=Wait-For {Test-Path -LiteralPath "$folder/wgc-frames/frames.csv"} 'capture initialization'
        }
        if($Menus){Test-Menus}
        elseif($Compact){Test-Compact}
        elseif($Library){Test-Library}
        else {
        $traceId=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
        $null=Wait-For { if(Test-Path -LiteralPath $trace){ Select-String -LiteralPath $trace -SimpleMatch "video-ready $traceId" -Quiet } } 'the real video surface' 19000
        # Playback can reach the idle timeout during graph startup. Reveal
        # the controls without changing playback or moving the pointer.
        Send-OwnedKey 0x24
        $root=Wait-AccessiblePlayer 'More options'
        $null=Invoke-Control 'Pause'
        $null=Wait-For { Find-Control 'Play' -Enabled } 'paused transport'
        $proof.checks.Add('Pause reflects the backend state')
        Assert-MenuBar

        $null=Invoke-Control 'Languages and subtitles'
        $null=Wait-For { Find-Control 'Choose subtitle file' -Enabled } 'the subtitle file choice'
        $null=Wait-For { Find-Control 'Subtitles' } 'the subtitle section'
        $null=Wait-For { Find-Control 'Audio' -Type ([System.Windows.Automation.ControlType]::Text) } 'the audio section'
        if($backend -eq 'mpc-native'){
            $null=Invoke-Control 'Subtitle styles (MPC text)'
            $null=Invoke-Control 'Yellow on black'
            $styleFile=Join-Path $profile 'userdata/caption-style.txt'
            $null=Wait-For { (Read-ProfileText $styleFile) -eq 'yellow' } 'the saved style'
            $null=Invoke-Control 'Languages and subtitles'
            $null=Invoke-Control 'Subtitle styles (MPC text)'
            $null=Wait-For { Test-Selected 'Yellow on black' $true } 'the selected style'
            $null=Invoke-Control 'Default'
            $null=Wait-For { (Read-ProfileText $styleFile) -eq 'default' } 'the restored style'
            $proof.checks.Add('Native MPC text styles save, expose the checked choice and reset')
            $null=Invoke-Control 'Languages and subtitles'
        }
        $null=Invoke-Control 'Choose subtitle file'
        $dialog=Wait-For {
            $picker=[GpuiWindowKeys]::FindDialog($player.Id)
            if($picker -ne [IntPtr]::Zero){$picker}
        } 'the owned subtitle picker'
        if(![GpuiWindowKeys]::Close($dialog,$player.Id)){throw 'Could not cancel the subtitle picker.'}
        $null=Wait-For { [GpuiWindowKeys]::FindDialog($player.Id) -eq [IntPtr]::Zero } 'the dismissed subtitle picker'
        $proof.checks.Add('Grouped language menu opens and cancels the subtitle picker while paused')
        if($Subtitled){
            # Use a generated fixture with one embedded text track. Read its
            # engine-specific name, switch away, and restore the original.
            $radio=[System.Windows.Automation.ControlType]::RadioButton
            $null=Invoke-Control 'Subtitle'
            $null=Invoke-Control 'Subtitle track'
            $null=Wait-For {Find-Control 'Off' -Type $radio} 'subtitle off choice'
            $tracks=$root.FindAll([System.Windows.Automation.TreeScope]::Descendants,
                [System.Windows.Automation.PropertyCondition]::new(
                    [System.Windows.Automation.AutomationElement]::ControlTypeProperty,$radio))
            $names=@($tracks | Where-Object { $_.Current.ProcessId -eq $player.Id -and
                $_.Current.Name -ne 'Off' } | ForEach-Object {$_.Current.Name})
            if($names.Count -ne 1){throw 'Expected exactly one embedded subtitle choice.'}
            $choices=if(Test-Selected 'Off' $true $radio){@($names[0],'Off')}else{@('Off',$names[0])}
            foreach($name in $choices){
                $null=Invoke-Control $name -Type $radio
                $null=Wait-For { !(Find-Control 'Off' -Type $radio) } 'dismissal after a change of track'
                # Enumerate fresh choices after the asynchronous worker replies.
                $confirmed=$false
                for($attempt=0;$attempt -lt 12;$attempt++){
                    Start-Sleep -Milliseconds 125
                    $null=Invoke-Control 'Languages and subtitles'
                    $null=Wait-For {Find-Control 'Off' -Type $radio} 'refreshed track menu'
                    if(Test-Selected $name $true $radio){$confirmed=$true;break}
                    $null=Invoke-Control 'Languages and subtitles'
                    $null=Wait-For { !(Find-Control 'Off' -Type $radio) } 'dismissal before retry'
                }
                if(!$confirmed){throw "The backend did not confirm the requested subtitle $name."}
            }
            $null=Invoke-Control 'Languages and subtitles'
            $proof.checks.Add('Embedded track and Off both confirmed by a fresh engine track list')
        }

        foreach($menu in @(
            @('Media','Open file(s)…'),
            @('Playback','Go to time…'),
            @('Audio','Increase volume'),
            @('Video','Video track'),
            @('Subtitle','Subtitle track'),
            @('View','Always on top')
        )){
            $title,$item=$menu
            $null=Invoke-Control $title
            $null=Wait-For { Find-Control $item -Enabled -Type ([System.Windows.Automation.ControlType]::MenuItem) } "the $title menu"
            Send-OwnedKey 0x1b
            $null=Wait-For { !(Find-Control $item -Type ([System.Windows.Automation.ControlType]::MenuItem)) } "the dismissed $title menu"
            $proof.checks.Add("$title opens with usable rows and closes with Escape")
        }

        $menuItem=[System.Windows.Automation.ControlType]::MenuItem
        $null=Invoke-Control 'View'
        $null=Invoke-Control 'Now playing' -Type $menuItem
        $null=Wait-For { !(Find-Control 'Now playing' -Type $menuItem) } 'View menu dismissal'
        if((Find-Control 'Now playing' -Type ([System.Windows.Automation.ControlType]::Button)) -or
            !(Find-Control 'Back' -Enabled)){throw 'View > Now playing navigated back to the library.'}
        $proof.checks.Add('View > Now playing keeps the active playback surface')
        if($backend -eq 'vlc'){
            $null=Invoke-Control 'Audio'
            $null=Invoke-Control 'Synchronization…'
            $null=Invoke-Control 'Enter delay…'
            $null=Invoke-Control 'Set delay'
            $null=Wait-For { Find-Control 'Enter a whole number from −2147483648 to 2147483647.' } 'empty delay validation'
            $null=Invoke-Control 'Cancel'
            $null=Wait-For { !(Find-Control 'Set delay') } 'dismissal without sending a delay'
            $proof.checks.Add('Audio synchronization opens the custom editor and rejects an empty request')
        }

        $start=Read-Position
        $null=Invoke-Control 'Skip forward 30 seconds'
        $null=Wait-For { (Read-Position) -gt $start+28 } 'forward skip position'
        $forward=Read-Position
        $null=Invoke-Control 'Skip back 10 seconds'
        $null=Wait-For { [Math]::Abs((Read-Position)-($forward-10)) -lt 1.1 } 'backward skip position'
        $proof.checks.Add('Forward 30 and back 10 update the paused position')

        $null=Invoke-Control 'Playback'
        $speed=Invoke-Control 'Speed'
        $rate=Wait-For { Find-Control '1.5×' -Enabled } 'the speed submenu'
        $anchor=$speed.Current.BoundingRectangle
        $option=$rate.Current.BoundingRectangle
        if($option.Left -lt $anchor.Right-3 -and $option.Right -gt $anchor.Left+3){
            throw 'The wide speed submenu overlaps its parent row.'
        }
        $null=Invoke-Control '1.5×'
        $null=Wait-For {Select-String -LiteralPath $trace -SimpleMatch 'command Rate 1.5 accepted true' -Quiet} 'rate submission'
        $proof.checks.Add('Speed submenu opens beside its parent and submits the option')

        $null=Invoke-Control 'Playback'
        $null=Wait-For { Find-Control 'Speed' -Enabled } 'the open Playback menu'
        Send-OwnedKey 0x24
        Send-OwnedKey 0x0d
        $null=Wait-For { Find-Control 'Pause' -Enabled } 'play from the keyboard menu'
        if(Find-Control 'Speed'){throw 'The keyboard command left its menu open.'}
        $null=Invoke-Control 'Pause'
        $null=Wait-For { Find-Control 'Play' -Enabled } 'paused transport after the keyboard command'
        $proof.checks.Add('Home and Enter select the active command in the open menu')

        $null=Invoke-Control 'Audio'
        $null=Invoke-Control 'Mute'
        $null=Wait-For {Select-String -LiteralPath $trace -SimpleMatch 'command Mute 1 accepted true' -Quiet} 'mute submission'
        $null=Invoke-Control 'Audio'
        $null=Invoke-Control 'Unmute'
        $null=Wait-For {Select-String -LiteralPath $trace -SimpleMatch 'command Mute 0 accepted true' -Quiet} 'unmute submission'
        $proof.checks.Add('Audio options change and restore mute')

        if($backend -eq 'vlc') {
            $null=Invoke-Control 'Audio'
            $null=Invoke-Control 'Equalizer'
            $null=Invoke-Control 'Enable equalizer'
            $null=Invoke-Control 'Apply'
            $null=Wait-For { (-not (Find-Control 'Apply')) } 'equalizer acknowledgement'
            if(Find-Control "Couldn’t apply the equalizer."){throw 'Equalizer rejected.'}
            $proof.checks.Add('Equalizer opens and closes after Apply')
        }

        $null=Invoke-Control 'View'
        $null=Invoke-Control 'Settings'
        $engineLabel=if($backend -eq 'vlc'){'VLC'}else{'MPC (LAV + MPC Video Renderer)'}
        $null=Invoke-Control $engineLabel
        $null=Wait-For {
            $same=@($root.FindAll([System.Windows.Automation.TreeScope]::Descendants,
                [System.Windows.Automation.PropertyCondition]::new(
                   [System.Windows.Automation.AutomationElement]::NameProperty,$engineLabel)))
            $same.Count -ge 2
        } 'the engine picker under Settings'
        $null=Invoke-Control 'Home'
        $fixtureTitle=[IO.Path]::GetFileNameWithoutExtension($Fixture)
        $null=Wait-For { Find-Control $fixtureTitle -Enabled } 'the recent media tile after returning Home'
        $null=Invoke-Control 'Open options'
        $null=Wait-For { Find-Control 'Open folder…' -Enabled } 'the Home Open menu'
        $null=Invoke-Control 'Open options'
        $proof.checks.Add('Settings, engine picker and Home Open menu work')

        foreach($bounds in @(@(1784,670),@(605,1320),@(410,525),@(1290,300),@(1180,800))) {
            Set-Client $bounds[0] $bounds[1]
            $null=Wait-For { Find-Control 'More options' -Enabled } 'the resized transport'
            $null=Invoke-Control 'More options'
            $item=Wait-For { Find-Control 'Speed' -Enabled } 'the resized flyout'
            $windowRect=$root.Current.BoundingRectangle
            $rowRect=$item.Current.BoundingRectangle
            if($rowRect.Left -lt $windowRect.Left-2 -or $rowRect.Right -gt $windowRect.Right+2 -or
                $rowRect.Top -lt $windowRect.Top-2 -or $rowRect.Bottom -gt $windowRect.Bottom+2){
                throw "Flyout escaped the resized client $($bounds -join ' x ')."
            }
            $null=Invoke-Control 'More options'
            $proof.checks.Add("Home resize and flyout $($bounds -join ' x ')")
        }
        $null=Invoke-Control 'Now playing'
        $null=Wait-For { Find-Control 'Playback' -Enabled } 'Playback heading after returning from Home'
        $proof.checks.Add('Live preview returns to Playback')
        Send-OwnedKey 0x7a
        $null=Wait-For { Find-Control 'Exit fullscreen' -Enabled } 'fullscreen transport'
        Send-OwnedKey 0x7a
        $null=Wait-For { Find-Control 'Playback' -Enabled } 'restored menu bar'
        $proof.checks.Add('Window-targeted F11 round trip restores the menu bar')
        $null=Invoke-Control 'View'
        $null=Invoke-Control 'Hide menu bar' ([System.Windows.Automation.ControlType]::MenuItem)
        $null=Wait-For { Find-Control 'Menus' -Enabled } 'the collapsed playback menu button'
        $proof.checks.Add('Hide menu bar restores the compact Menus control')
        }
    } catch {
        $proof.error="$($_.Exception.Message) $($_.ScriptStackTrace)"
    } finally {
        if(!$player.HasExited -and $handle -ne [IntPtr]::Zero) {
            & $BoundsTool close $player.Id $handle.ToInt64() | Out-Null
        }
        if($player.WaitForExit(7000)){$proof.exit=$player.ExitCode}
        else { $proof.error+=" Owned process $($player.Id) did not close." }
        if($capture){
            if(!$capture.WaitForExit(5500)){$capture.Kill();$capture.WaitForExit();$proof.error+=' Frame capture did not close.'}
            elseif($capture.ExitCode){$proof.error+=" Frame capture exit $($capture.ExitCode)."}
            $capture.Dispose()
        }
        $player.Dispose()
        Write-Host "$backend $($proof.checks.Count) checks $($proof.error)"
    }
    $proof
    if($null -eq $proof.exit){break}
})
$report=[ordered]@{shellSha256=$build.shellSha256;bridgeSha256=$build.bridgeSha256;library=[bool]$Library;compact=[bool]$Compact;menus=[bool]$Menus;
    shellPath=$shell;componentOnly=[bool]$ComponentOnly;subtitled=[bool]$Subtitled;
    boundsToolSha256=(Get-FileHash -LiteralPath $BoundsTool).Hash;
    qpcFrequency=[Diagnostics.Stopwatch]::Frequency;
    testSha256=(Get-FileHash -LiteralPath $PSCommandPath).Hash;
    frameToolSha256=$(if($FrameTool){(Get-FileHash -LiteralPath $FrameTool).Hash});
    fixtureSha256=(Get-FileHash -LiteralPath $Fixture).Hash;results=$results}
$report|ConvertTo-Json -Depth 7|Set-Content -LiteralPath (Join-Path $out 'result.json') -Encoding utf8
if($results.Count -ne $Engine.Count -or @($results|Where-Object {$_.error -or $_.exit -ne 0}).Count){exit 1}

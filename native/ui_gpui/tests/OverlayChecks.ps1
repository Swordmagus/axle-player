# Test only the specific visible GPUI window. Never switch Windows settings.
$button=[System.Windows.Automation.ControlType]::Button
$item=[System.Windows.Automation.ControlType]::MenuItem
$root=Wait-AccessiblePlayer 'View'
$scale=[GpuiWindowKeys]::GetDpiForWindow($handle)/96.0
function Confirm-TestWindow {
    if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
        $null=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
        Start-Sleep -Milliseconds 150
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
            $minimize=Wait-For {Find-Control 'Minimize' -Type $button -Enabled} 'minimize'
            $v=(Find-Control 'View' -Type $item -Enabled).Current.BoundingRectangle
            $m=$minimize.Current.BoundingRectangle
            if(!$v -or $m.Left-$v.Right -lt 20 -or ![GpuiWindowKeys]::ClickVerifiedCaption($handle,$player.Id,[int](($m.Left+$v.Right)/2),[int]($m.Top+$m.Height/2))){throw 'Could not activate owned title'}
        }
        $null=Wait-For {[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)} 'test player foreground'
    }
}
function Move-InPlayer([int]$x,[int]$y){
    if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id) -or [GpuiWindowKeys]::LeftHeld() -or
        [GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$y) -ne $handle){throw 'Pointer left the test window'}
}
function Click-InPlayer($target){
    $rect=$target.Current.BoundingRectangle
    $tx=[int]($rect.X+$rect.Width/2)
    $ty=[int]($rect.Y+$rect.Height/2)
    Move-InPlayer $tx $ty
    if(![GpuiWindowKeys]::ClickOwnedControl($handle,$player.Id,$tx,$ty,1)){throw 'Control hit was outside the owned client'}
}
if($Overlay -in 'Dismiss','Timeout'){
    $close=Wait-For {Find-Control 'Dismiss error' -Enabled -Type $button} 'dismissible error message' 15500
    $shown=[Diagnostics.Stopwatch]::StartNew()
    $proof.checks.Add('Error displayed with named close control')
    if($Overlay -eq 'Dismiss'){
        Confirm-TestWindow
        Click-InPlayer (Find-Control 'Dismiss error' -Enabled -Type $button)
        $null=Wait-For {!(Find-Control 'Dismiss error')} 'error dismissed by pointer' 1600
    }else{
        $null=Wait-For {!(Find-Control 'Dismiss error')} 'error expiration' 11500
        if($shown.ElapsedMilliseconds -lt 9100){throw "Early timeout $($shown.ElapsedMilliseconds)"}
    }
    $proof.visibleMs=$shown.ElapsedMilliseconds
    Start-Sleep -Milliseconds 900
    if(Find-Control 'Dismiss error'){throw 'The same failure reappeared'}
    $proof.checks.Add('The error stayed closed')
}else{
    if(!('PlayerCursor' -as [type])){
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PlayerCursor {
    [StructLayout(LayoutKind.Sequential)] struct Cursor {public int size,flags; public IntPtr handle; public int x,y;}
    [DllImport("user32.dll")] static extern bool GetCursorInfo(ref Cursor value);
    public static int[] State(){
        var state=new Cursor{size=Marshal.SizeOf(typeof(Cursor))};
        if(!GetCursorInfo(ref state))throw new InvalidOperationException("GetCursorInfo failed");
        return new[]{(state.flags&1)!=0 && state.handle!=IntPtr.Zero?1:0,state.x,state.y};
    }
}
'@
    }
    Confirm-TestWindow
    $null=Wait-For {Find-Control 'Pause' -Type $button -Enabled} 'playing'
    $before=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
    Send-OwnedKey 0x7A
    $box=Wait-For {
        $sz=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
        if($sz[2]-$sz[0] -gt $before[2]-$before[0] -and $sz[3]-$sz[1] -gt $before[3]-$before[1]){$sz}
    } 'F11 full screen'
    $proof.before=$before
    $proof.screen=$box
    $x=[int](($box[0]+$box[2])/2)
    $y=[int](($box[1]+$box[3])/2)
    Move-InPlayer $x $y
    Start-Sleep -Milliseconds 450
    if((Find-Control 'View') -or (Find-Control 'Restore window')){throw 'Title visible away from the edge'}
    $proof.checks.Add('Full-screen title hidden in the video')
    Move-InPlayer $x ($box[1]+[int](11*$scale))
    $null=Wait-For {Find-Control 'Restore window' -Type $button -Enabled} 'restore at the top edge'
    $view=Wait-For {Find-Control 'View' -Type $item -Enabled} 'title on hover'
    Start-Sleep -Milliseconds 165
    Click-InPlayer (Find-Control 'View' -Type $item -Enabled)
    $null=Wait-For {Find-Control 'Bug reports'} 'View popup' 2000
    $proof.checks.Add('Hover exposed the title and View opened')
    Send-OwnedKey 0x1B
    Start-Sleep -Milliseconds 160
    Move-InPlayer $x $y
    $watch=[Diagnostics.Stopwatch]::StartNew()
    Start-Sleep -Milliseconds 450
    if((Find-Control 'View') -or (Find-Control 'Restore window')){throw 'Title still pinned after leaving menu'}
    $proof.checks.Add('Title retracted after leaving menu')
    $proof.cursorInitial=[PlayerCursor]::State()
    if(!$proof.cursorInitial[0]){throw 'No visible cursor before idle'}
    do{
        Start-Sleep -Milliseconds 50
        $now=[PlayerCursor]::State()
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id) -or $now[1] -ne $proof.cursorInitial[1] -or $now[2] -ne $proof.cursorInitial[2]){throw 'Cursor or focus changed during the idle interval'}
    }while($now[0] -and $watch.ElapsedMilliseconds -lt 5900)
    $proof.hideMs=$watch.ElapsedMilliseconds
    if($now[0] -or $watch.ElapsedMilliseconds -lt 4800){throw "Unexpected cursor timeout $($watch.ElapsedMilliseconds)"}
    $proof.checks.Add('Cursor hidden after five seconds of inactivity')
    Move-InPlayer ($x+40) $y
    $null=Wait-For {[PlayerCursor]::State()[0] -eq 1} 'cursor on motion' 650
    $proof.checks.Add('Motion restored cursor')
    Send-OwnedKey 0x7A
    $null=Wait-For {([GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false) -join ',') -eq ($before -join ',')} 'restored client bounds'
    $null=Wait-For {Find-Control 'View' -Type $item -Enabled} 'windowed title restored'
    $proof.checks.Add('F11 restored client geometry and windowed title')
}

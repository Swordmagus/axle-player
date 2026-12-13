Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class GpuiWindowKeys {
    delegate bool WindowVisitor(IntPtr hwnd, IntPtr data);
    [DllImport("user32.dll")] static extern bool EnumWindows(WindowVisitor visitor, IntPtr data);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr hwnd,StringBuilder title,int size);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr hwnd);
    [DllImport("user32.dll",EntryPoint="SystemParametersInfoW")] static extern bool SystemParametersInfo(uint action, uint param, out int value, uint flags);
    public static bool ClientAnimations() {
        if (!SystemParametersInfo(0x1042,0,out int enabled,0)) throw new InvalidOperationException("Cannot read client animation preference.");
        return enabled != 0;
    }
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd, StringBuilder name, int length);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    public static uint ForegroundPid() {
        GetWindowThreadProcessId(GetForegroundWindow(),out uint id);
        return id;
    }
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
    [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr hwnd, uint command);
    static bool InOwnerChain(IntPtr window, IntPtr root, uint owner) {
        if (root == IntPtr.Zero || owner == 0) return false;
        for (int depth=0; window != IntPtr.Zero && depth<16; ++depth) {
            if (GetWindowThreadProcessId(window,out uint actual)==0 || actual!=owner) return false;
            if (window==root) return true;
            window=GetWindow(window,4); // GW_OWNER
        }
        return false;
    }
    public static bool EnabledOwner(IntPtr hwnd,uint pid) {
        return InOwnerChain(hwnd,hwnd,pid) && IsWindowEnabled(hwnd);
    }
    public static string[] NativeIdentity(IntPtr root,IntPtr hwnd,uint pid) {
        if(!InOwnerChain(hwnd,root,pid))throw new InvalidOperationException("Native window is outside this test owner chain.");
        var parent=GetWindow(hwnd,4);var cls=new StringBuilder(128);var title=new StringBuilder(256);
        GetClassName(hwnd,cls,cls.Capacity);GetWindowText(hwnd,title,title.Capacity);
        return new[]{hwnd.ToInt64().ToString(),GetWindowThreadProcessId(hwnd,out uint _).ToString(),
            parent.ToInt64().ToString(),GetWindowThreadProcessId(root,out _).ToString(),cls.ToString(),title.ToString()};
    }
    public static IntPtr[] MenuWindows(IntPtr root, uint owner) {
        var result=new System.Collections.Generic.List<IntPtr>();
        var rootClass=new StringBuilder(128);
        if (!InOwnerChain(root,root,owner) || GetClassName(root,rootClass,128)==0) return result.ToArray();
        var name=new StringBuilder(128);
        EnumWindows((w,_) => {
            if (w==root || !IsWindowVisible(w) || !InOwnerChain(w,root,owner)) return true;
            name.Clear();
            if (GetClassName(w,name,128)!=0 && name.ToString()==rootClass.ToString()) result.Add(w);
            return true;
        },IntPtr.Zero);
        return result.ToArray();
    }
    [DllImport("user32.dll")] static extern bool GetCursorPos(out Point point);
    [DllImport("user32.dll")] static extern bool SetCursorPos(int x,int y);
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint kind);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
    [StructLayout(LayoutKind.Sequential)] struct Rect { public int L,T,R,B; }
    [StructLayout(LayoutKind.Sequential)] struct MonitorInfo { public int bytes; public Rect monitor,work; public int flags; }
    [DllImport("user32.dll")] static extern IntPtr MonitorFromWindow(IntPtr hwnd,uint flags);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern bool GetMonitorInfoW(IntPtr monitor,ref MonitorInfo info);
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr hwnd,out Rect rect);
    [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr hwnd,ref Point point);
    public static int[] ClientBox(IntPtr hwnd){
        var p=new Point();if(!GetClientRect(hwnd,out var r)||!ClientToScreen(hwnd,ref p))throw new InvalidOperationException("Cannot inspect the popup client.");
        return new[]{p.X,p.Y,p.X+r.R,p.Y+r.B};
    }
    public static int[] Work(IntPtr owner) {
        var m=new MonitorInfo {bytes=Marshal.SizeOf(typeof(MonitorInfo))};
        if(!GetMonitorInfoW(MonitorFromWindow(owner,2),ref m))throw new InvalidOperationException("Cannot inspect the monitor.");
        return new[]{m.work.L,m.work.T,m.work.R,m.work.B};
    }
    public static IntPtr PanelAt(IntPtr owner,uint pid,int x,int y){
        foreach(var hwnd in MenuWindows(owner,pid))if(GetWindowRect(hwnd,out var a)&&x>=a.L&&x<a.R&&y>=a.T&&y<a.B)return hwnd;
        return GetWindowThreadProcessId(owner,out uint id)!=0 && id==pid && GetWindowRect(owner,out var r)&&x>=r.L&&x<r.R&&y>=r.T&&y<r.B?owner:IntPtr.Zero;
    }
    public static int[] Pointer(){if(!GetCursorPos(out var p))throw new InvalidOperationException("Cannot read pointer.");return new[]{p.X,p.Y};}
    [StructLayout(LayoutKind.Sequential)] struct GuiThread {
        public int cb,flags;public IntPtr active,focus,capture,menuOwner,moveSize,caret; public Rect caretRect;
    }
    [DllImport("user32.dll")] static extern bool GetGUIThreadInfo(uint thread,ref GuiThread info);
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")] static extern short GetAsyncKeyState(int key);
    [DllImport("user32.dll",EntryPoint="SendMessageTimeoutW",SetLastError=true)]
    static extern IntPtr SendMessageTimeout(IntPtr hwnd,uint message,IntPtr wp,IntPtr lp,uint flags,uint ms,out IntPtr result);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr hwnd,IntPtr after,int x,int y,int w,int h,uint flags);
    [DllImport("user32.dll",EntryPoint="GetWindowLongPtrW")] static extern IntPtr GetWindowLongPtr(IntPtr hwnd,int index);
    [DllImport("user32.dll")] static extern void SwitchToThisWindow(IntPtr hwnd,bool altTab);
    public static bool PinForPointer(IntPtr hwnd,uint pid) {
        if(!InOwnerChain(hwnd,hwnd,pid)||!IsWindowVisible(hwnd)) throw new InvalidOperationException("The test HWND is no longer visible.");
        bool prior=(GetWindowLongPtr(hwnd,-20).ToInt64()&8)!=0;
        if(!SetWindowPos(hwnd,(IntPtr)(-1),0,0,0,0,0x13)) throw new InvalidOperationException("Could not expose the test player.");
        if(GetForegroundWindow()!=hwnd){SwitchToThisWindow(hwnd,true);SetForegroundWindow(hwnd);}
        return prior;
    }
    public static void Unpin(IntPtr hwnd,uint pid,bool prior) {
        if(!prior && InOwnerChain(hwnd,hwnd,pid))SetWindowPos(hwnd,(IntPtr)(-2),0,0,0,0,0x13);
    }
    public static long[] PointerHit(IntPtr main,uint pid,int x,int y){
        var old=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try{
            var point=new Point{X=x,Y=y};
            var actual=GetAncestor(WindowFromPoint(point),2);
            GetWindowThreadProcessId(actual,out uint hitPid);
            return new[]{actual.ToInt64(),(long)hitPid,InOwnerChain(actual,main,pid)?1L:0L};
        }finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    public static IntPtr PhysicalPanelAt(IntPtr main,uint pid,int x,int y){
        var scene=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try{return PanelAt(main,pid,x,y);}finally{if(scene!=IntPtr.Zero)SetThreadDpiAwarenessContext(scene);}
    }
    public static bool MatchesOwnerBand(IntPtr main,IntPtr pane,uint pid){
        return InOwnerChain(pane,main,pid)&&((GetWindowLongPtr(pane,-20).ToInt64()^GetWindowLongPtr(main,-20).ToInt64())&8)==0;
    }
    [StructLayout(LayoutKind.Sequential)] struct MouseInput {public int dx,dy;public uint data,flags,time;public UIntPtr extra;}
    [StructLayout(LayoutKind.Sequential)] struct Input {public uint type;public MouseInput mouse;}
    [DllImport("user32.dll",SetLastError=true)] static extern uint SendInput(uint n,Input[] events,int bytes);
    [DllImport("user32.dll")] public static extern bool IsZoomed(IntPtr hwnd);
    public static bool ClickVerifiedCaption(IntPtr main,uint pid,int x,int y){
        return ClickOwnedControl(main,pid,x,y,2);
    }
    public static bool ClickOwnedControl(IntPtr main,uint pid,int x,int y,int expectedHit){
        var ctx=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try{
            var target=new Point{X=x,Y=y};
            if(!InOwnerChain(main,main,pid)||!IsWindowVisible(main)||WindowFromPoint(target)!=main||!GetCursorPos(out var saved))return false;
            var info=new GuiThread{cb=Marshal.SizeOf(typeof(GuiThread))};
            if(!GetGUIThreadInfo(0,ref info)||info.capture!=IntPtr.Zero)return false;
            foreach(var key in new[]{1,2,4,5,6})if((GetAsyncKeyState(key)&0x8000)!=0)return false;
            if(!SetCursorPos(x,y))return false;
            try{
                var coords=(IntPtr)((y<<16)|(x&65535));
                if(!GetCursorPos(out var at)||at.X!=x||at.Y!=y||WindowFromPoint(target)!=main||
                    SendMessageTimeout(main,0x84,IntPtr.Zero,coords,2,700,out var hit)==IntPtr.Zero||
                    hit.ToInt64()!=expectedHit||WindowFromPoint(target)!=main||!InOwnerChain(main,main,pid))return false;
                // Send a single complete click only on the verified client or caption target.
                var input=new[]{new Input{mouse=new MouseInput{flags=2}},new Input{mouse=new MouseInput{flags=4}}};
                if(SendInput(2,input,Marshal.SizeOf(typeof(Input)))!=2)throw new InvalidOperationException("Windows did not deliver a complete title activation click.");
                // Drain the click on the owner's GUI thread before restoring the pointer.
                for(int i=0;i<14&&(i<2||GetForegroundWindow()!=main);i++)System.Threading.Thread.Sleep(10);
                return true;
            }finally{
                if(GetCursorPos(out var now)&&now.X==x&&now.Y==y&&(GetAsyncKeyState(1)&0x8000)==0)SetCursorPos(saved.X,saved.Y);
            }
        }finally{if(ctx!=IntPtr.Zero)SetThreadDpiAwarenessContext(ctx);}
    }
    public static int[] PhysicalBox(IntPtr main,uint pid,bool work) {
        if(!InOwnerChain(main,main,pid))throw new InvalidOperationException("The test owner changed.");
        var old=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try{return work?Work(main):ClientBox(main);}finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    public static bool Responsive(IntPtr main,uint pid) {
        return InOwnerChain(main,main,pid) && SendMessageTimeout(main,0,IntPtr.Zero,IntPtr.Zero,2,500,out _) != IntPtr.Zero;
    }
    public static long HitCode(IntPtr main,uint pid,int x,int y){
        if(!InOwnerChain(main,main,pid))return -1;
        return SendMessageTimeout(main,0x84,IntPtr.Zero,(IntPtr)((y<<16)|(x&65535)),2,500,out var hit)!=IntPtr.Zero?hit.ToInt64():-1;
    }
    public static bool LeftHeld(){return (GetAsyncKeyState(1)&0x8000)!=0;}
    public static bool BeginScrub(IntPtr main,uint pid,int x,int y){
        if(LeftHeld()||!IsOwnedForeground(main,pid)||HoverOwnedAt(main,pid,x,y)!=main)return false;
        if(PointerHit(main,pid,x,y)[0]!=main.ToInt64()||CaptureFor(main,pid)!=IntPtr.Zero)return false;
        return SendInput(1,new[]{new Input{mouse=new MouseInput{flags=2}}},Marshal.SizeOf(typeof(Input)))==1;
    }
    public static void EndScrub(){
        if(SendInput(1,new[]{new Input{mouse=new MouseInput{flags=4}}},Marshal.SizeOf(typeof(Input)))!=1)
            throw new InvalidOperationException("Could not release the test drag.");
    }
    [DllImport("user32.dll")] static extern IntPtr GetDC(IntPtr h);
    [DllImport("user32.dll")] static extern int ReleaseDC(IntPtr h,IntPtr dc);
    [DllImport("gdi32.dll")] static extern uint GetPixel(IntPtr dc,int x,int y);
    public static int SampleVideoPixel(IntPtr main,uint pid,int x,int y) {
        if(PointerHit(main,pid,x,y)[0]!=main.ToInt64())return -1;
        var dc=GetDC(IntPtr.Zero);
        if(dc==IntPtr.Zero)return -1;
        try{return unchecked((int)GetPixel(dc,x,y));}finally{ReleaseDC(IntPtr.Zero,dc);}
    }
    public static void KeepOnMonitor(IntPtr main,uint pid) {
        if(!InOwnerChain(main,main,pid))throw new InvalidOperationException("The test owner changed.");
        var old=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try {
            var a=Work(main);
            if(!GetWindowRect(main,out var b))throw new InvalidOperationException("Cannot read player bounds.");
            int x=Math.Max(a[0],Math.Min(b.L,a[2]-(b.R-b.L))),y=Math.Max(a[1],Math.Min(b.T,a[3]-(b.B-b.T)));
            if((x!=b.L || y!=b.T) && !SetWindowPos(main,IntPtr.Zero,x,y,0,0,0x215))throw new InvalidOperationException("Cannot fit the owned test window.");
        }finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    public static int[] PhysicalPointer(){
        var old=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try{return Pointer();}finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    public static bool PhysicalLeft(){return (GetAsyncKeyState(1)&0x8000)!=0;}
    public static void RestorePhysicalPointer(int x,int y,int oldX,int oldY){
        var old=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try{RestorePointer(x,y,oldX,oldY);}finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    public static IntPtr CaptureFor(IntPtr main,uint pid) {
        var thread=GetWindowThreadProcessId(main,out uint actual);
        var data=new GuiThread{cb=Marshal.SizeOf(typeof(GuiThread))};
        if(thread==0 || actual!=pid || !GetGUIThreadInfo(thread,ref data))throw new InvalidOperationException("Cannot inspect owner thread capture.");
        return data.capture;
    }
    public static int MenuDwell() {
        if(!SystemParametersInfo(0x6a,0,out int ms,0))throw new InvalidOperationException("Cannot read menu dwell setting.");return ms;
    }
    public static bool OwnedMouse(IntPtr main,IntPtr target,uint pid,uint msg,bool held,int x,int y) {
        if((msg!=0x200 && msg!=0x201 && msg!=0x202) || !InOwnerChain(target,main,pid))return false;
        var old=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try {
            var p=new Point{X=x,Y=y};
            if(!ScreenToClient(target,ref p) || p.X<short.MinValue || p.X>short.MaxValue || p.Y<short.MinValue || p.Y>short.MaxValue)return false;
            return SendMessageTimeout(target,msg,(IntPtr)(held?1:0),(IntPtr)((p.Y<<16)|(p.X&65535)),2,1000,out _)!=IntPtr.Zero;
        }finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    public static IntPtr HoverOwnedAt(IntPtr main,uint pid,int x,int y) {
        var old=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try {
            var p=new Point{X=x,Y=y};var hwnd=GetAncestor(WindowFromPoint(p),2);
            return InOwnerChain(hwnd,main,pid)&&SetCursorPos(x,y)?hwnd:IntPtr.Zero;
        }finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    public static IntPtr PostedHoverAt(IntPtr main,uint pid,IntPtr previous,int x,int y) {
        var old=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try {
            var target=PanelAt(main,pid,x,y);
            if(!InOwnerChain(target,main,pid))return IntPtr.Zero;
            if(previous!=IntPtr.Zero && previous!=target && InOwnerChain(previous,main,pid))
                SendMessageTimeout(previous,0x02a3,IntPtr.Zero,IntPtr.Zero,2,1000,out _);
            return OwnedMouse(main,target,pid,0x200,false,x,y)?target:IntPtr.Zero;
        }finally{if(old!=IntPtr.Zero)SetThreadDpiAwarenessContext(old);}
    }
    public static bool HoverPhysical(IntPtr hwnd,uint pid,int x,int y){
        var p=new Point{X=x,Y=y};return GetWindowThreadProcessId(hwnd,out uint id)!=0&&id==pid&&GetAncestor(WindowFromPoint(p),2)==hwnd&&SetCursorPos(x,y);
    }
    public static void RestorePointer(int x,int y,int oldX,int oldY){if(GetCursorPos(out var p)&&p.X==x&&p.Y==y)SetCursorPos(oldX,oldY);}

    public static IntPtr FindDialog(IntPtr root, uint owner) {
        IntPtr dialog = IntPtr.Zero;
        var name = new StringBuilder(64);
        EnumWindows((window, _) => {
            GetWindowThreadProcessId(window, out uint process);
            if (process != owner || !IsWindowVisible(window) || !InOwnerChain(window,root,owner)) return true;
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
function Wait-For([scriptblock]$Read, [string]$Description, [int]$Milliseconds=5000) {
    $clock=[Diagnostics.Stopwatch]::StartNew()
    do {
        $value=& $Read
        if($null -ne $value -and $value -ne $false){return $value}
        Start-Sleep -Milliseconds 35
    } while($clock.ElapsedMilliseconds -lt $Milliseconds)
    throw "Timed out waiting for $Description."
}

function Get-PlayerTrees {
    $root
    foreach($hwnd in [GpuiWindowKeys]::MenuWindows($handle,$player.Id)){
        try {
            $tree=[System.Windows.Automation.AutomationElement]::FromHandle($hwnd)
            if($tree -and $tree.Current.ProcessId -eq $player.Id -and
               [GpuiWindowKeys]::MenuWindows($handle,$player.Id) -contains $hwnd){$tree}
        } catch [System.Windows.Automation.ElementNotAvailableException] {}
    }
}

function Read-OwnedWindow([IntPtr]$Window){
    $id=[GpuiWindowKeys]::NativeIdentity($handle,$Window,$player.Id)
    [ordered]@{hwnd=$id[0];thread=$id[1];ownerHwnd=$id[2];rootThread=$id[3];class=$id[4];title=$id[5];pid=$player.Id}
}

function Find-Control([string]$Name, [switch]$Enabled, [System.Windows.Automation.ControlType]$Type) {
    $match=[System.Windows.Automation.PropertyCondition]::new(
        [System.Windows.Automation.AutomationElement]::NameProperty,$Name)
    foreach($tree in Get-PlayerTrees){
        try {
            foreach($item in $tree.FindAll([System.Windows.Automation.TreeScope]::Subtree,$match)){
                if($item.Current.ProcessId -eq $player.Id -and !$item.Current.IsOffscreen -and
                    (!$Type -or $item.Current.ControlType -eq $Type) -and
                    (!$Enabled -or $item.Current.IsEnabled)){return $item}
            }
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

function Send-OwnedKey([uint32]$Code) {
    if(![GpuiWindowKeys]::Press($handle,$player.Id,$Code)){throw 'Could not send a key to the owned player.'}
}

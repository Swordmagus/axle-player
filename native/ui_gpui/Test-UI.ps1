#Requires -Version 7
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildReceipt,
    [Parameter(Mandatory)][string]$Fixture,
    [Parameter(Mandatory)][string]$BoundsTool,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateSet('vlc','mpc-native')][string[]]$Engine=@('vlc','mpc-native'),
    [switch]$Library,
    [switch]$LibraryRoots,
    [ValidateSet('Fullscreen','Dismiss','Timeout')][string]$Overlay,
    [switch]$LibraryQueueFailure,
    [ValidateSet('Stationary','Moved','Refocus','Physical')][string]$LibraryInput='Stationary',
    [switch]$LibraryMenus,
    [switch]$LibraryCheckbox,
    [ValidateSet('Physical','OwnedMessages')][string]$CheckboxInput='Physical',
    [switch]$Compact,
    [switch]$CaptionMenus,
    [switch]$CaptionSoak,
    [switch]$ReturnFromApp,
    [switch]$ScrubDrag,
    [switch]$PausedAway,
    [switch]$DragTitle,
    [switch]$FilmScrub,
    [switch]$BugReports,
    [string]$ReturnGate,
    [ValidateRange(1,7200)][int]$AwaySeconds=125,
    [switch]$Menus,
    [switch]$TitleMotion,
    [switch]$MenuContrast,
    [ValidateSet(144,192)][int]$ExpectedDpi,
    [ValidateSet('On','Off')][string]$ExpectedContrast,
    [string]$ContrastProbe,
    [string]$ProjectionHeaders,
    [switch]$Flyouts,
    [ValidateSet('Physical','UIA')][string]$FlyoutInput='Physical',
    [switch]$Properties,
    [ValidateSet('Volume','Submenus')][string]$PointerCheck,
    [switch]$PostedPointer,
    [switch]$Subtitled,
    [switch]$ComponentOnly,
    [string]$FrameTool,
    [string]$DialogSampler,
    [ValidateSet('Dark','Light')][string]$LibraryTheme
)
$ErrorActionPreference='Stop'
if($LibraryRoots){
    if($LibraryCheckbox -or $LibraryMenus -or $LibraryQueueFailure){throw 'Choose one private library workflow.'}
    $Library=$true
}
if ($DragTitle -and !$PausedAway) {throw '-DragTitle requires -PausedAway'}
if($LibraryQueueFailure){
    if($LibraryCheckbox -or $LibraryMenus){throw '-LibraryQueueFailure requires its own private library workflow.'}
    $Library=$true
}
if($CaptionSoak -and !$CaptionMenus){throw '-CaptionSoak needs -CaptionMenus and a video longer than 45 seconds.'}
if($MenuContrast -and (!$ExpectedDpi -or !$ExpectedContrast)){throw '-MenuContrast requires -ExpectedDpi 144|192 and -ExpectedContrast On|Off.'}
if($TitleMotion -and (!$Menus -or !$FrameTool)){throw '-TitleMotion requires -Menus and its window-only -FrameTool.'}
if($PostedPointer -and $PointerCheck -ne 'Submenus'){throw '-PostedPointer applies to the Submenus pointer check.'}
if(!$Flyouts -and $FlyoutInput -ne 'Physical'){throw '-FlyoutInput applies only to -Flyouts.'}
if(!$LibraryCheckbox -and $CheckboxInput -ne 'Physical'){throw '-CheckboxInput applies only to -LibraryCheckbox.'}
if($LibraryCheckbox){
    $Library=$true
    if(!$DialogSampler){throw '-LibraryCheckbox requires the owned FP16 window sampler in -DialogSampler.'}
    $DialogSampler=(Resolve-Path -LiteralPath $DialogSampler).Path
    Add-Type -AssemblyName System.Drawing.Common
}
if($LibraryMenus){
    if($LibraryCheckbox){throw 'Choose one of -LibraryMenus or -LibraryCheckbox.'}
    if(!$DialogSampler -or !$LibraryTheme){throw '-LibraryMenus requires -DialogSampler and -LibraryTheme Dark|Light.'}
    $Library=$true
    $DialogSampler=(Resolve-Path -LiteralPath $DialogSampler).Path
}
if($LibraryTheme -and !$Library){throw 'Choose a library workflow when specifying its test profile theme.'}
if($LibraryInput -ne 'Stationary' -and (!$Library -or $LibraryCheckbox -or $LibraryMenus)){
    throw '-LibraryInput applies only to -Library.'
}
if(@($Overlay,$CaptionMenus,$ReturnFromApp,$ScrubDrag,$PausedAway,$FilmScrub,$BugReports,$Library,$Compact,$Menus,$Flyouts,$Properties,$PointerCheck,$MenuContrast).Where({$_}).Count -gt 1){throw 'Choose only one UI workflow.'}
if(($ReturnFromApp -or $ScrubDrag -or $PausedAway -or $FilmScrub) -and !$DialogSampler){throw 'The playback interaction checks require the HDR window sampler.'}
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
$build=Get-Content -LiteralPath $BuildReceipt -Raw|ConvertFrom-Json
if(($LibraryMenus -or $MenuContrast) -and (Get-FileHash -LiteralPath $build.worker).Hash -ne $build.workerSha256){throw 'Worker does not match the build receipt.'}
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
if(($PointerCheck -or $MenuContrast) -and (Get-FileHash -LiteralPath $BoundsTool).Hash -eq '3E522C01C81371E09A2609F23B19213B1B6BE95847428EC556A18F33175C8C18'){
    # The original bind/sample helper predates resize. Its published sibling supports it.
    $BoundsTool=(Resolve-Path -LiteralPath (Join-Path (Split-Path $BoundsTool) 'GpuiBoundsTiming.exe')).Path
    if((Get-FileHash -LiteralPath $BoundsTool).Hash -ne '3E3957BA94DEEE5D980A841F6CC59AA0F526E73C8379952CAE6EB93172F6FAFF'){
        throw 'The legacy bounds helper has no resize command and its Timing sibling differs from the release.'
    }
}
if($Flyouts){
    if(!$FrameTool){$FrameTool=Join-Path (Split-Path $BoundsTool) 'GpuiFramesAsync.exe'}
    Add-Type -AssemblyName System.Drawing.Common
}
if($FrameTool){
    if(!$Library -and !$Menus -and !$Flyouts -and $PointerCheck -ne 'Volume'){throw 'The optional UI capture requires a library, menu or Volume workflow.'}
    $FrameTool=(Resolve-Path -LiteralPath $FrameTool).Path
}
$shell=(Resolve-Path -LiteralPath $build.shell).Path
$bridge=Join-Path (Split-Path $shell) 'MediaPlayer.PlaybackBridge.dll'
if ((Get-FileHash -LiteralPath $shell).Hash -ne $build.shellSha256 -or
    (Get-FileHash -LiteralPath $bridge).Hash -ne $build.bridgeSha256) {
    throw 'The candidate does not match its build receipt.'
}
if($Menus -or $Flyouts -or $PointerCheck -or $MenuContrast){
    $sources=@('controls.rs','main.rs','menu_bar.rs')
    if($Flyouts -or $PointerCheck -or $MenuContrast){$sources+='transport_flyout.rs'}
    if($MenuContrast){$sources+='appearance.rs'}
    foreach($leaf in $sources){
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

function Expand-OwnedSubtitleBranch {
    $state=[pscustomobject]@{sent=$false;attempts=0;last=$null}
    $proof.subtitleExpansions.Add($state)
    $nameMatch=[System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::NameProperty,'Subtitles')
    Wait-For {
        $open=Find-Control 'Subtitles' -Type $menuType
        if($open){return $open}
        foreach($tree in Get-PlayerTrees){
            if($tree -eq $root){continue}
            $choice=$tree.FindFirst([System.Windows.Automation.TreeScope]::Subtree,
                [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty,$radio))
            if($choice -and $choice.Current.ProcessId -eq $player.Id -and !$choice.Current.IsOffscreen){return $choice}
        }
        if($state.sent){return}
        foreach($hwnd in [GpuiWindowKeys]::MenuWindows($handle,$player.Id)){
            try{
                $pane=[System.Windows.Automation.AutomationElement]::FromHandle($hwnd)
                foreach($row in $pane.FindAll([System.Windows.Automation.TreeScope]::Descendants,$nameMatch)){
                    if($row.Current.ProcessId -ne $player.Id -or $row.Current.ControlType -ne $menuItem -or $row.Current.IsOffscreen){continue}
                    $method=$null
                    $scope=[ordered]@{window=(Read-OwnedWindow $hwnd);runtimeId=@($row.GetRuntimeId());enabled=$row.Current.IsEnabled;state='Unavailable';hresult=$null;message=$null}
                    $state.last=$scope
                    if(!$scope.enabled -or !$row.TryGetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern,[ref]$method)){continue}
                    $scope.state=$method.Current.ExpandCollapseState.ToString()
                    if($scope.state -eq 'Expanded'){$state.sent=$true;return}
                    if($scope.state -ne 'Collapsed'){continue}
                    $state.attempts++
                    try{$method.Expand();$state.sent=$true}
                    catch {
                        $failure=$_.Exception.GetBaseException()
                        $scope.hresult=('0x{0:X8}' -f $failure.HResult);$scope.message=$failure.Message
                        $proof.subtitleProviderErrors.Add($scope)
                        if($state.attempts -ge 2){throw "Owned subtitle expansion failed ($($scope.hresult), $($scope.state), HWND $hwnd): $($failure.Message)"}
                    }
                    return
                }
            }catch [System.Windows.Automation.ElementNotAvailableException] {}
        }
    } 'an expanded owned Subtitles submenu'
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

function Test-PointerInteraction {
    $button=[System.Windows.Automation.ControlType]::Button
    $item=[System.Windows.Automation.ControlType]::MenuItem
    $menu=[System.Windows.Automation.ControlType]::Menu
    $slider=[System.Windows.Automation.ControlType]::Slider
    $scale=[GpuiWindowKeys]::GetDpiForWindow($handle)/96.0
    $proof.dpiScale=$scale
    $proof.pointerSamples=[Collections.Generic.List[object]]::new()
    $traceName=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
    $null=Wait-For {Select-String -LiteralPath $trace -SimpleMatch "video-ready $traceName" -Quiet} 'playing picture' 19000
    Send-OwnedKey 0x24
    $root=Wait-AccessiblePlayer 'More options'
    $proof.priorTopmost=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
    $proof.foregroundBeforePointer=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)
    $work=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$true)
    $w=[int][Math]::Min(3840,[Math]::Min(920*$scale,$work[2]-$work[0]))
    $h=[int][Math]::Min(2160,[Math]::Min(560*$scale,$work[3]-$work[1]))
    if($w -lt 390 -or $h -lt 116 -or ($PointerCheck -eq 'Submenus' -and $w/$scale -lt 712)){throw 'The monitor work area cannot show this wide playback test.'}
    Set-Client $w $h
    [GpuiWindowKeys]::KeepOnMonitor($handle,$player.Id)
    $client=Wait-For {
        $b=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
        if($b[2]-$b[0] -eq $w -and $b[3]-$b[1] -eq $h){,$b}
    } 'the requested physical client size to settle'
    $currentScale=[GpuiWindowKeys]::GetDpiForWindow($handle)/96.0
    if($currentScale -ne $scale){throw "The monitor's scale changed during initial placement ($scale to $currentScale)."}
    $proof.pointerWorkArea=$work;$proof.pointerClient=$client
    if($PointerCheck -eq 'Submenus' -and !$PostedPointer){
        $proof.titleActivationClick=$false
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
            $viewHeading=Wait-For {Find-Control 'View' -Type $item -Enabled} 'last menu heading'
            $minimize=Wait-For {Find-Control 'Minimize' -Type $button -Enabled} 'Minimize button'
            $v=$viewHeading.Current.BoundingRectangle
            $m=$minimize.Current.BoundingRectangle
            if($m.Left-$v.Right -gt 8*$scale){
                $tx=[int](($v.Right+$m.Left)/2)
                $ty=[int]($m.Top+$m.Height/2)
                $proof.activationPoint=@($tx,$ty)
                $proof.activationHit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$tx,$ty)
                if($proof.activationHit[0] -eq $handle.ToInt64()){
                    $proof.titleActivationClick=[GpuiWindowKeys]::ClickVerifiedCaption($handle,$player.Id,$tx,$ty)
                }
            }
        }
        # Physical hover is also legitimate on an exposed inactive window. Each row
        # subsequently verifies its actual foreground hit and stationary pointer.
        $proof.foregroundAfterActivation=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)
    }
    $null=Invoke-Control 'Pause' $button
    $null=Wait-For {Find-Control 'Play' -Type $button -Enabled} 'paused player'
    function PointerMessage([IntPtr]$window,[int]$message,[bool]$held,[int]$x,[int]$y){
        if(![GpuiWindowKeys]::OwnedMouse($handle,$window,$player.Id,$message,$held,$x,$y)){throw 'Owned physical-coordinate message failed.'}
    }
    if($PointerCheck -eq 'Volume'){
        $anchor=Wait-For {Find-Control 'Volume' -Type $button -Enabled} 'Volume button'
        $open=$anchor.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern)
        if($FrameTool){
            Mark-LibraryCapture 'volume-baseline'
            Start-Sleep -Milliseconds 150
            Mark-LibraryCapture 'volume-open'
        }
        $open.Invoke()
        $volume=Wait-For {Find-Control 'Volume' -Type $slider} 'Volume slider'
        Start-Sleep -Milliseconds 330
        if($FrameTool){
            $panel=(Find-Control 'Volume' -Type ([System.Windows.Automation.ControlType]::Group)).Current.BoundingRectangle
            $proof.volumePopup=@([int]($panel.Left-$client[0]),[int]($panel.Top-$client[1]),[int]$panel.Width,[int]$panel.Height)
            if([Math]::Abs($panel.Height/$scale-60) -gt 1){throw 'Unexpected settled Volume group bounds.'}
            $proof.volumeClient=@($w,$h)
            $proof.clientAnimations=[GpuiWindowKeys]::ClientAnimations()
            Mark-LibraryCapture 'volume-settled'
        }
        function ReadNumber {
            $node=Find-Control 'Volume' -Type $slider
            if($node){return $node.GetCurrentPattern([System.Windows.Automation.RangeValuePattern]::Pattern).Current.Value}
        }
        $bounds=$volume.Current.BoundingRectangle
        if([Math]::Abs($bounds.Width/$scale-180) -gt 1 -or [Math]::Abs($bounds.Height/$scale-32) -gt 1){
            throw "Unexpected physical UIA volume bounds at scale $scale : $bounds"
        }
        $proof.sliderScreen="$bounds"
        $middle=[int]($bounds.Left+$bounds.Width/2)
        $y=[int]($bounds.Top+$bounds.Height/2)
        $above=[int]($bounds.Top-36*$scale)
        $low=[int]($bounds.Left-14*$scale)
        $high=[int]($bounds.Right+14*$scale)
        $quarter=[int]($bounds.Left+$bounds.Width*.275)
        $proof.sliderHit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$middle,$y)
        if($proof.sliderHit[0] -ne $handle.ToInt64()){throw "The Volume slider is covered by HWND $($proof.sliderHit[0]) PID $($proof.sliderHit[1])."}
        $fail=[Collections.Generic.List[string]]::new()
        $park=[GpuiWindowKeys]::PhysicalPointer()
        $proof.pointerMode='synchronous owned Win32 messages with native capture'
        $proof.externalInput=[Collections.Generic.List[object]]::new()
        function CheckPhysicalInput([string]$step) {
            $p=[GpuiWindowKeys]::PhysicalPointer()
            $dx=$p[0]-$park[0];$dy=$p[1]-$park[1]
            $down=[GpuiWindowKeys]::PhysicalLeft()
            $front=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)
            if($down -or $dx -ne 0 -or $dy -ne 0){
                $proof.externalInput.Add(@{step=$step;physicalLeft=$down;foregroundOwned=$front;displacement=@($dx,$dy)})
                throw "Concurrent desktop input during '$step' (left=$down, foreground=$front, pointer delta=$dx,$dy)."
            }
        }
        function Observe([string]$name,[int]$min,[int]$max,[bool]$held){
            # Every sample spans multiple native polls; capture and UIA value belong to the same PID.
            $seen=[Collections.Generic.List[double]]::new()
            $clock=[Diagnostics.Stopwatch]::StartNew()
            do {
                CheckPhysicalInput $name
                $capture=[GpuiWindowKeys]::CaptureFor($handle,$player.Id)
                if(($held -and $capture -ne $handle) -or (!$held -and $capture -eq $handle)){throw "Unexpected capture during $name"}
                $number=ReadNumber
                if($null -eq $number){throw "Volume lost its accessible slider during $name"}
                $seen.Add($number)
                Start-Sleep -Milliseconds 24
            } while($clock.ElapsedMilliseconds -lt 230)
            $proof.pointerSamples.Add(@{step=$name;held=$held;expected=@($min,$max);values=$seen.ToArray();captureHwnd=$capture.ToInt64();foreground=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)})
            if(@($seen | Select-Object -Skip 1 | Where-Object {$_ -lt $min -or $_ -gt $max}).Count){$fail.Add($name)}
            else{$proof.checks.Add($name)}
        }
        $held=$false
        try{
            CheckPhysicalInput 'starting the pointer test'
            Send-OwnedKey 0x23
            $null=Wait-For {(ReadNumber) -eq 100} 'known upper endpoint'
            PointerMessage $handle 0x201 $true $middle $y;$held=$true
            $null=Wait-For {([GpuiWindowKeys]::CaptureFor($handle,$player.Id) -eq $handle) -and ((ReadNumber) -eq 50)} 'track press at its physical midpoint'
            PointerMessage $handle 0x202 $false $middle $y;$held=$false
            $null=Wait-For {[GpuiWindowKeys]::CaptureFor($handle,$player.Id) -ne $handle} 'first release'
            $edge=[int]($middle+7*$scale)
            PointerMessage $handle 0x201 $true $edge $y;$held=$true
            $null=Wait-For {[GpuiWindowKeys]::CaptureFor($handle,$player.Id) -eq $handle} 'thumb capture'
            Observe 'Grabbing the thumb edge preserves its value' 50 50 $true
            PointerMessage $handle 0x202 $false $edge $y;$held=$false
            $null=Wait-For {[GpuiWindowKeys]::CaptureFor($handle,$player.Id) -ne $handle} 'thumb release'
            PointerMessage $handle 0x201 $true $quarter $y;$held=$true
            $null=Wait-For {[GpuiWindowKeys]::CaptureFor($handle,$player.Id) -eq $handle} 'second track press'
            Observe 'Track press moves the Volume immediately' 24 26 $true
            foreach($s in @(@('Upper sweep to zero',$low,0,0),@('Upper sweep to 100',$high,100,100),@('Return through intermediate value',$middle,50,50))){
                PointerMessage $handle 0x200 $true ([int]$s[1]) $above
                Observe $s[0] $s[2] $s[3] $true
            }
            PointerMessage $handle 0x202 $false $middle $above;$held=$false
            $null=Wait-For {[GpuiWindowKeys]::CaptureFor($handle,$player.Id) -ne $handle} 'capture released outside slider'
            PointerMessage $handle 0x200 $false $low $above
            Observe 'Released pointer leaves the committed center value' 50 50 $false
            Send-OwnedKey 0x27
            $null=Wait-For {(ReadNumber) -eq 55} 'keyboard increment after pointer release'
            $proof.checks.Add('Keyboard resumes from the committed volume')
        }finally{if($held){PointerMessage $handle 0x202 $false $middle $above}}
        if($fail.Count){throw "Failed volume gestures: $($fail -join ', ')"}
        return
    }
    $dwell=[GpuiWindowKeys]::MenuDwell()
    $proof.menuShowDelayMs=$dwell
    $proof.pointerMode=if($PostedPointer){'synthetic owned Win32 mouse move/leave (does not relocate physical cursor)'}else{'physical pointer verified over exposed, owned HWND'}
    $clock=[Diagnostics.Stopwatch]::StartNew()
    $origin=[GpuiWindowKeys]::PhysicalPointer()
    $last=@{}
    function PointAt([string]$name,[System.Windows.Automation.ControlType]$type){
        $node=Wait-For {Find-Control $name -Type $type -Enabled} "visible $name"
        $r=$node.Current.BoundingRectangle
        # Generated popups can publish UIA rows before their opening translation settles.
        $r=Wait-For {
            $rect=$node.Current.BoundingRectangle
            Start-Sleep -Milliseconds 25
            $confirm=$node.Current.BoundingRectangle
            if(!$confirm.IsEmpty -and $rect.Equals($confirm)){return $confirm}
        } "stable physical bounds for $name" 850
        if($r.IsEmpty -or ![double]::IsFinite($r.Left) -or ![double]::IsFinite($r.Top)){throw "Invalid accessible bounds for $name."}
        $x=[int]($r.Left+$r.Width/2);$y=[int]($r.Top+$r.Height/2)
        $previous=if($last.ContainsKey('hwnd')){$last.hwnd}else{[IntPtr]::Zero}
        $hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$x,$y)
        $expected=[GpuiWindowKeys]::PhysicalPanelAt($handle,$player.Id,$x,$y)
        if(!$PostedPointer -and ($expected -eq [IntPtr]::Zero -or $hit[0] -ne $expected.ToInt64())){
            $proof.coveredRow=@{row=$name;point=@($x,$y);expected=$expected.ToInt64();hit=$hit[0];hitPid=$hit[1]}
            throw "The physical point for $name should hit owned HWND $($expected.ToInt64()); HWND $($hit[0]) PID $($hit[1]) covers it."
        }
        if($expected -ne [IntPtr]::Zero -and ![GpuiWindowKeys]::MatchesOwnerBand($handle,$expected,$player.Id)){
            throw "The owned window for $name differs from its owner's topmost band."
        }
        $p=if($PostedPointer){[GpuiWindowKeys]::PostedHoverAt($handle,$player.Id,$previous,$x,$y)}else{[GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$y)}
        if($p -eq [IntPtr]::Zero){throw "Point for $name is obscured by an unrelated window."}
        $last.x=$x;$last.y=$y;$last.hwnd=$p;$last.bounds=$r;$last.row=$name
        if(!$PostedPointer){
            $physical=[GpuiWindowKeys]::PhysicalPointer()
            $hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$x,$y)
            if($physical[0] -ne $x -or $physical[1] -ne $y -or $hit[0] -ne $p.ToInt64()){throw "The physical cursor did not reach the owned $name row."}
        }
        $proof.pointerSamples.Add(@{row=$name;x=$x;y=$y;hwnd=$p.ToInt64();hitWindow=$hit[0];hitPid=$hit[1];physicalPosition=[GpuiWindowKeys]::PhysicalPointer();elapsedMs=$clock.ElapsedMilliseconds})
        return $p
    }
    function FindPanel([string]$name){Find-Control $name -Type $menu}
    function Wait-PointerPanel([string]$name) {
        Wait-For {
            $opened=FindPanel $name
            if(!$PostedPointer){
                $physical=[GpuiWindowKeys]::PhysicalPointer()
                $hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$physical[0],$physical[1])
                $inside=$last.bounds.Contains([double]$physical[0],[double]$physical[1])
                if(!$inside -or !$hit[2] -or (!$opened -and $hit[0] -ne $last.hwnd.ToInt64())){
                    $proof.dwellInterrupted=@{row=$last.row;target=@($last.x,$last.y);actual=$physical;rowScreen=$last.bounds.ToString();hitWindow=$hit[0];hitPid=$hit[1];foreground=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id);elapsedMs=$clock.ElapsedMilliseconds}
                    throw "The physical cursor at [$($physical -join ',')] hit HWND $($hit[0]) PID $($hit[1]) during the $name dwell; target row $($last.bounds)."
                }
            }
            $opened
        } "$name after deliberate pointer dwell" ([Math]::Max(2500,$dwell+1200))
    }
    try{
        $null=Invoke-Control 'Audio' $item
        Start-Sleep -Milliseconds 300
        $null=Wait-For {Find-Control 'Audio track' -Type $item -Enabled} 'first enabled Audio row'
        Send-OwnedKey 0x24 # Home selects the first Audio row.
        Send-OwnedKey 0x27
        $null=Wait-For {FindPanel 'Audio track'} 'Right opens Audio track from its selected row'
        Send-OwnedKey 0x25
        $null=Wait-For {(FindPanel 'Audio') -and !(FindPanel 'Audio track')} 'Left returns to the Audio parent'
        $proof.checks.Add('Home, Right and Left traverse the title Audio submenu')
        Start-Sleep -Milliseconds 270
        $node=Find-Control 'Audio track' -Type $item -Enabled
        $rect=$node.Current.BoundingRectangle
        $px=[int]($rect.Left+$rect.Width/2);$py=[int]($rect.Top+$rect.Height/2)
        PointerMessage $handle 0x201 $true $px $py
        PointerMessage $handle 0x202 $false $px $py
        $null=Wait-For {FindPanel 'Audio track'} 'targeted press opens Audio track'
        $proof.checks.Add('Pressing the Audio track row opens the submenu')
        Send-OwnedKey 0x1b;Send-OwnedKey 0x1b
        $null=Wait-For {!(FindPanel 'Audio track') -and !(FindPanel 'Audio')} 'keyboard and press checks dismissed'
        $null=Invoke-Control 'Audio' $item
        Start-Sleep -Milliseconds 300
        $null=PointAt 'Audio track' $item
        $null=Wait-PointerPanel 'Audio track'
        $proof.checks.Add('Pointer opens the Audio track child in the title menu')
        Send-OwnedKey 0x1b;Send-OwnedKey 0x1b
        $null=Wait-For {!(FindPanel 'Audio track') -and !(FindPanel 'Audio')} 'title menus closed'
        $null=Invoke-Control 'More options' $button
        Start-Sleep -Milliseconds 300
        $parent=PointAt 'Speed' $item
        $null=Wait-PointerPanel 'Speed'
        Start-Sleep -Milliseconds 300
        $before=@(Select-String -LiteralPath $trace -Pattern '^menu Some\(Speed\)$').Count
        PointerMessage $parent 0x201 $true $last.x $last.y
        PointerMessage $parent 0x202 $false $last.x $last.y
        Start-Sleep -Milliseconds 300
        if(!(FindPanel 'Speed') -or @(Select-String -LiteralPath $trace -Pattern '^menu Some\(Speed\)$').Count -ne $before){throw 'Clicking the active parent restarted or closed its already-open child.'}
        $proof.checks.Add('Clicking the active branch retains the existing Speed submenu')
        if($dwell -ge 160){
            $null=PointAt 'Advanced controls' $item
            Start-Sleep -Milliseconds ([Math]::Min(50,[Math]::Floor($dwell/5)))
        }
        $child=PointAt '1.5×' $item
        if($child -eq $parent -or $child -eq $handle){throw 'Expected two different owned popup windows.'}
        Start-Sleep -Milliseconds ($dwell+100)
        if(!(FindPanel 'Speed') -or (FindPanel 'Advanced controls')){throw 'Crossing into the nested pane replaced Speed with an abandoned sibling.'}
        $proof.checks.Add('Speed survives pointer travel into its owned child')
        $null=PointAt 'Advanced controls' $item
        $null=Wait-PointerPanel 'Advanced controls'
        Start-Sleep -Milliseconds 300
        $null=PointAt 'Original player tools (separate window)' $item
        $null=Wait-PointerPanel 'Original player tools (separate window)'
        Send-OwnedKey 0x25
        $null=Wait-For {!(FindPanel 'Original player tools (separate window)') -and (FindPanel 'Advanced controls')} 'Left returns one level'
        Send-OwnedKey 0x1b;Send-OwnedKey 0x1b
        $null=Wait-For {@([GpuiWindowKeys]::MenuWindows($handle,$player.Id)).Count -eq 0} 'owned panes dismissed'
        $proof.checks.Add('Deliberate branch change, nested hover, Left and Escape traverse the same cascade')
    }finally{
        if(!$PostedPointer -and $last.ContainsKey('x')){[GpuiWindowKeys]::RestorePhysicalPointer($last.x,$last.y,$origin[0],$origin[1])}
    }
}

function Test-Properties([string]$Title,[string]$Location,[switch]$Escape) {
    $ok=Wait-For {Find-Control 'OK' -Type ([System.Windows.Automation.ControlType]::Button) -Enabled} 'the themed Properties confirmation'
    $box=$ok.Current.BoundingRectangle
    if(!$root.Current.BoundingRectangle.Contains($box) -or $box.IsEmpty -or
       [GpuiWindowKeys]::FindDialog($handle,$player.Id) -ne [IntPtr]::Zero){throw 'Properties escaped the themed player surface.'}
    if($DialogSampler){
        Start-Sleep -Milliseconds 230
        $client=[GpuiWindowKeys]::ClientBox($handle)
        $caption=([System.Diagnostics.Process]::GetProcessById($player.Id)).MainWindowTitle
        $sample=Join-Path $folder 'properties.json';$image=Join-Path $folder 'properties.png'
        & $DialogSampler sample $player.Id $handle.ToInt64() $build.shell $caption ($client[2]-$client[0]) ($client[3]-$client[1]) $sample $image | Out-Null
        if($LASTEXITCODE -or !(Test-Path -LiteralPath $image)){throw 'Properties capture failed.'}
        $proof.propertiesImageSha256=(Get-FileHash -LiteralPath $image).Hash
    }
    $dialog=Wait-For {Find-Control $Title} 'the themed Properties title'
    $proof.propertiesFields=@($dialog.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        [System.Windows.Automation.Condition]::TrueCondition)|ForEach-Object {$_.Current.Name})
    $null=Wait-For {Find-Control $Location} 'the original path exposed by Properties'
    $null=Wait-For {Find-Control 'Location'} 'the themed Location field'
    Send-OwnedKey 0x09
    $null=Wait-For {(Find-Control 'OK' -Type ([System.Windows.Automation.ControlType]::Button)).Current.HasKeyboardFocus} 'keyboard focus inside Properties'
    if($Escape){Send-OwnedKey 0x1b}else{$null=Invoke-Control 'OK' -Type ([System.Windows.Automation.ControlType]::Button)}
    $null=Wait-For {!(Find-Control 'OK' -Type ([System.Windows.Automation.ControlType]::Button))} 'Properties dismissal'
    $proof.checks.Add("The themed $Title dialog shows the original path, holds keyboard focus and dismisses inside the player")
}

function Test-TransportFlyouts {
    $button=[System.Windows.Automation.ControlType]::Button
    $menuItem=[System.Windows.Automation.ControlType]::MenuItem
    $menuType=[System.Windows.Automation.ControlType]::Menu
    $radio=[System.Windows.Automation.ControlType]::RadioButton
    $traceId=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
    $scale=[GpuiWindowKeys]::GetDpiForWindow($handle)/96.0
    $proof.flyouts=[Collections.Generic.List[object]]::new()
    $proof.snapshots=[Collections.Generic.List[object]]::new()
    $proof.confirmedSelections=[Collections.Generic.List[object]]::new()
    $proof.flyoutInput=$FlyoutInput
    $proof.branchInputs=[Collections.Generic.List[object]]::new()
    $null=Wait-For {Select-String -LiteralPath $trace -SimpleMatch "video-ready $traceId" -Quiet} 'video readiness' 19000
    Send-OwnedKey 0x24
    $root=Wait-AccessiblePlayer 'More options'
    $null=Invoke-Control 'Pause' -Type $button
    $null=Wait-For {Find-Control 'Play' -Enabled -Type $button} 'paused fixture'
    $proof.checks.Add('Paused before selecting or measuring tracks')
    function Read-Choices {
        $condition=[System.Windows.Automation.PropertyCondition]::new(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,$radio)
        foreach($tree in $(Get-PlayerTrees)){
            foreach($item in $tree.FindAll([System.Windows.Automation.TreeScope]::Descendants,$condition)){
                try {
                    if($item.Current.ProcessId -eq $player.Id -and !$item.Current.IsOffscreen){ $item }
                } catch [System.Windows.Automation.ElementNotAvailableException] {}
            }
        }
    }
    function Check-Pair([string]$parent,[string]$child){
        Start-Sleep -Milliseconds 280
        $a=(Wait-For {Find-Control $parent -Type $menuType} "parent '$parent'").Current.BoundingRectangle
        $b=(Wait-For {Find-Control $child -Type $menuType} "child '$child'").Current.BoundingRectangle
        $ownerFrame=$root.Current.BoundingRectangle
        $work=[GpuiWindowKeys]::Work($handle)
        $tolerance=3*$scale
        $gap=[Math]::Min([Math]::Abs($a.Right-$b.Left),[Math]::Abs($a.Left-$b.Right))
        if($gap -gt 12*$scale -or $a.Top -gt $b.Bottom -or $b.Top -gt $a.Bottom){throw "Panels do not sit next to each other: $a and $b."}
        foreach($r in $a,$b) {
            if($r.Width -le 0 -or $r.Height -le 0 -or $r.Left -lt $work[0]-$tolerance -or
                $r.Top -lt $work[1]-$tolerance -or $r.Right -gt $work[2]+$tolerance -or $r.Bottom -gt $work[3]+$tolerance){throw "Menu outside monitor work area: $r. Work area: $work."}
        }
        $expected=@{'More options'=@(208,202);'Advanced controls'=@(308,36);'Languages and subtitles'=@(146,103)}
        foreach($pair in @(@($parent,$a),@($child,$b))){
            if(!$expected.ContainsKey($pair[0])){continue}
            $target=$expected[$pair[0]];$actual=$pair[1]
            if([Math]::Abs($actual.Width/$scale-$target[0]) -gt 1.5 -or [Math]::Abs($actual.Height/$scale-$target[1]) -gt 1.5){
                throw "Unexpected native-equivalent menu dimensions for $($pair[0]): $actual at $scale."
            }
        }
        $owned=@([GpuiWindowKeys]::MenuWindows($handle,$player.Id))
        if($owned.Count -lt 2){throw "Expected at least two visible player-owned menu windows. Got $($owned.Count)."}
        foreach($pane in $owned){
            if(![GpuiWindowKeys]::MatchesOwnerBand($handle,$pane,$player.Id)){throw "The owned $parent or $child popup has a different topmost band from the player."}
        }
        $proof.flyouts.Add([ordered]@{parent=$parent;child=$child;parentRect="$a";childRect="$b";ownerRect="$ownerFrame";
            work=$work;owned=@($owned|ForEach-Object {$_.ToInt64()});outsideClient=!$ownerFrame.Contains($a) -or !$ownerFrame.Contains($b)})
    }
    function Save-MenuWindows([string]$state) {
        Start-Sleep -Milliseconds 320
        $handles=@([GpuiWindowKeys]::MenuWindows($handle,$player.Id))
        if(!$handles.Count){throw "No visible owned menu windows for the $state capture."}
        $observed=@()
        foreach($paneHandle in $handles){
            $line=Get-Content -LiteralPath $trace | Where-Object {$_ -match ('^transport-popup \d+ hwnd '+$paneHandle.ToInt64().ToString('x')+' owner '+$handle.ToInt64().ToString('x')+'$')} | Select-Object -Last 1
            if(!$line){throw "Refusing an unrecorded menu HWND $paneHandle."}
            $depth=[int](($line -split ' ')[1])
            $box=[GpuiWindowKeys]::ClientBox($paneHandle)
            $w=$box[2]-$box[0];$h=$box[3]-$box[1]
            if($w -lt 8 -or $h -lt 8 -or $w -gt 4096 -or $h -gt 2160 -or $w*$h -gt 4000000){throw "Unexpected menu client $w x $h"}
            $shot=[IO.Directory]::CreateDirectory((Join-Path $folder "screens/$state-$depth")).FullName
            $temp=[IO.Directory]::CreateDirectory((Join-Path $shot 'capture')).FullName
            $start=[Diagnostics.ProcessStartInfo]::new($FrameTool)
            $start.CreateNoWindow=$true;$start.UseShellExecute=$false
            foreach($arg in $player.Id,$paneHandle.ToInt64(),$temp,$w,$h){$start.ArgumentList.Add([string]$arg)}
            $proc=[Diagnostics.Process]::Start($start)
            try{
                $image=Wait-For {
                    if($proc.HasExited -and $proc.ExitCode){
                        $detail=Join-Path $temp 'wgc-frames/error.txt'
                        $message=if(Test-Path -LiteralPath $detail){[IO.File]::ReadAllText($detail).Trim()}
                        $current=@([GpuiWindowKeys]::MenuWindows($handle,$player.Id))
                        $visible=$current -contains $paneHandle
                        $proof.captureFailure=[ordered]@{state=$state;depth=$depth;expectedHwnd=$paneHandle.ToInt64();
                            playerPid=$player.Id;visibleOwned=$visible;ownedHwnd=@($current|ForEach-Object {$_.ToInt64()});
                            expectedClient=$box;actualClient=if($visible){[GpuiWindowKeys]::ClientBox($paneHandle)};
                            foregroundOwned=[GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id);
                            exitCode=$proc.ExitCode;samplerError=$message}
                        throw "WGC sampler exited $($proc.ExitCode) for $state depth $depth (visible owned HWND=$visible): $message"
                    }
                    $files=@(Get-ChildItem -LiteralPath (Join-Path $temp 'wgc-frames') -File -Filter 'f*.bgra' -ErrorAction SilentlyContinue|
                         Where-Object {$_.Length -eq [int64]$w*$h*4}|Sort-Object Name)
                    if($files.Count){return $files[0]}
                } "a complete $state menu frame from HWND $paneHandle" 6000
                $after=[GpuiWindowKeys]::ClientBox($paneHandle)
                if(($box -join ',') -ne ($after -join ',') -or !([GpuiWindowKeys]::MenuWindows($handle,$player.Id) -contains $paneHandle)){throw 'The captured menu changed owner or bounds.'}
                $bytes=[IO.File]::ReadAllBytes($image.FullName)
                $bitmap=[Drawing.Bitmap]::new($w,$h,[Drawing.Imaging.PixelFormat]::Format32bppArgb)
                try{
                    $bits=$bitmap.LockBits([Drawing.Rectangle]::new(0,0,$w,$h),[Drawing.Imaging.ImageLockMode]::WriteOnly,[Drawing.Imaging.PixelFormat]::Format32bppArgb)
                    try{[Runtime.InteropServices.Marshal]::Copy($bytes,0,$bits.Scan0,$bytes.Length)}finally{$bitmap.UnlockBits($bits)}
                    $png=Join-Path $shot 'panel.png'
                    $bitmap.Save($png,[Drawing.Imaging.ImageFormat]::Png)
                }finally{$bitmap.Dispose()}
                $observed+=@([ordered]@{depth=$depth;hwnd=$paneHandle.ToInt64();pid=$player.Id;owner=$handle.ToInt64();screenClient=$box;png=$png;
                     pngSHA256=(Get-FileHash -LiteralPath $png).Hash;frameSHA256=(Get-FileHash -LiteralPath $image.FullName).Hash;
                     format='B8G8R8A8_UNORM WGC; SDR preview';sampler=(Get-FileHash -LiteralPath $FrameTool).Hash})
            }finally{
                # This short-lived capture helper normally follows the player until
                # its window closes. Stop only the sampler this invocation just created.
                if(!$proc.HasExited){$proc.Kill();$proc.WaitForExit()}
                $proc.Dispose()
                foreach($raw in @(Get-ChildItem -LiteralPath (Join-Path $temp 'wgc-frames') -File -Filter 'f*.bgra' -ErrorAction SilentlyContinue)){
                    if($raw.Name -match '^f\d+\.bgra$'){Remove-Item -LiteralPath $raw.FullName}
                }
            }
        }
        $proof.snapshots.Add([ordered]@{state=$state;panels=$observed})
    }

    function Open-TransportBranch([string]$Name,[string]$Parent,[scriptblock]$Ready) {
        # The UIA tree can expose menu names while Fluent reveal still clips a
        # row away. Require two stable, finite bounds from the same verified HWND.
        $condition=[System.Windows.Automation.AndCondition]::new(
            [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::NameProperty,$Name),
            [System.Windows.Automation.PropertyCondition]::new([System.Windows.Automation.AutomationElement]::ControlTypeProperty,$menuItem))
        $probe=@{previous='';rows=@()}
        try {
            $target=Wait-For {
                $seen=@()
                $owners=@([GpuiWindowKeys]::MenuWindows($handle,$player.Id))
                foreach($id in $owners){
                    try{
                        $tree=[System.Windows.Automation.AutomationElement]::FromHandle($id)
                        foreach($item in $tree.FindAll([System.Windows.Automation.TreeScope]::Descendants,$condition)){
                            $node=$item.Current;$r=$node.BoundingRectangle
                            $seen+=@([ordered]@{hwnd=$id.ToInt64();root="$($tree.Current.BoundingRectangle)";row="$r";enabled=$node.IsEnabled;offscreen=$node.IsOffscreen})
                            if(!$node.IsEnabled -or $node.IsOffscreen -or $r.IsEmpty -or $r.Width -lt 8 -or $r.Height -lt 8 -or
                               ![double]::IsFinite($r.Left) -or ![double]::IsFinite($r.Top) -or ![double]::IsFinite($r.Right) -or ![double]::IsFinite($r.Bottom)){continue}
                            $x=[int]($r.Left+$r.Width/2);$y=[int]($r.Top+$r.Height/2)
                            $panel=[GpuiWindowKeys]::PanelAt($handle,$player.Id,$x,$y)
                            if($id -ne $panel){continue}
                            $key="$id/$x/$y/$r"
                            $probe.rows=$seen
                            if($probe.previous -eq $key){return [pscustomobject]@{x=$x;y=$y;panel=$panel;bounds=$r;item=$item}}
                            $probe.previous=$key
                        }
                    }catch [System.Windows.Automation.ElementNotAvailableException] {}
                }
                $probe.rows=$seen
            } "stable HWND/finite UIA rectangle for '$Name'" 5000
        }catch{
            $proof.hoverBounds=$probe.rows
            throw
        }
        $x=$target.x;$y=$target.y;$panel=$target.panel
        $event=[ordered]@{row=$Name;window=(Read-OwnedWindow $panel);rowScreen=$target.bounds.ToString();action=$FlyoutInput}
        $proof.branchInputs.Add($event)
        if($FlyoutInput -eq 'UIA'){
            $action=$null
            if($target.item.TryGetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern,[ref]$action)){
                $event.pattern='ExpandCollapse'
                $event.before=$action.Current.ExpandCollapseState.ToString()
                if($event.before -eq 'Collapsed'){$action.Expand()}
                elseif($event.before -ne 'Expanded'){throw "Cannot expand the owned '$Name' row from $($event.before)."}
            }elseif($target.item.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern,[ref]$action)){
                $event.pattern='Invoke'
                $action.Invoke()
            }else{throw "Owned '$Name' row has no public UIA expansion or invocation action."}
            $null=Wait-For $Ready "child after owned $Name $($event.pattern)"
            Check-Pair $Parent $Name
            return
        }
        $old=[GpuiWindowKeys]::PhysicalPointer()
        if([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$y) -ne $panel){throw "The verified '$Name' row is not on top at $x,$y."}
        try {
            $null=Wait-For {
                if(& $Ready){return $true}
                $actual=[GpuiWindowKeys]::PhysicalPointer()
                $hit=[GpuiWindowKeys]::PointerHit($handle,$player.Id,$actual[0],$actual[1])
                if(!$target.bounds.Contains([double]$actual[0],[double]$actual[1]) -or $hit[0] -ne $panel.ToInt64()){
                    $event.dwellInterrupted=@{actual=$actual;hitWindow=$hit[0];hitPid=$hit[1]}
                    throw "The physical cursor at [$($actual -join ',')] left '$Name' ($($target.bounds)) and hit HWND $($hit[0]) PID $($hit[1]) during dwell."
                }
            } "child after uninterrupted physical hover on $Name"
            Check-Pair $Parent $Name
        } finally {[GpuiWindowKeys]::RestorePhysicalPointer($x,$y,$old[0],$old[1])}
    }
    function Open-Subtitles{
        $null=Invoke-Control 'Languages and subtitles' -Type $button
        $null=Invoke-Control 'Subtitles' -Type $menuItem
        $null=Wait-For {Find-Control 'Subtitles' -Type $menuType} 'subtitle submenu'
    }
    function Close-TransportMenu{
        for($i=0;$i -lt 5;$i++){
            if(!(Find-Control 'More options' -Type $menuType) -and !(Find-Control 'Languages and subtitles' -Type $menuType)){break}
            Send-OwnedKey 0x1b
            Start-Sleep -Milliseconds 65
        }
        $null=Wait-For {!(Find-Control 'More options' -Type $menuType) -and !(Find-Control 'Languages and subtitles' -Type $menuType) -and
            ![GpuiWindowKeys]::MenuWindows($handle,$player.Id).Length} 'all owned flyouts to close'
    }
    function Confirm-OpenSubtitle([string]$Name,[int]$PreviousAccepts) {
        $accepted='^command SubtitleTrack (-?\d+) accepted true$'
        $receipt=Wait-For {
            $events=@(Select-String -LiteralPath $trace -Pattern $accepted)
            if($events.Count -eq $PreviousAccepts+1){return $events[-1].Matches[0].Groups[1].Value}
        } "the engine's new native track ID for '$Name'"
        $prior=@(Select-String -LiteralPath $trace -Pattern '^menu Some\(SubtitleTracks\)$').Count
        Open-Subtitles
        $popup=Wait-For {
            $tree=Find-Control 'Subtitles' -Type $menuType
            if(!$tree){return}
            $r=$tree.Current.BoundingRectangle
            if($r.IsEmpty -or $r.Width -lt 8 -or ![double]::IsFinite($r.Top)){return}
            $id=[GpuiWindowKeys]::PanelAt($handle,$player.Id,[int]($r.Left+$r.Width/2),[int]($r.Top+$r.Height/2))
            if([GpuiWindowKeys]::MenuWindows($handle,$player.Id) -contains $id){return $id}
        } 'the reopened subtitle HWND'
        $null=Wait-For {
            if(!([GpuiWindowKeys]::MenuWindows($handle,$player.Id) -contains $popup)){throw 'The open track menu was replaced during acknowledgement.'}
            $row=Find-Control $Name -Enabled -Type $radio
            if(!$row -or !(Test-Selected $Name $true $radio)){return $false}
            $r=$row.Current.BoundingRectangle
            $box=[GpuiWindowKeys]::ClientBox($popup)
            !$r.IsEmpty -and $r.Width -gt 0 -and $r.Height -gt 0 -and $r.Left -ge $box[0]-2 -and
                $r.Top -ge $box[1]-2 -and $r.Right -le $box[2]+2 -and $r.Bottom -le $box[3]+2
        } "one continuously open menu to check and reveal '$Name'" 6500
        if(@(Select-String -LiteralPath $trace -Pattern '^menu Some\(SubtitleTracks\)$').Count -ne $prior+1){throw 'The subtitle menu was reopened during acknowledgement.'}
        $proof.confirmedSelections.Add([ordered]@{name=$Name;nativeId=[int]$receipt;popup=$popup.ToInt64();opens=1})
    }
    $null=Invoke-Control 'More options' -Type $button
    $null=Wait-For {Find-Control 'Properties' -Enabled -Type $menuItem} 'Properties'
    foreach($name in 'Equalizer','Speed','Cast to device','Video settings','Advanced controls') {
        $null=Wait-For {Find-Control $name -Type $menuItem} "More row '$name'"
    }
    Save-MenuWindows 'more'
    $cast=Find-Control 'Cast to device' -Type $menuItem
    $invoke=$null
    if($cast.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern,[ref]$invoke)){throw 'Unavailable cast advertises Invoke.'}
    Open-TransportBranch 'Advanced controls' 'More options' {
        Find-Control 'Original player tools (separate window)' -Type $menuItem
    }
    $null=Invoke-Control 'Original player tools (separate window)' -Type $menuItem
    foreach($name in 'VLC tools','MPC-HC tools') {$null=Wait-For {Find-Control $name -Type $menuItem} $name}
    Check-Pair 'Advanced controls' 'Original player tools (separate window)'
    Save-MenuWindows 'original-tools'
    Close-TransportMenu
    $proof.checks.Add('More exposes actual commands, disabled cast and both nested original-tool choices')
    $null=Invoke-Control 'Languages and subtitles' -Type $button
    $null=Wait-For {Find-Control 'Open subtitle file…' -Enabled -Type $menuItem} 'subtitle file choice'
    Open-TransportBranch 'Audio track' 'Languages and subtitles' { @(Read-Choices).Count -ge 3 }
    $audio=@(Read-Choices|ForEach-Object {$_.Current.Name})
    foreach($label in 'English','French','Commentary'){if(!($audio -match $label)){throw "Missing $label audio track: $audio"}}
    $proof.checks.Add("$FlyoutInput input opened Audio track with all three fixture stream names")
    Send-OwnedKey 0x25
    Send-OwnedKey 0x24
    Send-OwnedKey 0x28
    Send-OwnedKey 0x27
    $null=Wait-For {Find-Control 'Subtitles' -Type $menuType} 'Right arrow to open subtitle tracks'
    Check-Pair 'Languages and subtitles' 'Subtitles'
    Save-MenuWindows 'subtitles'
    $saved=Wait-For { @(Read-Choices|Where-Object {Test-Selected $_.Current.Name $true $radio}) | Select-Object -First 1 } 'original checked subtitle'
    $savedName=$saved.Current.Name
    Send-OwnedKey 0x23
    $last=Wait-For { @(Read-Choices|Where-Object {$_.Current.Name -match 'Vietnamese 80'}) | Select-Object -First 1 } 'last fixture track visible after End'
    $lastName=$last.Current.Name
    Save-MenuWindows 'subtitle-80'
    $rect=$last.Current.BoundingRectangle
    $panel=(Find-Control 'Subtitles' -Type $menuType).Current.BoundingRectangle
    if($rect.Height -le 0 -or $rect.Top -lt $panel.Top-2 -or $rect.Bottom -gt $panel.Bottom+2){throw "Last track was not scrolled inside the menu: $rect in $panel."}
    $before=@(Select-String -LiteralPath $trace -Pattern '^command SubtitleTrack -?\d+ accepted true$').Count
    Send-OwnedKey 0x0d
    $null=Wait-For {!(Find-Control 'Subtitles' -Type $menuType)} 'selection to dismiss the hierarchy'
    Confirm-OpenSubtitle $lastName $before
    $proof.checks.Add("End and Enter selected [$lastName]. A fresh engine list confirmed and revealed it.")
    Send-OwnedKey 0x24
    $null=Wait-For {Find-Control $savedName -Type $radio -Enabled} 'original selection after Home'
    $null=Invoke-Control $savedName -Type $radio
    $null=Wait-For {!(Find-Control 'Subtitles' -Type $menuType)} 'restored selection to dismiss the hierarchy'
    Confirm-OpenSubtitle $savedName ($before+1)
    Close-TransportMenu
    $null=Wait-For {Find-Control 'Play' -Enabled -Type $button} 'still-paused transport'
    $proof.checks.Add("Restored [$savedName], closed every flyout and preserved paused playback")

    # The ordinary cleanup below posts Close to the primary window and requires
    # a natural exit. Exercise it while a second HWND is painting the same view.
    $null=Invoke-Control 'More options' -Type $button
    $null=Wait-For {Find-Control 'Properties' -Enabled -Type $menuItem} 'More before owner close'
    $popup=Wait-For {
        $owned=@([GpuiWindowKeys]::MenuWindows($handle,$player.Id))
        if($owned.Count -eq 1){$owned[0]}
    } 'one visible owned popup before owner close'
    $proof.closeWithMenuWindow=Read-OwnedWindow $popup
    $proof.checks.Add('More was open in its own window when closing the player')
}

function Test-HiddenPlaybackChrome([string]$TraceState,[bool]$Transport,[bool]$Bar,[bool]$Collapsed,[bool]$Heading){
    return $TraceState -match '^chrome eligible true .* hidden true$' -and
        !$Transport -and !$Bar -and !$Collapsed -and !$Heading
}

function Test-Menus {
    $button=[System.Windows.Automation.ControlType]::Button
    $menuItem=[System.Windows.Automation.ControlType]::MenuItem
    $scale=[GpuiWindowKeys]::GetDpiForWindow($handle)/96.0
    $traceId=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
    $null=Wait-For { Select-String -LiteralPath $trace -SimpleMatch "video-ready $traceId" -Quiet } 'video readiness' 19000
    Send-OwnedKey 0x24
    $root=Wait-AccessiblePlayer 'More options'
    $proof.idleChrome=[Collections.Generic.List[object]]::new()
    foreach($widthDip in 390,1280,920){
        Set-Client ([int]($widthDip*$scale)) ([int](560*$scale))
        Send-OwnedKey 0x24
        $null=Wait-For {Find-Control 'Pause' -Enabled -Type $button} "playing transport at $widthDip DIP"
        $windowBounds=$root.Current.BoundingRectangle
        # Using a menu or transport command can keep keyboard focus on the
        # controls. Click inside the picture before testing pointer idle.
        $x=[int]($windowBounds.X+$windowBounds.Width/2)
        $y=[int]($windowBounds.Y+$windowBounds.Height/2)
        if(![GpuiWindowKeys]::OwnedMouse($handle,$handle,$player.Id,0x200,$false,$x,$y)){throw 'Owned picture hover failed.'}
        if(![GpuiWindowKeys]::OwnedMouse($handle,$handle,$player.Id,0x201,$true,$x,$y)){throw 'Owned picture press failed.'}
        if(![GpuiWindowKeys]::OwnedMouse($handle,$handle,$player.Id,0x202,$false,$x,$y)){throw 'Owned picture release failed.'}
        $state=[ordered]@{widthDip=$widthDip;trace='';transport=$true;bar=$true;collapsed=$true;heading=$true}
        $proof.idleChrome.Add($state)
        $null=Wait-For {
            $state.trace=(Select-String -LiteralPath $trace -Pattern '^chrome ' | Select-Object -Last 1).Line
            if($state.trace -notmatch ' hidden true$'){return $false}
            $state.transport=[bool](Find-Control 'Playback position')
            $state.bar=[bool](Find-Control 'Playback menu bar' -Type ([System.Windows.Automation.ControlType]::MenuBar))
            $state.collapsed=[bool](Find-Control 'Menus' -Type $button)
            $state.heading=$false
            foreach($name in 'Media','Playback','Audio','Video','Subtitle','View'){
                if(Find-Control $name -Type $menuItem){$state.heading=$true;break}
            }
            Test-HiddenPlaybackChrome $state.trace $state.transport $state.bar $state.collapsed $state.heading
        } "zero opacity with both title and transport absent at $widthDip DIP" 14000
        Send-OwnedKey 0x24
        $null=Wait-For {Find-Control 'Playback position' -Enabled} "revealed timeline at $widthDip DIP"
        $null=Invoke-Control 'Pause' $button
        $null=Wait-For {Find-Control 'Play' -Enabled -Type $button} "paused transport at $widthDip DIP"
        if($widthDip -eq 390){
            $null=Invoke-Control 'Menus' $button
            foreach($name in 'Media','Playback','Audio','Video','Subtitle','View'){
                $null=Wait-For {Find-Control $name -Type $menuItem} "revealed compact $name group"
            }
        }else{
            Assert-MenuBar
            $null=Invoke-Control 'View' $menuItem
            $null=Wait-For {Find-Control 'Tools' -Type $menuItem} "revealed View menu at $widthDip DIP"
        }
        Send-OwnedKey 0x1b
        $null=Wait-For {!(Find-Control 'Tools' -Type $menuItem) -and !(Find-Control 'Now playing' -Type $menuItem) -and ![GpuiWindowKeys]::MenuWindows($handle,$player.Id).Length} 'menu dismissal after reveal'
        $proof.checks.Add("Playing at $widthDip DIP hides the title and transport at rest. Both return and pause and menu commands work.")
        if($widthDip -ne 920){$null=Invoke-Control 'Play' $button}
    }
    function Focused([string]$Name) {
        if(![GpuiWindowKeys]::IsOwnedForeground($handle,$player.Id)){
            throw 'The owned player lost foreground during the keyboard focus check.'
        }
        $element=Find-Control $Name -Enabled -Type $menuItem
        $element -and $element.Current.HasKeyboardFocus
    }
    if($TitleMotion){$proof.titleSwitches=@()}
    function Switch-TestHeading([string]$Name,[string]$Case,[switch]$Keyboard) {
        if(!$Keyboard){
            $r=(Find-Control $Name -Type $menuItem).Current.BoundingRectangle
            $x=[int]($r.X+$r.Width/2)
            $y=[int]($r.Y+$r.Height/2)
        }
        if($TitleMotion){
            Mark-LibraryCapture "$Case-before"
            $before=[Diagnostics.Stopwatch]::GetTimestamp()
        }
        if($Keyboard){
            Send-OwnedKey 0x27
        }elseif(![GpuiWindowKeys]::Hover($handle,$player.Id,$x,$y)){
            throw "Owned hover failed for $Name."
        }
        if(!$TitleMotion){return}
        $after=[Diagnostics.Stopwatch]::GetTimestamp()
        $menuType=[System.Windows.Automation.ControlType]::Menu
        $null=Wait-For {Find-Control $Name -Type $menuType} "visible $Name root"
        Wait-LibraryCapture
        $popup=(Find-Control $Name -Type $menuType).Current.BoundingRectangle
        $client=$root.Current.BoundingRectangle
        $proof.titleSwitches += [ordered]@{
            case=$Case; target=$Name; before=$before; after=$after
            input=if($Keyboard){'owned WM_KEYDOWN/UP'}else{'owned WM_MOUSEMOVE'}
            popup=@([int]($popup.Left-$client.Left),[int]($popup.Top-$client.Top),
                    [int]$popup.Width,[int]$popup.Height)
        }
        Mark-LibraryCapture "$Case-settled"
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
    # Dismissing a title popup may restore its invoking heading. In that
    # state F10 exits menu mode. Check Escape returns focus first so this
    # test starts outside the bar and F10 has exactly one expected action.
    $names=@('Media','Playback','Audio','Video','Subtitle','View')
    $proof.focusedHeadingAfterDismiss=@($names | Where-Object {Focused $_})
    if($proof.focusedHeadingAfterDismiss.Count){
        Send-OwnedKey 0x1b
        $null=Wait-For { !@($names | Where-Object {Focused $_}).Count } 'Escape to leave the title bar before F10'
    }
    Send-OwnedKey 0x79 # F10
    $null=Wait-For { Focused 'Media' } 'F10 focuses the first menu heading'
    $tipNames=@('M','P','A','V','S','W'); $tipWidths=@(19,15,16,16,15,20)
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
    Switch-TestHeading 'Audio' 'audio-hover'
    $null=Wait-For {Find-Control 'Increase volume' -Type $menuItem} 'hover switching from View to Audio'
    Switch-TestHeading 'Playback' 'playback-hover'
    $null=Wait-For {Find-Control 'Go to time…' -Type $menuItem} 'hover switching from Audio to Playback'
    Send-OwnedKey 0x24 # Home selects the first enabled Playback command
    Switch-TestHeading 'Audio' 'audio-key' -Keyboard # Right from a leaf opens the adjacent Audio menu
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
    Mark-LibraryCapture 'compact-tools-open'
    $openClock=[Diagnostics.Stopwatch]::StartNew()
    $null=Invoke-Control 'Tools' $menuItem
    $item=Wait-For {Find-Control 'Media properties' -Type $menuItem} 'compact Tools panel'
    $proof.compactTools=[ordered]@{firstRow=$item.Current.BoundingRectangle.ToString();firstMs=$openClock.ElapsedMilliseconds}
    $state=@{geometry='';since=0}
    $null=Wait-For {
        $panel=Find-Control 'Tools' -Type ([System.Windows.Automation.ControlType]::Menu)
        $row=Find-Control 'Media properties' -Type $menuItem
        if(!$panel -or !$row){return $false}
        $client=$root.Current.BoundingRectangle
        $bounds=$panel.Current.BoundingRectangle
        $line=$row.Current.BoundingRectangle
        $proof.compactTools.client=$client.ToString()
        $proof.compactTools.panel=$bounds.ToString()
        $proof.compactTools.row=$line.ToString()
        $proof.compactTools.elapsedMs=$openClock.ElapsedMilliseconds
        if($bounds.IsEmpty -or $line.IsEmpty -or !$client.Contains($bounds) -or !$bounds.Contains($line)){
            $state.geometry=''
            return $false
        }
        $current="$bounds|$line"
        if($current -ne $state.geometry){
            $state.geometry=$current
            $state.since=$openClock.ElapsedMilliseconds
            return $false
        }
        return $openClock.ElapsedMilliseconds-$state.since -ge 55 -and
            (![GpuiWindowKeys]::ClientAnimations() -or $openClock.ElapsedMilliseconds -ge 250)
    } 'the complete compact Tools panel and row to settle inside the client' 2000
    Mark-LibraryCapture 'compact-tools-settled'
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

function Read-LibraryRender {
    $row=(Select-String -LiteralPath $trace -Pattern '^library-render ' | Select-Object -Last 1).Line
    if($row -match '^library-render seq=(\d+) revision=(\d+) root=(\S+) cards=(\S*)$'){
        return [ordered]@{sequence=[long]$Matches[1];revision=[long]$Matches[2];root=$Matches[3];cards=@($Matches[4] -split ',')}
    }
}

function Wait-PlaylistName([string]$Expected) {
    # Windows translates ordinary keydown into later WM_CHAR messages. Wait
    # for those edits before posting Enter or invoking Create through UIA.
    $null=Wait-For {
        try{
            $field=Find-Control 'Create a new playlist' -Type ([System.Windows.Automation.ControlType]::Edit)
            $pattern=$null
            $field -and $field.TryGetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern,[ref]$pattern) -and
                $pattern.Current.Value -ieq $Expected
        }catch [System.Windows.Automation.ElementNotAvailableException]{$false}
    } "the playlist editor to contain $Expected"
}

function Test-LibraryQueueFailure {
    $proof.queueFailureDriver=$true
    $baseline=(Get-FileHash -LiteralPath $libraryFile).Hash
    $proof.queueOriginalSha256=$baseline
    $capacity='The play queue can contain up to 10,000 items. 1 slot available. Select fewer items or free space and try again.'
    $save='Could not save the play queue. The queue is unchanged. Check profile access and try again.'
    function Confirm-Retained([string]$Message){
        $null=Wait-For {Find-Control $Message} "the rejection alert ($Message)"
        Send-OwnedKey 0x1b
        $null=Wait-For {
            !(Find-Control $Message) -and (Test-Selected 'Select Zulu' $true $checkbox) -and
                (Test-Selected 'Select Alpha' $true $checkbox)
        } 'the same two checked cards after error dismissal'
        if((Get-FileHash -LiteralPath $libraryFile).Hash -ne $baseline){throw 'An unsuccessful queue edit changed the private profile.'}
    }
    $null=Invoke-Control 'Add to' $button
    $null=Invoke-Control 'Play queue' ([System.Windows.Automation.ControlType]::MenuItem)
    Confirm-Retained $capacity
    Save-LibraryState 'over-capacity-selection-retained'
    $proof.checks.Add('A 9,999-entry queue reports its one free slot and retains both selected cards.')
    # Zulu can be promoted without a new slot, leaving the last slot for
    # Alpha. Deny replacement only on the disposable, verified test file.
    $blocked=[IO.File]::Open($libraryFile,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
    try{
        $null=Invoke-Control 'Play next' $button
        Confirm-Retained $save
        Save-LibraryState 'failed-save-selection-retained'
    }finally{$blocked.Dispose()}
    $proof.checks.Add('Denying replacement preserves the original bytes and both selections for retry.')
    $zulu="Q`t$video\Zulu.mp4";$alpha="Q`t$video\Alpha.mp4"
    $null=Invoke-Control 'Play next' $button
    $null=Wait-For {!(Find-Control 'Select all') -and (Test-Selected 'Select Alpha' $false $checkbox)} 'the saved selection to clear'
    $rows=@((Read-ProfileText $libraryFile) -split '\r?\n' | Where-Object { $_ -like "Q`t*" })
    if($rows.Count -ne 10000 -or $rows[0] -cne $zulu -or $rows[1] -cne $alpha){throw 'Retry failed to promote Zulu and insert Alpha in descending order.'}
    $null=Invoke-Control 'Select Alpha' $checkbox
    $null=Wait-For {Test-Selected 'Select Alpha' $true $checkbox} 'a fresh Alpha selection'
    $null=Invoke-Control 'Play next' $button
    $null=Wait-For {!(Find-Control 'Select all') -and (Test-Selected 'Select Alpha' $false $checkbox)} 'full queue promotion'
    $rows=@((Read-ProfileText $libraryFile) -split '\r?\n' | Where-Object { $_ -like "Q`t*" })
    if($rows.Count -ne 10000 -or $rows[0] -cne $alpha -or $rows[1] -cne $zulu -or
        @($rows | Where-Object {$_ -ceq "Q`t$secondVideo\Bravo.mp4"}).Count -ne 9998){
        throw 'Promotion at full capacity lost a duplicate queue slot or added an extra copy.'
    }
    $proof.queueSavedSha256=(Get-FileHash -LiteralPath $libraryFile).Hash
    $proof.checks.Add('Retry fills the queue exactly. Promoting Alpha uses no additional slot and preserves all 9,998 Bravo copies.')
}

function Save-LibraryState([string]$Action){
    $state=[ordered]@{
        action=$Action;timestamp=[Diagnostics.Stopwatch]::GetTimestamp()
        foregroundPid=[GpuiWindowKeys]::ForegroundPid();pointer=[GpuiWindowKeys]::PhysicalPointer()
        render=Read-LibraryRender
        controls=@(foreach($tree in Get-PlayerTrees){
            try{
                foreach($element in $tree.FindAll([System.Windows.Automation.TreeScope]::Descendants,[System.Windows.Automation.Condition]::TrueCondition)){
                    try{
                        $node=$element.Current
                        if($node.ProcessId -ne $player.Id -or ($node.Name -notmatch 'Alpha|Bravo|Zulu|Videos A|Videos B|folder|Sort by' -and !$node.HasKeyboardFocus)){continue}
                        $toggle=$null
                        $checked=if($node.ControlType -eq [System.Windows.Automation.ControlType]::CheckBox -and
                            $element.TryGetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern,[ref]$toggle)){
                            $toggle.Current.ToggleState.ToString()
                        }
                        [ordered]@{name=$node.Name;role=$node.ControlType.ProgrammaticName;runtimeId=@($element.GetRuntimeId())
                            bounds=$node.BoundingRectangle.ToString();focus=$node.HasKeyboardFocus
                            enabled=$node.IsEnabled;offscreen=$node.IsOffscreen;checked=$checked}
                    }catch [System.Windows.Automation.ElementNotAvailableException]{[ordered]@{expired=$true}}
                }
            }catch [System.Windows.Automation.ElementNotAvailableException]{[ordered]@{expiredTree=$true}}
        })
    }
    $proof.libraryActions.Add($state)
    $state | ConvertTo-Json -Depth 8 -Compress | Add-Content -LiteralPath (Join-Path $folder 'library-actions.jsonl')
}

function Test-Library {
    Set-Client 1440 980
    $proof.libraryActions=[Collections.Generic.List[object]]::new()
    $proof.libraryInput=$LibraryInput
    $proof.priorTopmost=[GpuiWindowKeys]::PinForPointer($handle,$player.Id)
    $libraryBox=[GpuiWindowKeys]::PhysicalBox($handle,$player.Id,$false)
    $origin=[GpuiWindowKeys]::PhysicalPointer()
    $px=$libraryBox[0]+18
    $py=$libraryBox[1]+68
    if([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$px,$py) -ne $handle){throw 'Cannot park the pointer inside the owned library.'}
    $proof.libraryPointer=[ordered]@{origin=$origin;x=$px;y=$py}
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

    $checkbox=[System.Windows.Automation.ControlType]::CheckBox
    $button=[System.Windows.Automation.ControlType]::Button
    try{
        Save-LibraryState 'sorted'
        $null=Invoke-Control 'Video folders' ([System.Windows.Automation.ControlType]::TabItem)
        $before=Wait-For {
            $render=Read-LibraryRender
            if($render.root -eq 'all' -and (Find-Control 'All folders' -Enabled -Type $button)){return $render}
        } 'the all-folders revision'
        Save-LibraryState 'folder-view'
        $null=Invoke-Control 'All folders' $button
        # A folder menu is a single-selection group. Assert the role and
        # prior selection before selecting Videos A, then require both the
        # new rendered revision and dismissal of the former radio row.
        $radio=[System.Windows.Automation.ControlType]::RadioButton
        $all=Wait-For {Find-Control 'All folders' -Enabled -Type $radio} 'initial folder selection'
        $row=Wait-For {Find-Control $video -Enabled -Type $radio} 'available folder choice'
        $pattern=[System.Windows.Automation.SelectionItemPattern]::Pattern
        if(!$all.GetCurrentPattern($pattern).Current.IsSelected -or $row.GetCurrentPattern($pattern).Current.IsSelected){throw 'Incorrect initial folder selection'}
        $null=Wait-For {Find-Control $video -Enabled -Type ([System.Windows.Automation.ControlType]::RadioButton)} 'the saved Videos A menu row'
        Save-LibraryState 'folder-menu'
        $null=Invoke-Control $video ([System.Windows.Automation.ControlType]::RadioButton)
        $null=Wait-For {
            $render=Read-LibraryRender
            $render.sequence -gt $before.sequence -and $render.revision -gt $before.revision -and
                $render.root -match '^\d+$' -and $render.cards.Count -eq 2 -and
                (Find-Control ([IO.Path]::GetFileName($video)) -Enabled -Type $button) -and
                !(Find-Control $video -Type ([System.Windows.Automation.ControlType]::RadioButton))
        } 'a newer rendered folder revision for Videos A with exactly two cards'
        Save-LibraryState 'folder-selected'
        $zuluBox=Wait-For {
            if((Test-Selected 'Select Alpha' $false $checkbox) -and (Test-Selected 'Select Zulu' $false $checkbox)){
                Find-Control 'Select Zulu' -Enabled -Type $checkbox
            }
        } 'Alpha and Zulu unchecked in the new revision'
        if((Find-Control 'Bravo') -or (Find-Control 'Select Bravo')){throw 'Folder selection leaked a video from a different folder.'}
        $r=$zuluBox.Current.BoundingRectangle
        $x=[int]($r.Left+$r.Width/2);$y=[int]($r.Top+$r.Height/2)
        $pointer=[GpuiWindowKeys]::PhysicalPointer()
        if($pointer[0] -ne $px -or $pointer[1] -ne $py){throw 'The pointer moved during the folder transition.'}
        if($LibraryInput -eq 'Moved'){
            if([GpuiWindowKeys]::HoverOwnedAt($handle,$player.Id,$x,$y) -ne $handle){throw 'Zulu hover did not reach the owned window.'}
            $proof.libraryPointer.x=$x
            $proof.libraryPointer.y=$y
        }elseif($LibraryInput -eq 'Refocus'){
            (Find-Control 'Search this page' -Enabled).SetFocus()
            $null=Wait-For { (Find-Control 'Search this page' -Enabled).Current.HasKeyboardFocus } 'focus to leave the folder toolbar for Search'
            Save-LibraryState 'search-focused'
            $zuluBox=Find-Control 'Select Zulu' -Enabled -Type $checkbox
            $zuluBox.SetFocus()
            $null=Wait-For { (Find-Control 'Select Zulu' -Enabled -Type $checkbox).Current.HasKeyboardFocus } 'focus to return to Select Zulu'
        }
        Save-LibraryState 'before-zulu-toggle'
        Mark-LibraryCapture 'video-selection'
        if($LibraryInput -eq 'Physical'){
            if(![GpuiWindowKeys]::ClickOwnedControl($handle,$player.Id,$x,$y,1)){throw 'Physical Zulu click failed the ownership or hit test.'}
        }else{
            $null=Invoke-Control 'Select Zulu' $checkbox
        }
        $null=Wait-For { (Test-Selected 'Select Zulu' $true $checkbox) -and (Test-Selected 'Select Alpha' $false $checkbox) } 'only Zulu selected after one toggle'
        Save-LibraryState 'zulu-selected'
    }catch{
        Save-LibraryState 'folder-action-failed'
        throw
    }
    $null=Wait-For {Find-Control 'Select all' -Enabled} 'the selected Video toolbar'
    Wait-LibraryCapture
    $null=Invoke-Control 'Select all'
    $null=Wait-For { (Test-Selected 'Select Zulu' $true) -and (Test-Selected 'Select Alpha' $true) } 'all visible videos selected'
    if($LibraryQueueFailure){Test-LibraryQueueFailure;return}
    $null=Invoke-Control 'Clear selection'
    $null=Wait-For {
        (Test-Selected 'Select Zulu' $false) -and (Test-Selected 'Select Alpha' $false) -and !(Find-Control 'Play next')
    } 'the cleared selection'
    $null=Invoke-Control 'Select Alpha'
    $null=Wait-For { Test-Selected 'Select Alpha' $true } 'the selected Alpha checkbox'
    $null=Invoke-Control 'Properties'
    Test-Properties 'Properties' "$video\Alpha.mp4" -Escape
    $null=Invoke-Control 'Play next'
    $null=Wait-For { Test-ProfileRecord "Q`t$video\Alpha.mp4" } 'queue write'
    $null=Invoke-Control 'Select Zulu'
    $null=Wait-For { Test-Selected 'Select Zulu' $true } 'the reselected Zulu checkbox'
    $null=Invoke-Control 'Add to'
    $null=Invoke-Control 'Play queue' ([System.Windows.Automation.ControlType]::MenuItem)
    $null=Wait-For { Test-ProfileRecord "Q`t$video\Zulu.mp4" } 'additional queue write'
    $savedQueue=@((Read-ProfileText $libraryFile) -split '\r?\n' | Where-Object {$_ -like "Q`t*"})
    if(($savedQueue -join "`n") -cne (@("Q`t$video\Alpha.mp4","Q`t$video\Zulu.mp4") -join "`n")){
        throw 'Expected one Alpha and one Zulu in that order after selection and retry.'
    }
    $proof.checks.Add('Folder filter, selection, clear, Play next and Add to queue update the view and profile')

    $null=Invoke-Control 'Play queue'
    $null=Wait-For {Find-Control 'Alpha' -Enabled} 'queued Alpha'
    $null=Wait-For {Find-Control 'Zulu' -Enabled} 'queued Zulu'
    $null=Invoke-Control 'Save as playlist'
    $null=Wait-For {Find-Control 'Create' -Enabled} 'playlist name prompt'
    $nameField=Wait-For {Find-Control 'Create a new playlist' -Type ([System.Windows.Automation.ControlType]::Edit)} 'the playlist name edit'
    $nameField.SetFocus()
    foreach($key in [char[]]'regression'){Send-OwnedKey ([uint32][char]::ToUpperInvariant($key))}
    Wait-PlaylistName 'regression'
    Send-OwnedKey 0x0d
    $null=Wait-For {Find-Control 'Play playlist' -Enabled} 'play saved playlist'
    $list=Wait-For {
        Get-ChildItem -LiteralPath "$profile/userdata/playlists" -Filter '*.m3u8' -ErrorAction SilentlyContinue |
            Where-Object {
                $text=Read-ProfileText $_.FullName
                $_.BaseName -ieq 'regression' -and $text -match 'Alpha\.mp4' -and $text -match 'Zulu\.mp4'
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
    Wait-PlaylistName 'empty'
    $null=Invoke-Control 'Create'
    $null=Wait-For {Find-Control 'This playlist is empty. Add files to get started.'} 'empty playlist guidance'
    if((Find-Control 'Play playlist') -or (Find-Control 'Add to play queue')){
        throw 'An empty playlist offers a playback action.'
    }
    $before=(Get-FileHash -LiteralPath "$profile/userdata/playlists/empty.m3u8").Hash
    $null=Invoke-Control 'Add files'
    $dialog=Wait-For {
        $dialogWindow=[GpuiWindowKeys]::FindDialog($handle,$player.Id)
        if($dialogWindow -ne [IntPtr]::Zero){$dialogWindow}
    } 'the owned playlist file picker'
    if(![GpuiWindowKeys]::Close($dialog,$player.Id)){throw 'Could not cancel the owned file picker.'}
    $null=Wait-For { [GpuiWindowKeys]::FindDialog($handle,$player.Id) -eq [IntPtr]::Zero } 'the canceled file picker'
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
    $keptQueue=@((Read-ProfileText $libraryFile) -split '\r?\n' | Where-Object {$_ -like "Q`t*"})
    if(($keptQueue -join "`n") -cne ($expected -join "`n")){throw 'Disabling recent history changed the play queue.'}
    $null=Invoke-Control 'Remember recent media'
    $null=Wait-For {Test-ProfileRecord "H`t1"} 'restored history setting'
    $proof.checks.Add('Recent history can be cleared, disabled and reenabled')

    $null=Invoke-Control 'Add video folder'
    $dialog=Wait-For {
        $dialogWindow=[GpuiWindowKeys]::FindDialog($handle,$player.Id)
        if($dialogWindow -ne [IntPtr]::Zero){$dialogWindow}
    } 'the owned Add folder picker'
    if(![GpuiWindowKeys]::Close($dialog,$player.Id)){
        throw 'Could not cancel the owned folder picker.'
    }
    $null=Wait-For { [GpuiWindowKeys]::FindDialog($handle,$player.Id) -eq [IntPtr]::Zero } 'the canceled folder picker'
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
        if($LibraryTheme){
            $themeValue=if($LibraryTheme -eq 'Light'){'1'}else{'0'}
            [IO.File]::WriteAllText((Join-Path $userdata 'theme.txt'),$themeValue)
        }
        foreach($leaf in 'Alpha.mp4','Zulu.mp4'){Copy-Item -LiteralPath $Fixture -Destination (Join-Path $video $leaf)}
        if($LibraryMenus){
            $playlists=[IO.Directory]::CreateDirectory((Join-Path $userdata 'playlists')).FullName
            [IO.File]::WriteAllLines((Join-Path $playlists 'Menu sample.m3u8'),[string[]]@('#EXTM3U',(Join-Path $video 'Alpha.mp4')))
        }
        Copy-Item -LiteralPath $Fixture -Destination (Join-Path $secondVideo 'Bravo.mp4')
        @("D`t$video","D`t$secondVideo","R`t$Fixture","H`t1")|Set-Content -LiteralPath $libraryFile -Encoding utf8
        if($LibraryQueueFailure){
            (@("Q`t$secondVideo\Bravo.mp4") * 9998 + @("Q`t$video\Zulu.mp4")) | Add-Content -LiteralPath $libraryFile -Encoding utf8
        }
    }
    $arguments=@('--backend',$backend,'--trace',$trace,'--profile-root',$profile)
    if($BugReports -and $backend -eq 'vlc'){
        $failedWorker=Join-Path $folder 'unlaunchable-test-worker.exe'
        [IO.File]::WriteAllText($failedWorker,'Deliberately invalid private test image.')
        $arguments+=@('--worker',$failedWorker)
    }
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
        if($FrameTool -and !$Flyouts){
            'label,qpc'|Set-Content -LiteralPath "$folder/capture-marks.csv"
            $frame=[Diagnostics.ProcessStartInfo]::new($FrameTool)
            $frame.UseShellExecute=$false
            $frame.CreateNoWindow=$true
            foreach($arg in @($player.Id,$handle.ToInt64(),$folder,1920,1200)){$frame.ArgumentList.Add([string]$arg)}
            $capture=[Diagnostics.Process]::Start($frame)
            $null=Wait-For {Test-Path -LiteralPath "$folder/wgc-frames/frames.csv"} 'capture initialization'
        }
        if($ReturnFromApp -or $ScrubDrag -or $PausedAway -or $FilmScrub){. "$PSScriptRoot/Test-PlaybackInteraction.ps1"}
        elseif($Overlay){. "$PSScriptRoot/tests/OverlayChecks.ps1"}
        elseif($LibraryRoots){. "$PSScriptRoot/tests/LibraryRoots.ps1"}
        elseif($BugReports){. "$PSScriptRoot/tests/BugReports.ps1"}
        elseif($CaptionMenus){. "$PSScriptRoot/Test-CaptionMenus.ps1"}
        elseif($MenuContrast){& (Join-Path $PSScriptRoot 'Test-MenuContrast.ps1')}
        elseif($PointerCheck){Test-PointerInteraction}
        elseif($Flyouts){Test-TransportFlyouts}
        elseif($Properties){
            $traceId=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
            $null=Wait-For { if(Test-Path -LiteralPath $trace){Select-String -LiteralPath $trace -SimpleMatch "video-ready $traceId" -Quiet} } 'the playback picture' 19000
            Send-OwnedKey 0x24
            $root=Wait-AccessiblePlayer 'More options'
            $null=Invoke-Control 'Pause'
            $null=Invoke-Control 'More options'
            $null=Invoke-Control 'Properties' -Type ([System.Windows.Automation.ControlType]::MenuItem)
            Test-Properties 'Media properties' $Fixture
        }
        elseif($Menus){Test-Menus}
        elseif($Compact){Test-Compact}
        elseif($LibraryCheckbox){& (Join-Path $PSScriptRoot 'Test-LibraryCheckbox.ps1')}
        elseif($LibraryMenus){& (Join-Path $PSScriptRoot 'Test-LibraryMenus.ps1')}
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

        $button=[System.Windows.Automation.ControlType]::Button
        $menuItem=[System.Windows.Automation.ControlType]::MenuItem
        $menuType=[System.Windows.Automation.ControlType]::Menu
        $radio=[System.Windows.Automation.ControlType]::RadioButton
        $proof.subtitleExpansions=[System.Collections.Generic.List[object]]::new()
        $proof.subtitleProviderErrors=[System.Collections.Generic.List[object]]::new()
        function Open-SubtitleChoices {
            $null=Invoke-Control 'Languages and subtitles' -Type $button
            Expand-OwnedSubtitleBranch
        }
        if($backend -eq 'mpc-native'){
            $null=Invoke-Control 'Subtitle' -Type $menuItem
            $null=Invoke-Control 'Subtitle styles (MPC text)' -Type $menuItem
            $null=Invoke-Control 'Yellow on black' -Type $radio
            $styleFile=Join-Path $profile 'userdata/caption-style.txt'
            $null=Wait-For { (Read-ProfileText $styleFile) -eq 'yellow' } 'the saved style'
            $null=Invoke-Control 'Subtitle' -Type $menuItem
            $null=Invoke-Control 'Subtitle styles (MPC text)' -Type $menuItem
            $null=Wait-For { Test-Selected 'Yellow on black' $true $radio } 'the selected style'
            $null=Invoke-Control 'Default' -Type $radio
            $null=Wait-For { (Read-ProfileText $styleFile) -eq 'default' } 'the restored style'
            $proof.checks.Add('Native MPC text styles save, expose the checked choice and reset')
        }
        $null=Invoke-Control 'Languages and subtitles' -Type $button
        $null=Wait-For { Find-Control 'Audio track' -Type $menuItem } 'the audio track branch'
        $null=Wait-For { Find-Control 'Subtitles' -Type $menuItem } 'the subtitles branch'
        $null=Invoke-Control 'Open subtitle file…' -Type $menuItem
        $dialog=Wait-For {
            $picker=[GpuiWindowKeys]::FindDialog($handle,$player.Id)
            if($picker -ne [IntPtr]::Zero){$picker}
        } 'the owned subtitle picker'
        $proof.subtitlePicker=Read-OwnedWindow $dialog
        if(![GpuiWindowKeys]::Close($dialog,$player.Id)){throw 'Could not cancel the subtitle picker.'}
        $null=Wait-For { [GpuiWindowKeys]::FindDialog($handle,$player.Id) -eq [IntPtr]::Zero -and [GpuiWindowKeys]::EnabledOwner($handle,$player.Id) } 'the dismissed subtitle picker and enabled owner'
        $proof.checks.Add('Languages and subtitles opens its owned file picker and cancels while paused')
        if($Subtitled){
            $submenu=Open-SubtitleChoices
            $offName=Wait-For {
                foreach($name in 'Off','Disable','Disabled','No subtitles'){
                    if(Find-Control $name -Type $radio){return $name}
                }
            } 'the backend subtitle off choice'
            $condition=[System.Windows.Automation.PropertyCondition]::new(
                [System.Windows.Automation.AutomationElement]::ControlTypeProperty,$radio)
            $names=@($submenu.FindAll([System.Windows.Automation.TreeScope]::Descendants,$condition) |
                Where-Object { $_.Current.ProcessId -eq $player.Id -and $_.Current.IsEnabled -and $_.Current.Name -ne $offName } |
                ForEach-Object {$_.Current.Name})
            if($names.Count -ne 1){throw 'Expected exactly one embedded subtitle choice.'}
            $choices=if(Test-Selected $offName $true $radio){@($names[0],$offName)}else{@($offName,$names[0])}
            foreach($name in $choices){
                $null=Invoke-Control $name -Type $radio
                $null=Wait-For { !(Find-Control $offName -Type $radio) } 'dismissal after a change of track'
                $confirmed=$false
                for($attempt=0;$attempt -lt 12;$attempt++){
                    Start-Sleep -Milliseconds 125
                    $null=Open-SubtitleChoices
                    $null=Wait-For {Find-Control $offName -Type $radio} 'fresh backend track list'
                    if(Test-Selected $name $true $radio){$confirmed=$true;break}
                    $null=Invoke-Control 'Languages and subtitles' -Type $button
                    $null=Wait-For { !(Find-Control $offName -Type $radio) } 'dismissal before retry'
                }
                if(!$confirmed){throw "The backend did not confirm the requested subtitle $name."}
            }
            $null=Invoke-Control 'Languages and subtitles' -Type $button
            $proof.checks.Add('Owned subtitle choices switch the embedded stream and restore the original engine selection')
        }

        $null=Invoke-Control 'More options' -Type $button
        $null=Wait-For {Find-Control 'Speed' -Type $menuItem -Enabled} 'available transport speed'
        $equalizer=Wait-For {Find-Control 'Equalizer' -Type $menuItem} 'transport equalizer capability'
        $proof.transportEqualizerEnabled=$equalizer.Current.IsEnabled
        if($backend -eq 'vlc' -and !$proof.transportEqualizerEnabled){throw 'VLC did not expose its working equalizer.'}
        $null=Invoke-Control 'Properties' -Type $menuItem
        Test-Properties 'Media properties' $Fixture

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

        $null=Invoke-Control 'More options' -Type $button
        $speed=Invoke-Control 'Speed' -Type $menuItem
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
            $null=Invoke-Control 'More options' -Type $button
            $null=Invoke-Control 'Equalizer' -Type $menuItem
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
            $null=Wait-For {
                $item=Find-Control 'Speed' -Enabled
                if(!$item){return}
                $row=$item.Current.BoundingRectangle
                $work=[GpuiWindowKeys]::Work($handle)
                foreach($pane in [GpuiWindowKeys]::MenuWindows($handle,$player.Id)){
                    $panel=[GpuiWindowKeys]::ClientBox($pane)
                    if(!$row.IsEmpty -and $row.Width -gt 0 -and $row.Height -gt 0 -and
                       $panel[0] -ge $work[0] -and $panel[1] -ge $work[1] -and
                       $panel[2] -le $work[2] -and $panel[3] -le $work[3] -and
                       $row.Left -ge $panel[0] -and $row.Top -ge $panel[1] -and
                       $row.Right -le $panel[2] -and $row.Bottom -le $panel[3]){return $true}
                }
            } "the resized flyout and its Speed row inside the monitor work area ($($bounds -join ' x '))"
            $null=Invoke-Control 'More options' -Type ([System.Windows.Automation.ControlType]::Button)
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
        if($handle -ne [IntPtr]::Zero -and !$player.HasExited){
            $proof.openMenuTrees=@(foreach($pane in [GpuiWindowKeys]::MenuWindows($handle,$player.Id)){
                try{
                    $tree=[System.Windows.Automation.AutomationElement]::FromHandle($pane)
                    [ordered]@{window=Read-OwnedWindow $pane;elements=@($tree.FindAll([System.Windows.Automation.TreeScope]::Subtree,
                        [System.Windows.Automation.Condition]::TrueCondition)|Select-Object -First 25|ForEach-Object{
                            [ordered]@{name=$_.Current.Name;type=$_.Current.ControlType.ProgrammaticName;offscreen=$_.Current.IsOffscreen;
                                enabled=$_.Current.IsEnabled;bounds=$_.Current.BoundingRectangle.ToString()}
                        })}
                }catch [System.Windows.Automation.ElementNotAvailableException]{}
            })
        }
    } finally {
        if($proof.Contains('libraryPointer')){
            $parked=$proof.libraryPointer
            [GpuiWindowKeys]::RestorePhysicalPointer($parked.x,$parked.y,$parked.origin[0],$parked.origin[1])
        }
        if($proof.Contains('priorTopmost') -and !$player.HasExited){[GpuiWindowKeys]::Unpin($handle,$player.Id,$proof.priorTopmost)}
        if($PausedAway -and $proof.Contains('interruptedByPlayback') -and $proof.interruptedByPlayback){
            # A changed playback session belongs to the person who took over.
            # A null exit also prevents starting another engine in this run.
            $proof.exit=$null
        }else{
            if(!$player.HasExited -and $handle -ne [IntPtr]::Zero) {
                & $BoundsTool close $player.Id $handle.ToInt64() | Out-Null
            }
            if($player.WaitForExit(7000)){$proof.exit=$player.ExitCode}
            else { $proof.error+=" Owned process $($player.Id) did not close." }
        }
        if($BugReports -and !$proof.error -and $proof.exit -eq 0){
            $verifyEngine=if($backend -eq 'vlc'){'vlc'}else{'directshow'}
            $evidence=& python -B "$PSScriptRoot/tests/VerifyBugReport.py" (Join-Path $profile 'userdata/diagnostics') $build.sourceId --engine $verifyEngine --forbid-text ([IO.Path]::GetFileName($Fixture))
            if($LASTEXITCODE){$proof.error='The persisted journal failed validation.'}
            else{$proof.journal=$evidence|ConvertFrom-Json}
        }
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
$report=[ordered]@{shellSha256=$build.shellSha256;bridgeSha256=$build.bridgeSha256;library=[bool]$Library;compact=[bool]$Compact;menus=[bool]$Menus;flyouts=[bool]$Flyouts;pointerCheck=$PointerCheck;
    shellPath=$shell;componentOnly=[bool]$ComponentOnly;subtitled=[bool]$Subtitled;libraryCheckbox=[bool]$LibraryCheckbox;checkboxInput=$CheckboxInput;
    libraryMenus=[bool]$LibraryMenus;libraryTheme=$LibraryTheme;libraryQueueFailure=[bool]$LibraryQueueFailure;libraryInput=$LibraryInput;
    boundsToolSha256=(Get-FileHash -LiteralPath $BoundsTool).Hash;
    qpcFrequency=[Diagnostics.Stopwatch]::Frequency;
    testSha256=(Get-FileHash -LiteralPath $PSCommandPath).Hash;
    frameToolSha256=$(if($FrameTool){(Get-FileHash -LiteralPath $FrameTool).Hash});
    fixtureSha256=if(!$PausedAway -and !$FilmScrub){(Get-FileHash -LiteralPath $Fixture).Hash};results=$results}
if($Overlay){
    $report.overlay=$Overlay
    $report.overlayDriverSha256=(Get-FileHash "$PSScriptRoot/tests/OverlayChecks.ps1").Hash
}
if($LibraryRoots){$report.libraryRootsDriverSha256=(Get-FileHash "$PSScriptRoot/tests/LibraryRoots.ps1").Hash}
if($PausedAway -or $FilmScrub){
    $media=Get-Item -LiteralPath $Fixture
    $report.mediaFile=@{name=$media.Name;bytes=$media.Length;modifiedUtc=$media.LastWriteTimeUtc.ToString('o')}
    $report.interactionDriverSha256=(Get-FileHash -LiteralPath "$PSScriptRoot/Test-PlaybackInteraction.ps1").Hash
    $driver=if($PausedAway){'PausedReturn.ps1'}else{'FilmScrub.ps1'}
    $report.gestureDriverSha256=(Get-FileHash -LiteralPath "$PSScriptRoot/tests/$driver").Hash
}
if($TitleMotion){$report.titleMotion=$true}
if($CaptionMenus){$report.captionMenus=$true;$report.captionDriverSha256=(Get-FileHash "$PSScriptRoot/Test-CaptionMenus.ps1").Hash}
if($ReturnFromApp -or $ScrubDrag){
    $report.awaySeconds=if($ReturnFromApp){$AwaySeconds}else{0}
    $report.scrubDrag=[bool]$ScrubDrag
    $report.interactionDriverSha256=(Get-FileHash "$PSScriptRoot/Test-PlaybackInteraction.ps1").Hash
    $report.glyphDriverSha256=(Get-FileHash "$PSScriptRoot/tests/PlaybackGlyph.ps1").Hash
    if($ReturnFromApp){$report.coverDriverSha256=(Get-FileHash "$PSScriptRoot/tests/AppSwitchCover.ps1").Hash}
    if($ScrubDrag){$report.scrubDriverSha256=(Get-FileHash "$PSScriptRoot/tests/ScrubGesture.ps1").Hash}
}
$report|ConvertTo-Json -Depth 10|Set-Content -LiteralPath (Join-Path $out 'result.json') -Encoding utf8
if($results.Count -ne $Engine.Count -or @($results|Where-Object {$_.error -or $_.exit -ne 0}).Count){exit 1}

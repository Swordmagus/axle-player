if (!('PlayerReturnWindow' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class PlayerReturnWindow {
    [StructLayout(LayoutKind.Sequential)] struct Point { public int x,y; }
    [StructLayout(LayoutKind.Sequential)] struct Rect { public int l,t,r,b; }
    [StructLayout(LayoutKind.Sequential)] struct GuiThread {
        public uint size,flags;
        public IntPtr active,focus,capture,menuOwner,moveSize,caret;
        public Rect caretRect;
    }
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd,out uint pid);
    [DllImport("user32.dll",SetLastError=true)] static extern bool GetGUIThreadInfo(uint thread,ref GuiThread info);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr hwnd,uint kind);
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr hwnd,out Rect box);
    [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr hwnd,ref Point pt);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr hwnd,IntPtr after,int x,int y,int w,int h,uint flags);
    [DllImport("user32.dll")] static extern bool GetCursorPos(out Point pt);
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);

    public static uint Thread(IntPtr hwnd,out uint pid) { return GetWindowThreadProcessId(hwnd,out pid); }
    public static long Foreground() { return GetForegroundWindow().ToInt64(); }
    public static bool Parked(IntPtr owner,int x,int y) {
        var prior=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try { Point p;return GetCursorPos(out p)&&p.x==x&&p.y==y&&GetAncestor(WindowFromPoint(p),2)==owner; }
        finally { if(prior!=IntPtr.Zero)SetThreadDpiAwarenessContext(prior); }
    }
    public static bool Place(IntPtr cover,uint pid,int[] b) {
        uint actual;if(Thread(cover,out actual)==0||actual!=pid)return false;
        var prior=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try { return SetWindowPos(cover,(IntPtr)(-1),b[0],b[1],b[2]-b[0],b[3]-b[1],0x10); }
        finally { if(prior!=IntPtr.Zero)SetThreadDpiAwarenessContext(prior); }
    }
    public static long Capture(IntPtr hwnd,uint pid,uint expectedThread,out int error) {
        error=0;
        uint actual,thread=Thread(hwnd,out actual);
        if(thread==0 || thread!=expectedThread || actual!=pid) { error=1400; return -1; }
        var info=new GuiThread { size=(uint)Marshal.SizeOf(typeof(GuiThread)) };
        if(!GetGUIThreadInfo(thread,ref info)) { error=Marshal.GetLastWin32Error(); return -1; }
        return info.capture.ToInt64();
    }
    public static int CoverPoints(IntPtr owner,IntPtr cover,int[] b) {
        if(!IsWindowVisible(cover))return 0;
        var prior=SetThreadDpiAwarenessContext((IntPtr)(-4));
        try {
            Rect client;var origin=new Point();
            if(!IsWindowVisible(owner)||!GetClientRect(owner,out client)||!ClientToScreen(owner,ref origin)) return -1;
            if(origin.x!=b[0]||origin.y!=b[1]||client.r!=b[2]-b[0]||client.b!=b[3]-b[1])return -2;
            int left=b[0]+16,top=b[1]+16,right=b[2]-17,bottom=b[3]-17;
            int[] x={left,right,left,right,(left+right)/2};
            int[] y={top,top,bottom,bottom,(top+bottom)/2};
            int mask=0;
            for(int i=0;i<x.Length;i++) {
                if(GetAncestor(WindowFromPoint(new Point{x=x[i],y=y[i]}),2)==cover) mask|=1<<i;
            }
            return mask;
        } finally { if(prior!=IntPtr.Zero)SetThreadDpiAwarenessContext(prior); }
    }
}
'@
}

function Invoke-ReturnCover(
    [IntPtr]$MainWindow,[Diagnostics.Process]$TargetProcess,[int[]]$ClientBox,[int]$DurationSeconds
) {
    Add-Type -AssemblyName System.Windows.Forms
    [uint32]$targetPid=$TargetProcess.Id
    [uint32]$testPid=$PID
    [uint32]$mainPid=0
    $targetThread=[PlayerReturnWindow]::Thread($MainWindow,[ref]$mainPid)
    if(!$targetThread -or $mainPid -ne $targetPid -or $testPid -eq $targetPid){
        throw 'The original player HWND/PID cannot be verified.'
    }
    $away=[ordered]@{
        playerHwnd=$MainWindow.ToInt64();playerPid=$targetPid;playerThread=$targetThread
        playerStartedUtc=$TargetProcess.StartTime.ToUniversalTime().ToString('o')
        coverPid=$testPid;coverHwnd=0;coverThread=0;requestedMs=1000*$DurationSeconds
        startQpc=0;endQpc=0;actualMs=0;samples=0;occluded=0;maxSampleGapMs=0
        firstLoss=$null;playerExited=$null;responsive=$null;capture=$null;captureError=$null
    }
    # Preserve this object even if the cover or player disappears before the end.
    $proof.away=$away
    $clock=[Diagnostics.Stopwatch]::new()
    $form=[Windows.Forms.Form]::new()
    try {
        $form.Text='Playback background test'
        $form.StartPosition='Manual';$form.FormBorderStyle='None';$form.ShowInTaskbar=$false
        $form.BackColor=[Drawing.Color]::FromArgb(32,32,32)
        $message=[Windows.Forms.Label]::new();$message.Dock='Fill';$message.TextAlign='MiddleCenter'
        $message.ForeColor=[Drawing.Color]::White
        $message.Text='Testing playback while another application is in front.'
        $form.Controls.Add($message)
        $form.Bounds=[Drawing.Rectangle]::FromLTRB($ClientBox[0],$ClientBox[1],$ClientBox[2],$ClientBox[3])
        $form.TopMost=$true;$form.Show();$form.Activate()
        [IntPtr]$coverWindow=$form.Handle
        $away.coverHwnd=$coverWindow.ToInt64()
        [uint32]$actualCoverPid=0
        $away.coverThread=[PlayerReturnWindow]::Thread($coverWindow,[ref]$actualCoverPid)
        if(!$away.coverThread -or $actualCoverPid -ne $testPid){throw 'Cannot verify the test cover.'}
        if(![PlayerReturnWindow]::Place($coverWindow,$testPid,$ClientBox)){throw 'Cannot position the test cover over the player client.'}
        $null=[GpuiWindowKeys]::PinForPointer($coverWindow,$testPid)
        $null=Wait-For {[Windows.Forms.Application]::DoEvents();[GpuiWindowKeys]::IsOwnedForeground($coverWindow,$testPid)} 'external cover foreground'
        $away.startQpc=[Diagnostics.Stopwatch]::GetTimestamp()
        $clock.Start()
        $previous=0
        do {
            [Windows.Forms.Application]::DoEvents()
            $ms=$clock.ElapsedMilliseconds
            $away.maxSampleGapMs=[Math]::Max([long]$away.maxSampleGapMs,[long]($ms-$previous))
            $previous=$ms
            $mainThread=[PlayerReturnWindow]::Thread($MainWindow,[ref]$mainPid)
            $coverThread=[PlayerReturnWindow]::Thread($coverWindow,[ref]$actualCoverPid)
            $front=[PlayerReturnWindow]::Foreground()
            $points=[PlayerReturnWindow]::CoverPoints($MainWindow,$coverWindow,$ClientBox)
            $away.samples++
            if($mainThread -ne $targetThread -or $mainPid -ne $targetPid -or
               $coverThread -ne $away.coverThread -or $actualCoverPid -ne $testPid -or
               $front -ne $away.coverHwnd -or $points -ne 31){
                $away.firstLoss=[ordered]@{ms=$ms;playerPid=$mainPid;playerThread=$mainThread
                    coverPid=$actualCoverPid;coverThread=$coverThread;foreground=$front;coverPointMask=$points}
                throw 'The verified player, cover or foreground changed. See away.firstLoss.'
            }
            $away.occluded++
            if($ms -ge $away.requestedMs){break}
            Start-Sleep -Milliseconds ([int][Math]::Min([long]200,[long]($away.requestedMs-$ms)))
        } while($true)
        Record-Check ($away.samples -eq $away.occluded -and
            $clock.ElapsedMilliseconds -ge $away.requestedMs) 'Verified external foreground covered the five sampled client points throughout the interval'
    } finally {
        $away.endQpc=[Diagnostics.Stopwatch]::GetTimestamp()
        $away.actualMs=$clock.ElapsedMilliseconds
        $TargetProcess.Refresh()
        $away.playerExited=$TargetProcess.HasExited
        if($away.playerExited){$away.playerExitCode=$TargetProcess.ExitCode}
        $away.responsive=[GpuiWindowKeys]::Responsive($MainWindow,$targetPid)
        [int]$lastError=0
        $capture=[PlayerReturnWindow]::Capture($MainWindow,$targetPid,$targetThread,[ref]$lastError)
        if($capture -ge 0){$away.capture=$capture}else{$away.captureError=$lastError}
        try { $away | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $folder 'away.json') }
        finally { $form.Close();$form.Dispose() }
    }
}

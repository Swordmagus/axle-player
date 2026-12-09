using System;
using System.Runtime.InteropServices;

// A small spatial RGB signature of the visible film, sampled from the desktop.
// Ownership is checked before every blit so a covering application cannot pass.
public static class FilmFrames {
    [StructLayout(LayoutKind.Sequential)] struct Point { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] struct BitmapInfo {
        public uint size; public int width, height; public ushort planes, bits;
        public uint compression, bytes; public int xppm, yppm; public uint colors, important;
    }
    [DllImport("user32.dll")] static extern IntPtr GetDC(IntPtr hwnd);
    [DllImport("user32.dll")] static extern int ReleaseDC(IntPtr hwnd, IntPtr dc);
    [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point point);
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr hwnd, uint kind);
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
    [DllImport("gdi32.dll")] static extern IntPtr CreateCompatibleDC(IntPtr dc);
    [DllImport("gdi32.dll")] static extern bool DeleteDC(IntPtr dc);
    [DllImport("gdi32.dll")] static extern IntPtr SelectObject(IntPtr dc, IntPtr obj);
    [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr obj);
    [DllImport("gdi32.dll")] static extern int SetStretchBltMode(IntPtr dc, int mode);
    [DllImport("gdi32.dll")] static extern IntPtr CreateDIBSection(IntPtr dc,ref BitmapInfo info,uint usage,out IntPtr bits,IntPtr section,uint offset);
    [DllImport("gdi32.dll")] static extern bool StretchBlt(IntPtr dc,int x,int y,int w,int h,IntPtr source,int sx,int sy,int sw,int sh,uint rop);
    [DllImport("gdi32.dll")] static extern bool GdiFlush();
    [DllImport("gdi32.dll")] static extern uint GetPixel(IntPtr dc,int x,int y);
    static bool Owned(IntPtr owner,int x,int y) {
        return GetAncestor(WindowFromPoint(new Point{X=x,Y=y}),2)==owner;
    }
    static bool Accent(uint color) {
        int r=(int)(color&255),g=(int)((color>>8)&255),b=(int)((color>>16)&255);
        return color!=0xffffffff && r>100 && r>b+35 && g>b+10;
    }
    public static bool ThumbAt(IntPtr owner,int x,int y,double scale) {
        var previous=SetThreadDpiAwarenessContext((IntPtr)(-4));
        var dc=GetDC(IntPtr.Zero);
        try {
            if(!Owned(owner,x,y))throw new InvalidOperationException("Timeline is covered.");
            // Sample above and below the narrow filled rail. Only the moving
            // orange thumb has chroma at these points on the tested dark theme.
            int delta=Math.Max(3,(int)Math.Round(3.5*scale));
            for(int k=-1;k<=1;k++)if(Accent(GetPixel(dc,x+k,y-delta))||Accent(GetPixel(dc,x+k,y+delta)))return true;
            return false;
        } finally {ReleaseDC(IntPtr.Zero,dc);if(previous!=IntPtr.Zero)SetThreadDpiAwarenessContext(previous);}
    }
    public static byte[] Sample(IntPtr owner,int left,int top,int width,int height) {
        var oldDpi=SetThreadDpiAwarenessContext((IntPtr)(-4));
        var screen=GetDC(IntPtr.Zero); var dc=CreateCompatibleDC(screen);
        var info=new BitmapInfo{size=(uint)Marshal.SizeOf(typeof(BitmapInfo)),width=24,height=-14,planes=1,bits=32};
        var bitmap=CreateDIBSection(dc,ref info,0,out var memory,IntPtr.Zero,0);
        var previous=SelectObject(dc,bitmap);
        try {
            if(!Owned(owner,left,top)||!Owned(owner,left+width-1,top)||!Owned(owner,left,top+height-1)||
               !Owned(owner,left+width-1,top+height-1)||!Owned(owner,left+width/2,top+height/2))
                throw new InvalidOperationException("The film sampling area is covered.");
            SetStretchBltMode(dc,4);
            if(bitmap==IntPtr.Zero || !StretchBlt(dc,0,0,24,14,screen,left,top,width,height,0x00CC0020))
                throw new InvalidOperationException("Cannot acquire the film area.");
            GdiFlush();
            var raw=new byte[24*14*4]; Marshal.Copy(memory,raw,0,raw.Length);
            var rgb=new byte[24*14*3];
            for(int i=0;i<24*14;i++)for(int c=0;c<3;c++)rgb[i*3+c]=raw[i*4+2-c];
            return rgb;
        } finally {
            SelectObject(dc,previous);DeleteObject(bitmap);DeleteDC(dc);ReleaseDC(IntPtr.Zero,screen);
            if(oldDpi!=IntPtr.Zero)SetThreadDpiAwarenessContext(oldDpi);
        }
    }
    public static double Difference(byte[] a,byte[] b) {
        if(a.Length!=b.Length || a.Length==0)throw new ArgumentException("Different frame geometry.");
        long sum=0;for(int i=0;i<a.Length;i++)sum+=Math.Abs(a[i]-b[i]);return (double)sum/a.Length;
    }
}

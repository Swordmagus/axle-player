#pragma once
#include <algorithm>
#include <cmath>
#include <memory>
#include <new>
#include <windows.h>
#include <dwmapi.h>

namespace media::presentation {
struct RoundedBounds {
    int left{},top{},right{},bottom{},radius{};
    bool operator==(const RoundedBounds&) const = default;
    RoundedBounds relative(RECT origin) const noexcept {
        return {left-int(origin.left),top-int(origin.top),right-int(origin.left),bottom-int(origin.top),radius};
    }
    unsigned coverage(int x,int y) const noexcept {
        if (x<left || x>=right || y<top || y>=bottom) return 0;
        if (radius<=0 || radius>(right-left)/2 || radius>(bottom-top)/2) return 255;
        const double px=x+.5,py=y+.5;
        const double dx=px-std::clamp(px,double(left+radius),double(right-radius));
        const double dy=py-std::clamp(py,double(top+radius),double(bottom-radius));
        if (!dx || !dy) return 255;
        return unsigned(std::lround(255*std::clamp(radius+.5-std::sqrt(dx*dx+dy*dy),0.,1.)));
    }
    HRGN inputRegion() const noexcept {
        if (radius<=0 || radius>(right-left)/2 || radius>(bottom-top)/2) return nullptr;
        const auto count=static_cast<DWORD>(2*radius+(bottom-top>2*radius));
        const auto size=sizeof(RGNDATAHEADER)+count*sizeof(RECT);
        auto storage=std::unique_ptr<BYTE[]>(new(std::nothrow) BYTE[size]);
        if (!storage) return nullptr;
        auto* data=reinterpret_cast<RGNDATA*>(storage.get());
        data->rdh={sizeof(RGNDATAHEADER),RDH_RECTANGLES,count,DWORD(count*sizeof(RECT)),{left,top,right,bottom}};
        auto rows=reinterpret_cast<RECT*>(data->Buffer);
        for (int y=0;y<radius;++y) {
            int inset=0;
            while (inset<radius && coverage(left+inset,top+y)<128) ++inset;
            rows[y]={left+inset,top+y,right-inset,top+y+1};
            rows[count-y-1]={left+inset,bottom-y-1,right-inset,bottom-y};
        }
        if (bottom-top>2*radius) rows[radius]={left,top+radius,right,bottom-radius};
        const auto end=std::remove_if(rows,rows+count,[](RECT const& row){return IsRectEmpty(&row);});
        const auto valid=static_cast<DWORD>(end-rows);
        if (!valid) return CreateRectRgn(0,0,0,0);
        data->rdh.nCount=valid;
        data->rdh.nRgnSize=valid*sizeof(RECT);
        return ExtCreateRegion(nullptr,sizeof(RGNDATAHEADER)+data->rdh.nRgnSize,data);
    }
};
struct WindowCorners { RoundedBounds outside, inside; };
class PlaybackCorners {
    RECT client_{};
    UINT dpi_{};
    bool square_{}, initialized_{}, frameCurrent_{};
    WindowCorners cached_{};
public:
    WindowCorners measure(HWND hwnd,RECT screen,bool fullscreen) noexcept {
        using IsArranged=BOOL(WINAPI*)(HWND);
        static const auto arranged=reinterpret_cast<IsArranged>(GetProcAddress(GetModuleHandleW(L"user32.dll"),"IsWindowArranged"));
        const bool square=fullscreen || IsZoomed(hwnd) || (arranged && arranged(hwnd));
        const auto dpi=GetDpiForWindow(hwnd);
        if (frameCurrent_ && dpi==dpi_ && square==square_ && EqualRect(&screen,&client_)) return cached_;
        const auto preference=square?DWMWCP_DONOTROUND:DWMWCP_ROUND;
        if (!initialized_ || square_!=square)
            DwmSetWindowAttribute(hwnd,DWMWA_WINDOW_CORNER_PREFERENCE,&preference,sizeof(preference));
        const bool reuse=initialized_ && dpi==dpi_ && square==square_ && EqualRect(&screen,&client_);
        client_=screen; dpi_=dpi; square_=square; initialized_=true;
        if (!reuse) cached_={};
        frameCurrent_=square;
        if (square || !dpi || IsRectEmpty(&screen)) return cached_;
        RECT frame{}, window{}, expected{};
        UINT border{};
        const auto result=DwmGetWindowAttribute(hwnd,DWMWA_VISIBLE_FRAME_BORDER_THICKNESS,&border,sizeof(border));
        if (result==E_INVALIDARG) { frameCurrent_=true; cached_={}; } // Windows 10 has square corners.
        if (FAILED(result) || !GetWindowRect(hwnd,&window) ||
            FAILED(DwmGetWindowAttribute(hwnd,DWMWA_EXTENDED_FRAME_BOUNDS,&frame,sizeof(frame))))
            return cached_;
        // Our WinUI title bar extends the client through the caption. Only
        // DWM's visible outer stroke can separate that client from its frame.
        // The physical window bounds limit that stroke at an extended edge.
        // A Snap animation may still return the previous desktop rectangle.
        RECT bordered=screen;
        if (border>64 || !InflateRect(&bordered,int(border),int(border)) ||
            !IntersectRect(&expected,&bordered,&window) || !EqualRect(&expected,&frame)) return cached_;
        // Retry an unsettled or unavailable sample on the next placement.
        // Stable layout needs no further DWM queries and starts no timers.
        frameCurrent_=true;
        const int radius=std::min({MulDiv(8,dpi,96),int(frame.right-frame.left)/2,int(frame.bottom-frame.top)/2});
        if (radius<=1) return cached_;
        cached_.outside={int(frame.left),int(frame.top),int(frame.right),int(frame.bottom),radius};
        const auto stroke=std::min(int(border),radius-1);
        cached_.inside={int(frame.left)+stroke,int(frame.top)+stroke,int(frame.right)-stroke,int(frame.bottom)-stroke,radius-stroke};
        return cached_;
    }
};
}

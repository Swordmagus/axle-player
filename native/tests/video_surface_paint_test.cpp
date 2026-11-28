#include <windows.h>
#include <cstdio>
#include <initializer_list>

namespace {
unsigned beginCalls{}, endCalls{};
bool failBegin{}, receivedDc{};

HDC WINAPI observedBeginPaint(HWND window, PAINTSTRUCT* paint) {
    ++beginCalls;
    HDC dc = failBegin ? nullptr : BeginPaint(window, paint);
    receivedDc = dc != nullptr;
    return dc;
}

BOOL WINAPI observedEndPaint(HWND window, const PAINTSTRUCT* paint) {
    ++endCalls;
    return failBegin ? TRUE : EndPaint(window, paint);
}
}

// Count the production handler’s Win32 calls and exercise its null-DC branch.
#define BeginPaint observedBeginPaint
#define EndPaint observedEndPaint
#include "../ui_winui/video_surface_window.h"
#undef EndPaint
#undef BeginPaint

int main() {
    constexpr COLORREF original=RGB(245,80,130);
    const HINSTANCE instance=GetModuleHandleW(nullptr);
    WNDCLASSW control{};
    control.hInstance=instance;
    control.lpfnWndProc=DefWindowProcW;
    control.hbrBackground=static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    control.lpszClassName=L"PaintTestControl";
    WNDCLASSW candidate=control;
    candidate.lpszClassName=L"PaintTestCandidate";
    candidate.lpfnWndProc=media::presentation::videoSurfaceWindowProc;
    candidate.hbrBackground=nullptr;
    if (!RegisterClassW(&control) || !RegisterClassW(&candidate)) return 1;

    HDC dc=CreateCompatibleDC(nullptr);
    BITMAPINFO format{};
    format.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    format.bmiHeader.biWidth=80;
    format.bmiHeader.biHeight=-48;
    format.bmiHeader.biPlanes=1;
    format.bmiHeader.biBitCount=32;
    format.bmiHeader.biCompression=BI_RGB;
    void* pixels=nullptr;
    HBITMAP image=CreateDIBSection(dc,&format,DIB_RGB_COLORS,&pixels,nullptr,0);
    if (!dc || !image) return 1;
    const HGDIOBJ prior=SelectObject(dc,image);
    HBRUSH fill=CreateSolidBrush(original);
    if (!prior || prior==HGDI_ERROR || !fill) return 1;
    const RECT bounds{0,0,80,48};
    bool passed=true;
    for (auto* windowClass:{&control,&candidate}) {
        HWND win=CreateWindowW(windowClass->lpszClassName,L"",WS_POPUP|WS_CLIPCHILDREN,0,0,80,48,
            nullptr,nullptr,instance,nullptr);
        if (!win) return 1;
        FillRect(dc,&bounds,fill);
        SendMessageW(win,WM_ERASEBKGND,reinterpret_cast<WPARAM>(dc),0);
        const bool synchronousBlack=GetPixel(dc,40,24)==RGB(0,0,0);
        passed &= (windowClass==&control)==synchronousBlack;
        if (windowClass==&candidate) {
            passed &= GetPixel(dc,40,24)==original;
            IntersectClipRect(dc,0,0,15,48);
            SendMessageW(win,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT);
            passed &= GetPixel(dc,8,24)==RGB(0,0,0);
            SelectClipRgn(dc,nullptr);
            passed &= GetPixel(dc,40,24)==original;
            for (bool simulateError : {false, true}) {
                beginCalls=endCalls=0;
                failBegin=simulateError;
                InvalidateRect(win,nullptr,FALSE);
                SendMessageW(win,WM_PAINT,0,0);
                passed &= beginCalls==1 && endCalls==1 && receivedDc!=simulateError;
                std::printf("WM_PAINT returned_dc=%d begin=%u end=%u\n",receivedDc,beginCalls,endCalls);
            }
            failBegin=false;
        }
        std::printf("%ls synchronous black erase=%d\n",windowClass->lpszClassName,synchronousBlack);
        DestroyWindow(win);
        UnregisterClassW(windowClass->lpszClassName,instance);
    }
    SelectObject(dc,prior);
    DeleteObject(image);
    DeleteObject(fill);
    DeleteDC(dc);
    return passed?0:1;
}

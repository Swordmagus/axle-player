#pragma once
#include <windows.h>

namespace media::presentation {
// The renderer owns its child pixels. Paint the exposed host in the ordinary
// paint pass, so a synchronous erase cannot blank it between layout and paint.
inline LRESULT CALLBACK videoSurfaceWindowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        if (const HDC dc = BeginPaint(window, &paint))
            FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        EndPaint(window, &paint);
        return 0;
    }
    if (message == WM_PRINTCLIENT && (l & PRF_CLIENT) && w) {
        RECT bounds{};
        if (GetClientRect(window, &bounds))
            FillRect(reinterpret_cast<HDC>(w), &bounds, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}
}

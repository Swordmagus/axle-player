#pragma once
#include <cmath>
#include <windows.h>

namespace media::presentation {
inline bool captionAtReservedEdge(RECT caption, RECT client, int leftInset, int rightInset, UINT dpi) noexcept {
    if (!dpi || IsRectEmpty(&caption) || IsRectEmpty(&client)) return false;
    const LONG tolerance = MulDiv(2, dpi, USER_DEFAULT_SCREEN_DPI);
    if (std::abs(caption.top - client.top) > tolerance || caption.bottom > client.bottom + tolerance) return false;
    // Check the original HWND rectangle. Intersecting first can turn an old,
    // partially clipped caption into a plausible row of three smaller glyphs.
    const bool left = leftInset > 0 && std::abs(caption.left - client.left) <= tolerance &&
                      caption.right <= client.left + leftInset + tolerance;
    const bool right = rightInset > 0 && std::abs(caption.right - client.right) <= tolerance &&
                       caption.left >= client.right - rightInset - tolerance;
    return left || right;
}
inline bool primaryButtonDown() noexcept {
    return (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON)?VK_RBUTTON:VK_LBUTTON)&0x8000)!=0;
}
inline HWND abovePlayerWindows(HWND owner,HWND self) noexcept {
    for (HWND candidate=GetTopWindow(nullptr);candidate;candidate=GetWindow(candidate,GW_HWNDNEXT)) {
        if (candidate==self || !IsWindowVisible(candidate)) continue;
        if (candidate!=owner && GetAncestor(candidate,GA_ROOTOWNER)!=owner) continue;
        auto before=GetWindow(candidate,GW_HWNDPREV);
        if (before==self) before=GetWindow(self,GW_HWNDPREV);
        // Inserting after a topmost foreign window can promote the player.
        // HWND_TOP stays in its current band.
        if (!before || (GetWindowLongPtrW(before,GWL_EXSTYLE)&WS_EX_TOPMOST)) return HWND_TOP;
        return before;
    }
    return HWND_TOP;
}
}

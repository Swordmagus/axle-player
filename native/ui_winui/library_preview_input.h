#pragma once
#include <windows.h>
#include "playback_window_input.h"

namespace media::presentation {

// The video is a foreign child HWND above the XAML island. A top-level owned
// window without a redirection surface accepts clicks without painting over
// the movie or copying any frames. Keyboard and UIA keep the XAML button.
class LibraryPreviewInput {
    HWND window_{};
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
        switch (message) {
        case WM_NCCREATE:
            SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(
                reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
            break;
        case WM_NCDESTROY:
            if (auto self=reinterpret_cast<LibraryPreviewInput*>(GetWindowLongPtrW(window,GWLP_USERDATA)))
                self->window_=nullptr;
            SetWindowLongPtrW(window,GWLP_USERDATA,0);
            break;
        case WM_NCHITTEST:
            return HTCLIENT;
        case WM_MOUSEACTIVATE:
            if (const auto owner=GetWindow(window,GW_OWNER); owner && IsWindowEnabled(owner)) SetForegroundWindow(owner);
            return MA_NOACTIVATE;
        case WM_LBUTTONDOWN:
            if (IsWindowVisible(window)) SetCapture(window);
            return 0;
        case WM_LBUTTONUP:
            if (GetCapture() == window) {
                ReleaseCapture();
                RECT client{};
                const POINT point{static_cast<short>(LOWORD(l)), static_cast<short>(HIWORD(l))};
                if (IsWindowVisible(window) && GetClientRect(window, &client) && PtInRect(&client, point))
                    SendMessageW(GetWindow(window, GW_OWNER), WM_COMMAND, MAKEWPARAM(0, BN_CLICKED),
                                 reinterpret_cast<LPARAM>(window));
            }
            return 0;
        case WM_CANCELMODE:
            if (GetCapture() == window) ReleaseCapture();
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            BeginPaint(window, &paint);
            EndPaint(window, &paint);
            return 0;
        }
        }
        return DefWindowProcW(window, message, w, l);
    }
public:
    LibraryPreviewInput()=default;
    LibraryPreviewInput(const LibraryPreviewInput&)=delete;
    LibraryPreviewInput& operator=(const LibraryPreviewInput&)=delete;
    ~LibraryPreviewInput() {
        close();
        if (window_) SetWindowLongPtrW(window_,GWLP_USERDATA,0);
    }
    bool create(HWND owner) noexcept {
        if (window_) return GetWindow(window_,GW_OWNER)==owner;
        WNDCLASSW cls{};
        cls.lpfnWndProc = procedure;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hCursor = LoadCursorW(nullptr, IDC_HAND);
        cls.lpszClassName = L"MediaPlayer.WinUI.LibraryPreviewInput";
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        window_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                  cls.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, owner, nullptr, cls.hInstance, this);
        return window_ != nullptr;
    }
    HWND window() const noexcept { return window_; }
    void hide() noexcept {
        if (window_ && (GetWindowLongPtrW(window_, GWL_STYLE) & WS_VISIBLE)) {
            if (GetCapture() == window_) ReleaseCapture();
            ShowWindow(window_, SW_HIDE);
        }
    }
    void place(HWND video) noexcept {
        RECT picture{}, applied{};
        if (!window_ || !GetWindowRect(video, &picture) || IsRectEmpty(&picture)) {
            hide();
            return;
        }
        const auto owner=GetWindow(window_,GW_OWNER);
        if (!owner || !IsWindowEnabled(owner)) { hide(); return; }
        const auto after=abovePlayerWindows(owner,window_);
        const bool reorder=GetWindow(window_,GW_HWNDPREV)!=after && !(after==HWND_TOP && !GetWindow(window_,GW_HWNDPREV));
        if (!reorder && (GetWindowLongPtrW(window_, GWL_STYLE) & WS_VISIBLE) &&
            GetWindowRect(window_, &applied) && EqualRect(&picture, &applied)) return;
        if (!SetWindowPos(window_, after, picture.left, picture.top, picture.right - picture.left,
                          picture.bottom - picture.top, (reorder ? 0 : SWP_NOZORDER) | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW))
            hide();
    }
    void close() noexcept {
        if (window_) DestroyWindow(window_);
    }
};
}

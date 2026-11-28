#pragma once
#include <algorithm>
#include <windows.h>
#include <windowsx.h>
#include "playback_corners.h"
#include "playback_window_input.h"

namespace media::presentation {

// Client edges can belong to a decoder child or a WinUI popup. A shaped,
// non-painting owned window routes just the frame to the real top-level HWND.
struct PlaybackFrameShape {
    int width{}, height{}, edgeX{}, edgeY{}, titleHeight{}, titleLeft{}, titleRight{};
    RoundedBounds outline{};
    int identityLeft{}, identityRight{};
    bool operator==(const PlaybackFrameShape&) const = default;
    int hit(POINT p) const noexcept {
        if (p.x < 0 || p.x >= width || p.y < 0 || p.y >= height) return HTNOWHERE;
        if (outline.radius && outline.coverage(p.x,p.y)<128) return HTTRANSPARENT;
        const bool left = p.x < edgeX, right = p.x >= width-edgeX;
        if (p.y < edgeY) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
        if (p.y >= height-edgeY) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
        if (p.y < titleHeight && ((p.x >= titleLeft && p.x < titleRight) ||
                                  (p.x >= identityLeft && p.x < identityRight))) return HTCAPTION;
        return HTTRANSPARENT;
    }
    HRGN region() const noexcept {
        HRGN frame = CreateRectRgn(0, 0, width, height);
        HRGN area = CreateRectRgn(edgeX, edgeY, width-edgeX, height-edgeY);
        bool ok = frame && area && CombineRgn(frame, frame, area, RGN_DIFF) != ERROR;
        if (ok && titleRight > titleLeft && titleHeight > 0)
            ok = SetRectRgn(area, titleLeft, 0, titleRight, titleHeight) && CombineRgn(frame, frame, area, RGN_OR) != ERROR;
        if (ok && identityRight > identityLeft && titleHeight > 0)
            ok = SetRectRgn(area, identityLeft, 0, identityRight, titleHeight) && CombineRgn(frame, frame, area, RGN_OR) != ERROR;
        if (ok && outline.radius) {
            auto rounded=outline.inputRegion();
            ok=rounded && CombineRgn(frame,frame,rounded,RGN_AND)!=ERROR;
            if (rounded) DeleteObject(rounded);
        }
        if (area) DeleteObject(area);
        if (!ok && frame) { DeleteObject(frame); return nullptr; }
        return frame;
    }
};

class PlaybackFrameInput {
    HWND owner_{}, window_{};
    PlaybackFrameShape shape_{};
    RECT placed_{};
    bool orderDirty_{true};
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<PlaybackFrameInput*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE && l) {
            self = static_cast<PlaybackFrameInput*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(window, message, w, l);
        const bool enabled=IsWindow(self->owner_) && IsWindowEnabled(self->owner_);
        switch (message) {
        case WM_NCHITTEST: {
            POINT client{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            return ScreenToClient(window, &client) ? self->shape_.hit(client) : HTTRANSPARENT;
        }
        case WM_NCLBUTTONDOWN:
            // A delayed press can enter the system move/size loop *after* the
            // real release. Dispatch immediately and let Windows own capture.
            if (enabled && primaryButtonDown())
                return SendMessageW(self->owner_, message, w, l);
            return 0;
        case WM_NCLBUTTONDBLCLK:
        case WM_NCRBUTTONUP:
            if (!enabled) return 0;
            return SendMessageW(self->owner_, message, w, l);
        case WM_MOUSEACTIVATE:
            if (enabled) SetForegroundWindow(self->owner_);
            return MA_NOACTIVATE;
        case WM_NCDESTROY:
            self->window_=nullptr;self->shape_={};self->placed_={};self->orderDirty_=true;
            SetWindowLongPtrW(window,GWLP_USERDATA,0);
            break;
        case WM_SETCURSOR: {
            const int hit = LOWORD(l);
            auto cursor = IDC_ARROW;
            if (hit == HTLEFT || hit == HTRIGHT) cursor = IDC_SIZEWE;
            else if (hit == HTTOP || hit == HTBOTTOM) cursor = IDC_SIZENS;
            else if (hit == HTTOPLEFT || hit == HTBOTTOMRIGHT) cursor = IDC_SIZENWSE;
            else if (hit == HTTOPRIGHT || hit == HTBOTTOMLEFT) cursor = IDC_SIZENESW;
            SetCursor(LoadCursorW(nullptr, cursor));
            return TRUE;
        }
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
    PlaybackFrameInput()=default;
    PlaybackFrameInput(const PlaybackFrameInput&)=delete;
    PlaybackFrameInput& operator=(const PlaybackFrameInput&)=delete;
    ~PlaybackFrameInput() {
        if (!close() && window_) SetWindowLongPtrW(window_,GWLP_USERDATA,0);
    }
    bool create(HWND owner) noexcept {
        if (window_) return owner_==owner;
        owner_ = owner;
        WNDCLASSW cls{};
        cls.style = CS_DBLCLKS;
        cls.lpfnWndProc = procedure;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = L"MediaPlayer.WinUI.PlaybackFrameInput";
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        window_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            cls.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, owner, nullptr, cls.hInstance, this);
        return window_ != nullptr;
    }
    HWND window() const noexcept {return window_;}
    void invalidateOrder() noexcept {orderDirty_=true;}
    void hide() noexcept {
        if (window_ && (GetWindowLongPtrW(window_, GWL_STYLE) & WS_VISIBLE)) ShowWindow(window_, SW_HIDE);
    }
    void place(RECT bounds, PlaybackFrameShape shape) noexcept {
        if (!window_ || !IsWindow(owner_) || !IsWindowEnabled(owner_) || IsRectEmpty(&bounds) ||
            shape.width!=bounds.right-bounds.left || shape.height!=bounds.bottom-bounds.top ||
            shape.edgeX<0 || shape.edgeY<0 || shape.titleHeight<0 || (shape.edgeX == 0 && shape.edgeY == 0 && shape.titleHeight == 0)) {
            hide(); return;
        }
        if (shape_ != shape) {
            auto region = shape.region();
            if (!region || !SetWindowRgn(window_, region, FALSE)) {
                if (region) DeleteObject(region);
                hide(); return;
            }
            shape_ = shape;
        }
        const bool showing = !(GetWindowLongPtrW(window_, GWL_STYLE) & WS_VISIBLE);
        if (!showing && !orderDirty_ && EqualRect(&bounds, &placed_)) return;
        const bool order=showing||orderDirty_;
        if (!SetWindowPos(window_, order?abovePlayerWindows(owner_,window_):nullptr,bounds.left,bounds.top,shape.width,shape.height,
            SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW | (order ? 0 : SWP_NOZORDER))) { hide(); return; }
        placed_ = bounds;orderDirty_=false;
    }
    bool close() noexcept {
        if (window_ && IsWindow(window_) && !DestroyWindow(window_)) {hide();return false;}
        window_=owner_=nullptr;shape_={};placed_={};orderDirty_=true;
        return true;
    }
};
}

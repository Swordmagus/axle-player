#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>
#include <windows.h>
#include "playback_corners.h"
#include "playback_window_input.h"

namespace media::presentation {

// A main-window DWM thumbnail sits above its child HWNDs, including caption
// glyphs. One click-through surface paints the title tint edge to edge. It
// also supplies glyphs when the DWM thumbnail covers the real caption buttons.
class PlaybackCaption {
    HWND layer_{}, buttons_{};
    static constexpr wchar_t layerOwnerProperty[]=L"MediaPlayer.CaptionLayerOwner";
    bool projected_{},orderDirty_{true};
    int hotButton_{-1}, armedButton_{-1};
    HWND hotSource_{};
    UINT leaveMessage_{}, hotPointerId_{};
    RECT bounds_{};
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ original_{};
    std::uint32_t* pixels_{};
    int width_{}, height_{}, dpi_{}, glyphLeft_{}, glyphTop_{}, glyphWidth_{}, glyphHeight_{};
    std::array<std::vector<std::uint8_t>,4> masks_;
    struct Paint {
        COLORREF tint{};
        int alpha{}, start{}, band{}, hot{-1};
        bool down{}, zoom{}, active{};
        RoundedBounds outline{};
        COLORREF foreground{},highlight{},highlightText{};
        bool highContrast{};
        bool operator==(const Paint&) const = default;
    };
    Paint previous_;
    bool valid_{};
    static std::uint32_t over(std::uint32_t under, COLORREF color, unsigned a) noexcept {
        const auto rest=255-a;
        const auto component=[&](unsigned rear, unsigned front){return (front*a+rear*rest+127)/255;};
        return (a+(((under>>24)*rest+127)/255))<<24 |
            component((under>>16)&255,GetRValue(color))<<16 | component((under>>8)&255,GetGValue(color))<<8 |
            component(under&255,GetBValue(color));
    }
    void releaseBitmap() noexcept {
        if (dc_ && original_ && original_!=HGDI_ERROR) SelectObject(dc_, original_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
        bitmap_=nullptr; dc_=nullptr; original_=nullptr; pixels_=nullptr;
        width_=height_=dpi_=0; valid_=false;
    }
    bool bitmap(int w,int h,int dpi,int glyphLeft,int glyphTop,int glyphWidth,int glyphHeight) {
        if (w==width_ && h==height_ && dpi==dpi_ && glyphLeft==glyphLeft_ && glyphTop==glyphTop_ &&
            glyphWidth==glyphWidth_ && glyphHeight==glyphHeight_) return true;
        releaseBitmap();
        // Only the ribbon is bitmap-backed. Keep allocation bounded even if
        // a native window briefly reports unusable dimensions during layout.
        if (w<=0 || h<=0 || h>512 || static_cast<std::uint64_t>(w)*h>8u*1024u*1024u ||
            glyphWidth<0 || glyphLeft<0 || glyphWidth>w-glyphLeft) return false;
        BITMAPINFO info{}; info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=w; info.bmiHeader.biHeight=-h;
        info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32; info.bmiHeader.biCompression=BI_RGB;
        dc_=CreateCompatibleDC(nullptr);
        if (!dc_) return false;
        bitmap_=CreateDIBSection(dc_,&info,DIB_RGB_COLORS,reinterpret_cast<void**>(&pixels_),nullptr,0);
        if (!bitmap_) {releaseBitmap();return false;}
        original_=SelectObject(dc_,bitmap_);
        if (!original_ || original_==HGDI_ERROR) {releaseBitmap();return false;}
        if (projected_ && glyphWidth) {
            constexpr wchar_t glyphs[]={L'\xE921',L'\xE922',L'\xE923',L'\xE8BB'};
            for(auto& mask:masks_) mask.resize(static_cast<size_t>(glyphWidth)*h);
            auto font=CreateFontW(-MulDiv(10,dpi,96),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe Fluent Icons");
            if (!font) {releaseBitmap();return false;}
            auto oldFont=SelectObject(dc_,font);
            if (!oldFont || oldFont==HGDI_ERROR) {DeleteObject(font);releaseBitmap();return false;}
            SetTextColor(dc_,RGB(255,255,255)); SetBkMode(dc_,TRANSPARENT);
            bool ok=true;
            for (int i=0; i<4; ++i) {
                const int button=i==0?0:i==3?2:1;
                RECT box{glyphLeft+glyphWidth*button/3,glyphTop,glyphLeft+glyphWidth*(button+1)/3,glyphTop+glyphHeight};
                std::fill_n(pixels_,size_t(w)*h,0u);
                if (!DrawTextW(dc_,&glyphs[i],1,&box,DT_CENTER|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX)) {ok=false;break;}
                GdiFlush();
                for (int y=0;y<h;++y) for(int x=0;x<glyphWidth;++x)
                    masks_[i][size_t(y)*glyphWidth+x]=static_cast<std::uint8_t>(pixels_[size_t(y)*w+glyphLeft+x]&255);
            }
            SelectObject(dc_,oldFont); DeleteObject(font);
            if (!ok) {releaseBitmap();return false;}
        }
        width_=w;height_=h;dpi_=dpi;glyphLeft_=glyphLeft;glyphWidth_=glyphWidth;glyphTop_=glyphTop;glyphHeight_=glyphHeight;
        return true;
    }
public:
    PlaybackCaption()=default;
    PlaybackCaption(const PlaybackCaption&)=delete;
    PlaybackCaption& operator=(const PlaybackCaption&)=delete;
    ~PlaybackCaption() {if (!close()) releaseBitmap();}
    static constexpr wchar_t projectionProperty[]=L"MediaPlayer.Project.CaptionProjection.v1";
    HWND backing() const noexcept {return !projected_ && layer_ && IsWindowVisible(layer_)?layer_:nullptr;}
    HWND layer() const noexcept {return layer_;}
    bool projected() const noexcept {return projected_ && layer_ && IsWindowVisible(layer_);}
    int alpha() const noexcept {return valid_?previous_.alpha:-1;}
    int band() const noexcept {return valid_?previous_.band:-1;}
    int fillBottom() const noexcept {return valid_?int(bounds_.top)+previous_.band:0;}
    int fillTop() const noexcept {return valid_?int(bounds_.top)+previous_.start:0;}
    int paintedAlphaAt(int screenX,int screenY) const noexcept {
        const int x=screenX-bounds_.left,y=screenY-bounds_.top;
        return valid_ && x>=0 && x<width_ && y>=0 && y<height_ ? int(pixels_[size_t(y)*width_+x]>>24) : -1;
    }
    DWORD paintedPixelAt(int screenX, int screenY) const noexcept {
        const int x = screenX - bounds_.left, y = screenY - bounds_.top;
        return valid_ && x >= 0 && x < width_ && y >= 0 && y < height_ ? pixels_[size_t(y) * width_ + x] : 0;
    }
    void invalidateOrder() noexcept {orderDirty_=true;}
    // Observe the native recipient; never take capture, synthesize a click or answer a hit test.
    bool captionInput(HWND source,UINT message,WPARAM key,LPARAM location) noexcept {
        if (!projected_ || !buttons_ || !layer_) return false;
        const int oldHot=hotButton_;
        const bool oldDown=oldHot>=0 && oldHot==armedButton_;
        const bool ncMouse=message==WM_NCMOUSEMOVE || message==WM_NCLBUTTONDOWN || message==WM_NCLBUTTONUP;
        const bool ncPointer=message==WM_NCPOINTERUPDATE || message==WM_NCPOINTERDOWN || message==WM_NCPOINTERUP;
        const bool pointer=ncPointer || message==WM_POINTERUPDATE || message==WM_POINTERDOWN || message==WM_POINTERUP;
        if (ncMouse || pointer || message==WM_MOUSEMOVE || message==WM_LBUTTONDOWN || message==WM_LBUTTONUP) {
            const UINT pointerId = pointer ? GET_POINTERID_WPARAM(key) : 0;
            if (ncPointer) {
                POINTER_INFO info{};
                if (GetPointerInfo(pointerId, &info)) {
                    if (!(info.pointerFlags & POINTER_FLAG_PRIMARY)) return false;
                } else if (pointerId != hotPointerId_) return false;
            } else if (pointer && !(HIWORD(key) & POINTER_MESSAGE_FLAG_PRIMARY)) return false;
            const auto nativeHit = ncMouse ? key : ncPointer ? HIWORD(key) : 0;
            int hit = nativeHit == HTMINBUTTON ? 0 : nativeHit == HTMAXBUTTON ? 1 : nativeHit == HTCLOSE ? 2 : -1;
            if (hit < 0 && (source == buttons_ || armedButton_ >= 0)) {
                POINT p{static_cast<short>(LOWORD(location)),static_cast<short>(HIWORD(location))};
                if (pointer || ncMouse || ClientToScreen(source,&p)) {
                    const int x=p.x-bounds_.left-glyphLeft_, y=p.y-bounds_.top-glyphTop_;
                    if (x>=0 && x<glyphWidth_ && y>=0 && y<glyphHeight_) hit=x*3/glyphWidth_;
                }
            }
            const UINT leave=pointer?WM_POINTERLEAVE:ncMouse?WM_NCMOUSELEAVE:WM_MOUSELEAVE;
            if (hit>=0 && !pointer && (hotSource_!=source || leaveMessage_!=leave)) {
                TRACKMOUSEEVENT track{sizeof(TRACKMOUSEEVENT),DWORD(TME_LEAVE|(ncMouse?TME_NONCLIENT:0)),source,0};
                if (!TrackMouseEvent(&track)) hit = -1;
            }
            hotPointerId_ = hit >= 0 ? pointerId : 0;
            hotButton_=hit;
            hotSource_=hit>=0?source:nullptr;
            leaveMessage_=leave;
            if (message==WM_NCLBUTTONDOWN || message==WM_LBUTTONDOWN || message==WM_POINTERDOWN || message==WM_NCPOINTERDOWN)
                armedButton_=hit;
            if (message==WM_NCLBUTTONUP || message==WM_LBUTTONUP || message==WM_POINTERUP || message==WM_NCPOINTERUP ||
                (message==WM_MOUSEMOVE && !(key&MK_LBUTTON))) armedButton_=-1;
        } else if (message==WM_MOUSELEAVE || message==WM_NCMOUSELEAVE || message==WM_POINTERLEAVE) {
            if (source!=hotSource_ || message!=leaveMessage_ ||
                (message==WM_POINTERLEAVE && GET_POINTERID_WPARAM(key) != hotPointerId_)) return false;
            hotButton_=-1; hotSource_=nullptr; hotPointerId_=0;
        } else if (message==WM_CANCELMODE || message==WM_CAPTURECHANGED || message==WM_POINTERCAPTURECHANGED ||
                   message==WM_NCDESTROY || (message==WM_ACTIVATE && LOWORD(key)==WA_INACTIVE)) {
            hotButton_=armedButton_=-1; hotSource_=nullptr; hotPointerId_=0;
        } else return false;
        return oldHot!=hotButton_ || oldDown!=(hotButton_>=0 && hotButton_==armedButton_);
    }
    bool close() noexcept {
        hotButton_=armedButton_=-1; hotSource_=nullptr; leaveMessage_=hotPointerId_=0;
        if (layer_ && GetPropW(layer_,layerOwnerProperty)==this && !DestroyWindow(layer_)) {
            ShowWindow(layer_,SW_HIDE);valid_=false;orderDirty_=true;return false;
        }
        layer_=buttons_=nullptr; bounds_={};orderDirty_=true;
        releaseBitmap();
        for (auto& mask : masks_) std::vector<std::uint8_t>().swap(mask);
        return true;
    }
    bool display(HWND owner,HWND buttons,RECT glyphBounds,RECT strip,bool projected,COLORREF tint,int alpha,int offset,
                 RoundedBounds ownerInside,bool highContrast) {
        if (buttons && !projected && GetParent(buttons)!=owner) return false;
        if (layer_ && (GetPropW(layer_,layerOwnerProperty)!=this || projected_!=projected || buttons_!=buttons) && !close()) return false;
        if (!layer_) {
            projected_=projected; buttons_=buttons;
            layer_=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,
                L"STATIC",nullptr,projected?WS_POPUP:WS_CHILD,0,0,0,0,owner,nullptr,GetModuleHandleW(nullptr),nullptr);
            if (!layer_) return false;
            if (!SetPropW(layer_,layerOwnerProperty,this)) {
                DestroyWindow(layer_);layer_=nullptr;return false;
            }
        }
        RECT screen=strip;
        if (buttons) UnionRect(&screen,&strip,&glyphBounds);
        const int w=screen.right-screen.left,h=screen.bottom-screen.top;
        if (!bitmap(w,h,GetDpiForWindow(owner),buttons?glyphBounds.left-screen.left:0,buttons?glyphBounds.top-screen.top:0,
                    buttons?glyphBounds.right-glyphBounds.left:0,buttons?glyphBounds.bottom-glyphBounds.top:0)) return false;
        const bool placed=EqualRect(&screen,&bounds_) && IsWindowVisible(layer_);
        Paint paint{tint,std::clamp(alpha,0,255),int(strip.top-screen.top),
                    alpha?std::clamp(int(strip.bottom-screen.top)+offset,0,h):0,-1,false,!!IsZoomed(owner),
                    GetAncestor(GetForegroundWindow(),GA_ROOTOWNER)==owner,ownerInside.relative(screen)};
        paint.highContrast=highContrast;
        paint.foreground=highContrast?GetSysColor(paint.active?COLOR_CAPTIONTEXT:COLOR_INACTIVECAPTIONTEXT):
            (paint.active?RGB(255,255,255):RGB(196,196,196));
        if (highContrast) {paint.highlight=GetSysColor(COLOR_HIGHLIGHT);paint.highlightText=GetSysColor(COLOR_HIGHLIGHTTEXT);}
        if (projected_ && buttons && glyphWidth_) {
            paint.hot=hotButton_;
            paint.down=hotButton_>=0 && hotButton_==armedButton_;
        }
        if (!valid_ || paint!=previous_) {
            const auto background=over(0,tint,paint.alpha);
            for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
                const auto index=static_cast<size_t>(y)*w+x;
                auto color=y>=paint.start && y<paint.band?background:0u;
                const int local=x-glyphLeft_;
                if (projected_ && local>=0 && local<glyphWidth_) {
                    const int button=local*3/glyphWidth_;
                    if (paint.hot==button && y>=glyphTop_ && y<glyphTop_+glyphHeight_)
                        color=highContrast?over(color,paint.highlight,255):button==2?over(color,paint.down?RGB(175,41,31):RGB(196,43,28),255)
                                       :over(color,RGB(255,255,255),paint.down?16:24);
                    const int glyph=button==0?0:button==2?3:paint.zoom?2:1;
                    const auto ink=paint.hot==button && highContrast?paint.highlightText:
                        paint.hot==2 && button==2?RGB(255,255,255):paint.foreground;
                    color=over(color,ink,masks_[glyph][size_t(y)*glyphWidth_+local]);
                }
                const auto coverage=paint.outline.coverage(x,y);
                if (coverage!=255) {
                    const auto scale=[&](unsigned channel){return (channel*coverage+127)/255;};
                    color=scale(color>>24)<<24 | scale((color>>16)&255)<<16 | scale((color>>8)&255)<<8 | scale(color&255);
                }
                pixels_[index]=color;
            }
            BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
            POINT origin{}; SIZE size{w,h};
            // A projected popup uses screen coordinates. Size and position its
            // new bitmap together when the left or top resize edge moves.
            POINT screenOrigin{screen.left,screen.top};
            POINT* destination = projected_ && !placed ? &screenOrigin : nullptr;
            if (!UpdateLayeredWindow(layer_,nullptr,destination,&size,dc_,&origin,0,&blend,ULW_ALPHA)) return false;
            previous_=paint;valid_=true;
        }
        if (!placed || orderDirty_) {
            POINT pt{screen.left,screen.top};
            if (!projected_ && !ScreenToClient(owner,&pt)) return false;
            const auto flags=SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_SHOWWINDOW;
            const bool reorder=orderDirty_ || !IsWindowVisible(layer_);
            // The tint belongs above the owner's thumbnail and below its owned
            // XAML popups, so it cannot darken the Back button or title text.
            HWND after=buttons?buttons:HWND_TOP;
            if (reorder && projected_) {
                after=GetWindow(owner,GW_HWNDPREV);
                if (after==layer_) after=GetWindow(layer_,GW_HWNDPREV);
                if (!after || (GetWindowLongPtrW(after,GWL_EXSTYLE)&WS_EX_TOPMOST)) after=HWND_TOP;
            }
            if (!SetWindowPos(layer_,after,pt.x,pt.y,w,h,flags | (reorder?0:SWP_NOZORDER))) return false;
            bounds_=screen;orderDirty_=false;
        }
        return true;
    }
};
}

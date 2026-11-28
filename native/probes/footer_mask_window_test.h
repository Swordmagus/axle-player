#pragma once

#include <windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include "../ui_winui/video_chrome.h"
#include <cstdio>

namespace media::presentation {

// The lower native window procedure samples the mask as the resized popup
// receives WM_WINDOWPOSCHANGED. Checking after EndDeferWindowPos would also
// pass on the old implementation, because the outer caller repaired it later.
struct FooterMaskWindowProbe {
    struct Observation {
        VideoChrome::Strip* strip{};
        RECT expectedSite{}, expectedClip{};
        bool sawResize{}, clippedDuringResize{};
    };

    static LRESULT CALLBACK siteProc(HWND site,UINT msg,WPARAM w,LPARAM l) {
        if (msg==WM_NCCREATE && l) {
            auto create=reinterpret_cast<CREATESTRUCTW*>(l);
            SetWindowLongPtrW(site,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto observed=reinterpret_cast<Observation*>(GetWindowLongPtrW(site,GWLP_USERDATA));
        if (msg==WM_WINDOWPOSCHANGED && l && observed && observed->strip && !observed->strip->changingFooterRegion &&
            !(reinterpret_cast<WINDOWPOS*>(l)->flags&SWP_NOSIZE)) {
            RECT siteBounds{}, actualClip{};
            if (GetWindowRect(site,&siteBounds) && EqualRect(&siteBounds,&observed->expectedSite)) {
                observed->sawResize=true;
                observed->clippedDuringResize=GetWindowRgnBox(site,&actualClip)==SIMPLEREGION &&
                    EqualRect(&actualClip,&observed->expectedClip);
            }
        }
        return DefWindowProcW(site,msg,w,l);
    }

    struct Window {
        HWND value{};
        ~Window(){if (value) DestroyWindow(value);}
    };
    struct Region {
        HRGN value{};
        ~Region(){if (value) DeleteObject(value);}
    };
    static bool transferRegion(HWND window,Region& shape) {
        if (!shape.value || !SetWindowRgn(window,shape.value,FALSE)) return false;
        shape.value=nullptr;
        return true;
    }

    static bool contract(bool foreign) {
        constexpr auto style=WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW;
        constexpr UINT placement=SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOOWNERZORDER;
        Window owner{CreateWindowExW(style,L"STATIC",L"",WS_POPUP,90,80,300,240,
                                      nullptr,nullptr,GetModuleHandleW(nullptr),nullptr)};
        Observation observed{};
        VideoChrome::Strip strip;
        Window site{CreateWindowExW(style,L"MediaPlayerTestFooterSite",L"",WS_POPUP,80,270,320,65,
                                     owner.value,nullptr,GetModuleHandleW(nullptr),&observed)};
        if (!owner.value || !site.value) return false;
        strip.native=site.value;
        strip.owner=owner.value;
        strip.nativeDpi=GetDpiForWindow(owner.value);
        strip.pinned=true;
        if (!GetWindowRect(site.value,&strip.pinnedBounds) ||
            !VideoChrome::screenClient(owner.value,strip.ownerAtPin)) return false;
        if (!SetPropW(site.value,VideoChrome::stripProperty,&strip) ||
            !SetWindowSubclass(site.value,VideoChrome::stripPositionProc,reinterpret_cast<UINT_PTR>(&strip),
                               reinterpret_cast<DWORD_PTR>(&strip))) return false;
        observed.strip=&strip;
        VideoChrome::clipFooterWindow(strip,strip.ownerAtPin,strip.pinnedBounds);
        RECT wideMask{};
        if (!strip.ownsFooterRegion || GetWindowRgnBox(site.value,&wideMask)!=SIMPLEREGION ||
            wideMask.left!=10 || wideMask.right!=310) return false;

        Region foreignShape{CreateRoundRectRgn(2,3,244,53,19,19)};
        if (foreign) {
            Region replacement{CreateRectRgn(0,0,0,0)};
            if (!foreignShape.value || !replacement.value ||
                CombineRgn(replacement.value,foreignShape.value,nullptr,RGN_COPY)==ERROR ||
                !transferRegion(site.value,replacement)) return false;
        }
        if (!SetWindowPos(owner.value,nullptr,90,80,150,170,placement) ||
            !VideoChrome::screenClient(owner.value,strip.ownerAtPin)) return false;
        observed.expectedSite={80,200,250,265};
        observed.expectedClip={10,0,160,50};
        strip.pinnedBounds=observed.expectedSite;
        auto batch=BeginDeferWindowPos(1);
        if (!batch) return false;
        batch=DeferWindowPos(batch,site.value,nullptr,80,200,170,65,placement);
        if (!batch || !EndDeferWindowPos(batch) || !observed.sawResize) return false;
        Region actual{CreateRectRgn(0,0,0,0)};
        if (!actual.value) return false;
        if (foreign) {
            bool retained=GetWindowRgn(site.value,actual.value)==COMPLEXREGION &&
                          EqualRgn(actual.value,foreignShape.value);
            VideoChrome::forgetNative(strip);
            return retained && GetWindowRgn(site.value,actual.value)==COMPLEXREGION &&
                   EqualRgn(actual.value,foreignShape.value);
        }
        bool fits=observed.clippedDuringResize && GetWindowRgn(site.value,actual.value)==SIMPLEREGION &&
                  PtInRegion(actual.value,159,20) && !PtInRegion(actual.value,160,20) &&
                  !PtInRegion(actual.value,9,20);
        VideoChrome::forgetNative(strip);
        RECT detached{};
        return fits && GetWindowRgnBox(site.value,&detached)==ERROR;
    }

    static int run() {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW type{};
        type.lpfnWndProc=siteProc;
        type.hInstance=GetModuleHandleW(nullptr);
        type.lpszClassName=L"MediaPlayerTestFooterSite";
        const bool registered=RegisterClassW(&type)!=0;
        if (!registered && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return 2;
        const bool owned=contract(false);
        const bool foreign=contract(true);
        if (registered) UnregisterClassW(type.lpszClassName,type.hInstance);
        std::printf("owned_mask_tight_inside_resize=%d foreign_region_preserved=%d\n",int(owned),int(foreign));
        return owned && foreign ? 0 : 1;
    }
};
}

#ifdef MEDIA_TEST_FOOTER_MASK_STANDALONE
int main() { return media::presentation::FooterMaskWindowProbe::run(); }
#endif

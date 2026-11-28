#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <windows.h>
#include <commctrl.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include "playback_corners.h"
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.Foundation.Collections.h>

namespace media::presentation {

// WinUI windowed popups are composited above an HWND presenter. The elements
// in these two strips are the same controls that the library normally hosts.
// The moving picture never enters a XAML brush or a CPU buffer.
class VideoChrome {
#ifdef MEDIA_TEST_FOOTER_MASK
    friend struct FooterMaskWindowProbe;
#endif
    using Grid = winrt::Microsoft::UI::Xaml::Controls::Grid;
    using Border = winrt::Microsoft::UI::Xaml::Controls::Border;
    using Popup = winrt::Microsoft::UI::Xaml::Controls::Primitives::Popup;
    using Clip = winrt::Microsoft::UI::Xaml::Media::RectangleGeometry;
    using Visibility = winrt::Microsoft::UI::Xaml::Visibility;
    struct Strip {
        Popup popup{nullptr};
        Border viewport{nullptr};
        Grid silhouette{nullptr};
        winrt::Microsoft::UI::Composition::RectangleClip corners{nullptr};
        RoundedBounds clipBounds{};
        double clipScale{};
        HWND native{};
        UINT nativeDpi{};
        RECT offset{}, pinnedBounds{}, ownerAtPin{};
        HWND owner{};
        bool pinned{};
        bool presenterGuard{};
        bool presenterContentReady{}, presenterLayoutMeasured{}, presenterSuspended{};
        RECT footerRegion{};
        bool ownsFooterRegion{};
        bool changingFooterRegion{};
#ifdef MEDIA_TEST_TITLE_MENUS
        ULONGLONG lastPositionMessage{},lastRegionReplaced{};
        int regionAfterPosition{-1};
        HWND releasedRegionHost{};
        unsigned releasedRegions{};
#endif
        ULONGLONG nextLookup{};
        Grid layers{nullptr};
        Grid backdropHost{nullptr};
        Border backdrop{nullptr};
        Clip clip{nullptr};
        Grid control{nullptr};
        uint32_t index{};
    };
    Grid root_{nullptr};
    Strip title_, footer_;
    winrt::Microsoft::UI::Xaml::Thickness titleMargin_{};
    bool ready_{};
    bool restoringGeometry_{};
    RECT revealOwner_{}, revealTitle_{}, revealFooter_{};
    double revealScale_{};
    unsigned revealFrames_{};
    bool previousFrameFit_{};
    std::uint64_t presenterGeneration_{}, presenterLayoutRevision_{};

    void take(Strip& strip, Grid const& element, bool separateBackground = false) {
        if (!root_.Children().IndexOf(element, strip.index))
            throw winrt::hresult_illegal_method_call();
        strip.popup = Popup();
        strip.popup.HorizontalAlignment(winrt::Microsoft::UI::Xaml::HorizontalAlignment::Left);
        strip.popup.VerticalAlignment(winrt::Microsoft::UI::Xaml::VerticalAlignment::Top);
        Grid::SetRowSpan(strip.popup, 3);
        root_.Children().Append(strip.popup);
        strip.popup.ShouldConstrainToRootBounds(false);
        strip.popup.IsLightDismissEnabled(false);
        strip.viewport = Border();
        strip.clip = Clip();
        strip.viewport.Clip(strip.clip);
        strip.silhouette=Grid();
        strip.silhouette.Children().Append(strip.viewport);
        strip.popup.Child(strip.silhouette);
        strip.control = element;
        root_.Children().RemoveAt(strip.index);
        if (separateBackground) {
            strip.layers = Grid();
            strip.backdrop = Border();
            strip.backdrop.IsHitTestVisible(false);
            strip.backdropHost=Grid();
            strip.backdropHost.IsHitTestVisible(false);
            strip.backdropHost.Children().Append(strip.backdrop);
            strip.layers.Children().Append(strip.backdropHost);
            strip.layers.Children().Append(element);
            strip.viewport.Child(strip.layers);
        } else strip.viewport.Child(element);
    }
    // A windowed Popup can commit its new XAML offset one presentation later
    // than its owner. Bind only an unambiguous, settled strip on our UI thread.
    // The per-HWND marker also detects destruction and handle reuse.
    static constexpr wchar_t stripProperty[] = L"MediaPlayer.PlaybackStrip";
    static bool screenClient(HWND owner,RECT& current) noexcept {
        if (!GetClientRect(owner,&current)) return false;
        SetLastError(ERROR_SUCCESS);
        return MapWindowPoints(owner,nullptr,reinterpret_cast<POINT*>(&current),2) || GetLastError()==ERROR_SUCCESS;
    }
    static bool ownerStillAtPin(const Strip& strip) noexcept {
        RECT current{};
        return screenClient(strip.owner,current) && EqualRect(&current,&strip.ownerAtPin);
    }
    static LRESULT CALLBACK stripPositionProc(HWND host,UINT msg,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR data) {
        auto& strip=*reinterpret_cast<Strip*>(data);
        if (msg==WM_NCDESTROY) {
            RemoveWindowSubclass(host,stripPositionProc,id);
            if (GetPropW(host,stripProperty)==&strip) RemovePropW(host,stripProperty);
            strip.native=nullptr;
            strip.pinned=false;
            strip.presenterGuard=false;
            strip.presenterSuspended=false;
            strip.ownsFooterRegion=false;
            strip.nextLookup=0;
        } else if (msg==WM_WINDOWPOSCHANGING && l && strip.presenterGuard && host==strip.native &&
                   GetWindow(host,GW_OWNER)==strip.owner) {
            auto& pos=*reinterpret_cast<WINDOWPOS*>(l);
            if (!(pos.flags&SWP_HIDEWINDOW)) {
                RECT actual{};
                const auto& target=strip.pinnedBounds;
                bool fit=false;
                if (strip.pinned && ownerStillAtPin(strip) && GetWindowRect(host,&actual)) {
                    const LONG x=pos.flags&SWP_NOMOVE ? actual.left : pos.x;
                    const LONG y=pos.flags&SWP_NOMOVE ? actual.top : pos.y;
                    const LONG w=pos.flags&SWP_NOSIZE ? actual.right-actual.left : pos.cx;
                    const LONG h=pos.flags&SWP_NOSIZE ? actual.bottom-actual.top : pos.cy;
                    const RECT proposed{x,y,x+w,y+h};
                    fit=EqualRect(&proposed,&target);
                    if (!fit && EqualRect(&actual,&target)) {
                        // A delayed WinUI request cannot move a fitted, visible
                        // fullscreen footer back to the old window's geometry.
                        pos.flags|=SWP_NOMOVE|SWP_NOSIZE;
                        fit=true;
                    }
                }
                if (!fit || !strip.presenterContentReady) {
                    pos.flags&=~SWP_SHOWWINDOW;
                    pos.flags|=SWP_HIDEWINDOW;
                } else if (!IsWindowVisible(host)) {
                    pos.flags|=SWP_SHOWWINDOW;
                }
            }
        } else if (msg==WM_WINDOWPOSCHANGING && l && strip.pinned && host==strip.native &&
                   GetWindow(host,GW_OWNER)==strip.owner && GetDpiForWindow(strip.owner)==strip.nativeDpi) {
            // The XAML island may submit a stale layout after the parent has
            // accepted a newer resize. Keep this calibrated strip's placement
            // coherent until the next parent geometry, including between ticks.
            auto& pos=*reinterpret_cast<WINDOWPOS*>(l);
            RECT current{};
            const auto& old=strip.ownerAtPin;
            if (!(pos.flags&SWP_HIDEWINDOW) && screenClient(strip.owner,current) &&
                current.right-current.left==old.right-old.left && current.bottom-current.top==old.bottom-old.top) {
                // The owner can already be at its accepted screen origin while
                // WinUI is positioning this popup inside DefSubclassProc.
                RECT rect=strip.pinnedBounds;
                OffsetRect(&rect,current.left-old.left,current.top-old.top);
                if (!(pos.flags&SWP_NOMOVE)) {pos.x=rect.left;pos.y=rect.top;}
                if (!(pos.flags&SWP_NOSIZE)) {pos.cx=rect.right-rect.left;pos.cy=rect.bottom-rect.top;}
            }
        }
        if (msg==WM_WINDOWPOSCHANGED && l && !(reinterpret_cast<WINDOWPOS*>(l)->flags&SWP_NOSIZE) &&
            strip.ownsFooterRegion && !strip.changingFooterRegion && strip.pinned &&
            host==strip.native && GetPropW(host,stripProperty)==&strip && GetWindow(host,GW_OWNER)==strip.owner) {
            // The popup can already be compact while its own mask still exposes
            // the previous rail in WinUI's transparent edge. Tighten it before
            // the site processes this size, including inside a deferred batch.
            RECT overlap{}, actual{};
            const RECT desired=footerClip(strip.ownerAtPin,strip.pinnedBounds);
            if (!EqualRect(&desired,&strip.footerRegion) &&
                IntersectRect(&overlap,&desired,&strip.footerRegion) && EqualRect(&overlap,&desired) &&
                ownerStillAtPin(strip) && GetWindowRect(host,&actual) && EqualRect(&actual,&strip.pinnedBounds))
                clipFooterWindow(strip,strip.ownerAtPin,actual);
        }
        const LRESULT result=DefSubclassProc(host,msg,w,l);
#ifdef MEDIA_TEST_TITLE_MENUS
        if (msg==WM_WINDOWPOSCHANGED && GetPropW(host,stripProperty)==reinterpret_cast<Strip*>(data)) {
            RECT observed{};
            strip.lastPositionMessage=GetTickCount64();
            strip.regionAfterPosition=GetWindowRgnBox(host,&observed);
        }
#endif
        // A popup-site layout can remove the window region after accepting
        // our position. Repair only a missing mask on the same bound footer.
        if (msg==WM_WINDOWPOSCHANGED && GetPropW(host,stripProperty)==reinterpret_cast<Strip*>(data) &&
            strip.ownsFooterRegion && !strip.changingFooterRegion && strip.pinned) {
            RECT region{},site{};
            if (GetWindowRgnBox(host,&region)==ERROR && ownerStillAtPin(strip) &&
                GetWindowRect(host,&site) && EqualRect(&site,&strip.pinnedBounds))
                clipFooterWindow(strip,strip.ownerAtPin,site);
        }
        return result;
    }
    static void releaseFooterRegion(Strip& strip) noexcept {
        if (strip.native && strip.ownsFooterRegion) {
            RECT region{};
            if (GetWindowRgnBox(strip.native,&region)==SIMPLEREGION &&
                EqualRect(&region,&strip.footerRegion)) {
                strip.changingFooterRegion=true;
#ifdef MEDIA_TEST_TITLE_MENUS
                if (SetWindowRgn(strip.native,nullptr,IsWindowVisible(strip.native))) {
                    strip.releasedRegionHost=strip.native;
                    ++strip.releasedRegions;
                }
#else
                SetWindowRgn(strip.native,nullptr,IsWindowVisible(strip.native));
#endif
                strip.changingFooterRegion=false;
            }
        }
        strip.ownsFooterRegion=false;
    }
    static void forgetNative(Strip& strip) noexcept {
        strip.pinned=false;
        strip.presenterGuard=false;
        strip.presenterSuspended=false;
        if (strip.native && GetPropW(strip.native,stripProperty)==&strip) {
            RemoveWindowSubclass(strip.native,stripPositionProc,reinterpret_cast<UINT_PTR>(&strip));
            RemovePropW(strip.native,stripProperty);
            releaseFooterRegion(strip);
        }
        strip.native=nullptr;
        strip.owner=nullptr;
        strip.nextLookup=0;
        strip.ownsFooterRegion=false;
    }
    static RECT footerClip(const RECT& ownerClient,const RECT& site) noexcept {
        const LONG width=site.right-site.left, height=site.bottom-site.top;
        if (width<=0 || height<=0) return {};
        return {std::clamp<LONG>(ownerClient.left-site.left,0,width),
                std::clamp<LONG>(ownerClient.top-site.top,0,height),
                std::clamp<LONG>(ownerClient.right-site.left,0,width),
                std::clamp<LONG>(ownerClient.bottom-site.top,0,height)};
    }
    static void clipFooterWindow(Strip& strip,const RECT& ownerClient,const RECT& site) noexcept {
        // WinUI's window includes transparent decoration around the arranged
        // footer. A stale composition can otherwise paint its old seek rail
        // into that padding after the smaller HWND placement has been accepted.
        const LONG width=site.right-site.left, height=site.bottom-site.top;
        if (strip.changingFooterRegion || width<=0 || height<=0) return;
        const RECT desired=footerClip(ownerClient,site);
        if (!strip.ownsFooterRegion && desired.left==0 && desired.top==0 &&
            desired.right==width && desired.bottom==height) return;
        RECT previous{};
        const int shape=GetWindowRgnBox(strip.native,&previous);
        if (shape!=ERROR && (!strip.ownsFooterRegion || shape!=SIMPLEREGION ||
                            !EqualRect(&previous,&strip.footerRegion))) {
            // A framework-provided window shape belongs to its owner.
#ifdef MEDIA_TEST_TITLE_MENUS
            if (strip.ownsFooterRegion) strip.lastRegionReplaced=GetTickCount64();
#endif
            strip.ownsFooterRegion=false;
            return;
        }
        if (shape==SIMPLEREGION && EqualRect(&desired,&previous)) return;
        HRGN clip=CreateRectRgnIndirect(&desired);
        if (!clip) return;
        // SetWindowRgn can synchronously dispatch window-position messages.
        const HWND siteWindow=strip.native;
        strip.changingFooterRegion=true;
        if (SetWindowRgn(siteWindow,clip,TRUE)) {
            strip.ownsFooterRegion=strip.native==siteWindow && GetPropW(siteWindow,stripProperty)==&strip;
            strip.footerRegion=desired;
        } else DeleteObject(clip);
        strip.changingFooterRegion=false;
    }
    bool alignNative(Strip& strip,HWND owner,const RECT& ownerClient,RECT content,double scale,bool mayBind) {
        if (strip.changingFooterRegion || !strip.popup || !strip.popup.IsOpen() || !strip.viewport.IsLoaded() ||
            strip.viewport.Visibility()!=Visibility::Visible || IsRectEmpty(&content)) return false;
        const UINT dpi=GetDpiForWindow(owner);
        if (strip.native && (strip.nativeDpi!=dpi || GetPropW(strip.native,stripProperty)!=&strip ||
                            GetWindow(strip.native,GW_OWNER)!=owner))
            forgetNative(strip);
        if (!strip.native) {
            const auto now=GetTickCount64();
            if (!mayBind || (!restoringGeometry_ && now<strip.nextLookup)) return false;
            strip.nextLookup=now+180;
            // During binding these must be the only windowed XAML popups.
            // A tooltip, menu or other presenter is never a strip candidate.
            try {
                for (const auto& popup:winrt::Microsoft::UI::Xaml::Media::VisualTreeHelper::GetOpenPopupsForXamlRoot(root_.XamlRoot()))
                    if (!owns(popup) && popup.IsOpen() && !popup.IsConstrainedToRootBounds()) return false;
            } catch (winrt::hresult_error const&) {return false;}
            struct Match { HWND owner,host{}; RECT target,padding{}; LONG limit; unsigned count{}; };
            Match match{owner,nullptr,content,{},std::lround(64*scale)};
            EnumThreadWindows(GetCurrentThreadId(),[](HWND h,LPARAM data)->BOOL {
                auto& m=*reinterpret_cast<Match*>(data);
                wchar_t cls[96]{};
                RECT r{};
                if (GetWindow(h,GW_OWNER)!=m.owner || GetPropW(h,stripProperty) || !IsWindowVisible(h) ||
                    !GetClassNameW(h,cls,96) || wcscmp(cls,L"Microsoft.UI.Content.PopupWindowSiteBridge") ||
                    !GetWindowRect(h,&r)) return TRUE;
                const RECT pad{m.target.left-r.left,m.target.top-r.top,r.right-m.target.right,r.bottom-m.target.bottom};
                if (std::min({pad.left,pad.top,pad.right,pad.bottom})<0 ||
                    std::max({pad.left,pad.top,pad.right,pad.bottom})>m.limit ||
                    std::abs(pad.left-pad.right)>2 || std::abs(pad.left+pad.right-pad.top-pad.bottom)>3) return TRUE;
                m.host=h; m.padding=pad; ++m.count;
                return TRUE;
            },reinterpret_cast<LPARAM>(&match));
            if (match.count!=1 || !SetPropW(match.host,stripProperty,&strip)) return false;
            if (!SetWindowSubclass(match.host,stripPositionProc,reinterpret_cast<UINT_PTR>(&strip),
                                   reinterpret_cast<DWORD_PTR>(&strip))) {
                RemovePropW(match.host,stripProperty);
                return false;
            }
            strip.native=match.host;
            strip.owner=owner;
            strip.nativeDpi=dpi;
            strip.offset=match.padding;
        }
        const RECT desired{content.left-strip.offset.left,content.top-strip.offset.top,
            content.right+strip.offset.right,content.bottom+strip.offset.bottom};
        RECT actual{};
        if (!GetWindowRect(strip.native,&actual)) return false;
        strip.pinnedBounds=desired;
        strip.ownerAtPin=ownerClient;
        strip.pinned=true;
        if (!EqualRect(&desired,&actual) && !SetWindowPos(strip.native,nullptr,desired.left,desired.top,
            desired.right-desired.left,desired.bottom-desired.top,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER)) {
            strip.pinned=false;
            return false;
        }
        if (&strip==&footer_ && strip.native && strip.pinned) clipFooterWindow(strip,ownerClient,desired);
        return strip.pinned;
    }
    void restore(Strip& strip) {
        forgetNative(strip);
        if (strip.popup) {
            strip.popup.IsOpen(false);
            if (strip.layers) strip.layers.Children().Clear();
            if (strip.viewport && strip.viewport.Child()) strip.viewport.Child(nullptr);
            strip.popup.Child(nullptr);
            uint32_t at{};
            if (root_.Children().IndexOf(strip.popup, at)) root_.Children().RemoveAt(at);
        }
        if (strip.control) {
            uint32_t at{};
            if (!root_.Children().IndexOf(strip.control, at))
                root_.Children().InsertAt(std::min(strip.index, root_.Children().Size()), strip.control);
        }
        strip = {};
    }
    static void place(Strip& strip, double left, double top, double width, double height, bool shown) {
        if (!strip.popup) return;
        if (width <= 0 || height <= 0 || !shown) {
            forgetNative(strip);
            if (strip.popup.IsOpen()) strip.popup.IsOpen(false);
            return;
        }
        if (strip.viewport.Width() != width || strip.viewport.Height() != height) {
            strip.viewport.Width(width);
            strip.viewport.Height(height);
            strip.clip.Rect({0, 0, static_cast<float>(width), static_cast<float>(height)});
        }
        if (strip.popup.HorizontalOffset() != left) strip.popup.HorizontalOffset(left);
        if (strip.popup.VerticalOffset() != top) strip.popup.VerticalOffset(top);
        if (!strip.popup.IsOpen()) {
            strip.popup.IsOpen(true);
            if (strip.popup.IsConstrainedToRootBounds()) throw winrt::hresult_error(E_NOTIMPL);
        }
    }
    void setGeometryVeil(bool hidden) {
        restoringGeometry_=hidden;
        previousFrameFit_=false;
        revealFrames_=0;
        revealScale_=0.;
        for (auto* strip : {&title_,&footer_}) if (strip->silhouette) {
            // Keep layout measurable. The transport animator owns the inner
            // control's opacity and translation; never overwrite that state.
            strip->silhouette.Opacity(hidden ? 0. : 1.);
            strip->silhouette.IsHitTestVisible(!hidden);
        }
    }
    std::optional<RECT> elementPixels(const winrt::Microsoft::UI::Xaml::FrameworkElement& view,const RECT& owner,double scale) const {
        if (!view.IsLoaded() || !(scale>0)) return {};
        try {
            const auto r=view.TransformToVisual(root_).TransformBounds(
                {0,0,float(view.ActualWidth()),float(view.ActualHeight())});
            return RECT{owner.left+std::lround(r.X*scale),owner.top+std::lround(r.Y*scale),
                        owner.left+std::lround((r.X+r.Width)*scale),owner.top+std::lround((r.Y+r.Height)*scale)};
        } catch (winrt::hresult_error const&) {return {};}
    }
    bool stripFits(const Strip& strip,const RECT& expected) const {
        if (IsRectEmpty(&expected)) return !strip.popup.IsOpen();
        if (!strip.popup.IsOpen()) return false;
        if (strip.viewport.Visibility()!=Visibility::Visible) return true;
        const auto viewport=elementPixels(strip.viewport,revealOwner_,revealScale_);
        if (!viewport || std::abs(viewport->left-expected.left)>1 || std::abs(viewport->top-expected.top)>1 ||
            std::abs(viewport->right-expected.right)>1 || std::abs(viewport->bottom-expected.bottom)>1) return false;
        // A logical popup can remain open while its recycled desktop HWND is hidden.
        RECT actual{};
        return strip.native && strip.pinned && GetPropW(strip.native,stripProperty)==&strip &&
            GetWindow(strip.native,GW_OWNER)==strip.owner && IsWindowVisible(strip.native) &&
            ownerStillAtPin(strip) && GetWindowRect(strip.native,&actual) && EqualRect(&actual,&strip.pinnedBounds);
    }

  public:
    ~VideoChrome() {forgetNative(title_);forgetNative(footer_);}
    VideoChrome()=default;
    VideoChrome(const VideoChrome&)=delete;
    VideoChrome& operator=(const VideoChrome&)=delete;
    bool active() const noexcept { return ready_; }
    bool stripsSettled() const {
        return (title_.pinned || title_.viewport.Visibility()==Visibility::Collapsed) &&
               (footer_.pinned || footer_.viewport.Visibility()==Visibility::Collapsed);
    }
#ifdef MEDIA_TEST_TITLE_MENUS
    struct FooterRegionWitness {
        bool owns,pinned,ownerMatches,siteMatches;
        ULONGLONG lastPositionMessage,lastReplacement;
        int regionAfterPosition;
        HWND releasedRegionHost;
        unsigned releasedRegions;
    };
    FooterRegionWitness footerRegionWitness() const noexcept {
        RECT site{};
        return {footer_.ownsFooterRegion,footer_.pinned,ownerStillAtPin(footer_),
            GetWindowRect(footer_.native,&site) && EqualRect(&site,&footer_.pinnedBounds),
            footer_.lastPositionMessage,footer_.lastRegionReplaced,footer_.regionAfterPosition,
            footer_.releasedRegionHost,footer_.releasedRegions};
    }
#endif
    Border titleBackdrop() const noexcept { return title_.backdrop; }
    Border titleViewport() const noexcept { return title_.viewport; }
    void useNativeTitleFill(bool use) {
        if (title_.backdropHost && title_.backdropHost.Opacity()!=(use?0.:1.))
            title_.backdropHost.Opacity(use?0.:1.);
    }
    bool titleShown() const {
        return ready_ && !restoringGeometry_ && title_.popup.IsOpen() && title_.viewport.Visibility()==Visibility::Visible;
    }
    bool restoringGeometry() const noexcept {return restoringGeometry_;}
    bool contentsAtPopupOrigins(double scale) const noexcept {
        if (!(scale>0)) return false;
        try {
            for (const auto* strip : {&title_,&footer_}) {
                if (!strip->viewport || !strip->silhouette || !strip->viewport.IsLoaded()) return false;
                if (strip->viewport.Visibility()!=Visibility::Visible) continue;
                // Native coordinates can already fit while a popup's contents
                // still have an independent translation from a prior restore.
                const auto origin=strip->viewport.TransformToVisual(strip->silhouette).TransformPoint({0,0});
                if (!(std::abs(origin.X*scale)<=1 && std::abs(origin.Y*scale)<=1)) return false;
            }
            return true;
        } catch (winrt::hresult_error const&) {return false;}
    }
    bool placePinnedStrips(HWND owner,std::optional<LONG> footerHeight={}) noexcept {
        if (restoringGeometry_ || !title_.pinned || !footer_.pinned ||
            !EqualRect(&title_.ownerAtPin,&footer_.ownerAtPin)) return false;
        const auto& old=title_.ownerAtPin;
        RECT current{};
        if (!screenClient(owner,current) || IsRectEmpty(&current) ||
            MonitorFromRect(&current,MONITOR_DEFAULTTONEAREST)!=MonitorFromRect(&old,MONITOR_DEFAULTTONEAREST)) return false;
        const LONG dx=current.left-old.left, dy=current.top-old.top;
        const LONG dw=(current.right-current.left)-(old.right-old.left);
        const LONG dh=(current.bottom-current.top)-(old.bottom-old.top);
        if ((!dw && !dh && !dx && !dy) || ((dw || dh) && !footerHeight)) return false;
        const UINT dpi=GetDpiForWindow(owner);
        const HWND parent=GetAncestor(owner,GA_PARENT);
        for (auto* strip : {&title_,&footer_}) {
            const HWND site=strip->native;
            if (!site || !dpi || strip->owner!=owner || strip->nativeDpi!=dpi ||
                GetPropW(site,stripProperty)!=strip || GetWindow(site,GW_OWNER)!=owner ||
                (GetWindowLongPtrW(site,GWL_STYLE)&WS_CHILD) || GetAncestor(site,GA_PARENT)!=parent ||
                !IsWindowVisible(site)) return false;
        }
        RECT title=title_.pinnedBounds, footer=footer_.pinnedBounds;
        OffsetRect(&title,dx,dy);
        OffsetRect(&footer,dx,dy+dh);
        title.right+=dw;
        footer.right+=dw;
        if (footerHeight) {
            if (*footerHeight<=0 || title.right-title.left<=title_.offset.left+title_.offset.right ||
                footer.right-footer.left<=footer_.offset.left+footer_.offset.right) return false;
            footer.top=footer.bottom-footer_.offset.bottom-*footerHeight-footer_.offset.top;
        }
        const UINT flags=SWP_NOZORDER|SWP_NOOWNERZORDER|SWP_NOACTIVATE|(footerHeight?0:SWP_NOSIZE);
        auto batch=BeginDeferWindowPos(2);
        if (batch) batch=DeferWindowPos(batch,title_.native,nullptr,title.left,title.top,title.right-title.left,
                                         title.bottom-title.top,flags);
        if (batch) batch=DeferWindowPos(batch,footer_.native,nullptr,footer.left,footer.top,footer.right-footer.left,
                                         footer.bottom-footer.top,flags);
        if (!batch) return false;
        // The strip hooks run inside EndDeferWindowPos. Publish both new targets
        // before either hook can replace its accepted bounds with an older pin.
        title_.ownerAtPin=footer_.ownerAtPin=current;
        title_.pinnedBounds=title;
        footer_.pinnedBounds=footer;
        if (EndDeferWindowPos(batch)) {
            if (footerHeight && footer_.native && footer_.pinned) clipFooterWindow(footer_,current,footer);
            return true;
        }
        title_.pinned=footer_.pinned=false;
        return false;
    }
    void holdGeometryReveal() {setGeometryVeil(true);}
    void finishGeometryReveal() {if (restoringGeometry_) setGeometryVeil(false);}
    enum class RevealResult { waiting, visible, reopen, useInline };
    RevealResult onGeometryRender(Grid const& progress) {
        bool fit=revealScale_>0 && stripFits(title_,revealTitle_) && stripFits(footer_,revealFooter_);
        if (fit && !IsRectEmpty(&revealFooter_) && footer_.viewport.Visibility()==Visibility::Visible &&
            progress.Visibility()==Visibility::Visible) {
            const auto rail=elementPixels(progress,revealOwner_,revealScale_);
            const auto margin=progress.Margin();
            const LONG l=revealFooter_.left+std::lround(margin.Left*revealScale_);
            const LONG r=revealFooter_.right-std::lround(margin.Right*revealScale_);
            fit=rail && std::abs(rail->left-l)<=1 && std::abs(rail->right-r)<=1 &&
                std::abs(rail->top-revealFooter_.top)<=1 && rail->bottom<=revealFooter_.bottom+1;
        }
        // Let one completely arranged hidden frame pass before accepting input.
        if (fit && previousFrameFit_) {
            finishGeometryReveal();
            return RevealResult::visible;
        }
        previousFrameFit_=fit;
        // Reopen once, then use the existing inline transport if WinUI cannot
        // place or identify either strip. Target changes reset fit, not the
        // recovery budget. A new native gesture starts a new budget.
        ++revealFrames_;
        if (revealFrames_>=24) return RevealResult::useInline;
        if (revealFrames_==8) return RevealResult::reopen;
        return RevealResult::waiting;
    }
    bool hasControls() const noexcept { return root_ != nullptr; }
    bool owns(Popup const& popup) const noexcept {
        return popup && (popup == title_.popup || popup == footer_.popup);
    }
    bool windowed() const {
        return ready_ && footer_.popup.IsOpen() && !footer_.popup.IsConstrainedToRootBounds();
    }
private:
    static void clipStrip(Strip& strip,RoundedBounds absolute,RECT screen,double scale) {
        if (!strip.silhouette) return;
        const auto bounds=absolute.relative(screen);
        if (strip.clipBounds==bounds && strip.clipScale==scale) return;
        if (!absolute.radius && absolute.left==absolute.right && absolute.top==absolute.bottom) {
            if (strip.corners) {
                auto visual=winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(strip.silhouette);
                visual.Clip(nullptr);strip.corners=nullptr;
            }
        } else {
            const float r=float(bounds.radius/scale);
            const winrt::Windows::Foundation::Numerics::float2 round{r,r};
            if (!strip.corners) {
                auto visual=winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(strip.silhouette);
                strip.corners=visual.Compositor().CreateRectangleClip();
                visual.Clip(strip.corners);
            }
            auto clip=strip.corners;
            clip.Left(float(bounds.left/scale));clip.Top(float(bounds.top/scale));
            clip.Right(float(bounds.right/scale));clip.Bottom(float(bounds.bottom/scale));
            clip.TopLeftRadius(round);clip.TopRightRadius(round);clip.BottomLeftRadius(round);clip.BottomRightRadius(round);
        }
        strip.clipBounds=bounds;strip.clipScale=scale;
    }
public:
    RECT titlePixels(const RECT& owner,RECT expected,double scale) const {
        if (!titleShown()) return expected;
        // A settled XAML edge can differ from the native caption reservation.
        const auto arranged=elementPixels(title_.viewport,owner,scale);
        if (arranged && std::abs(arranged->left-expected.left)<=4 && std::abs(arranged->top-expected.top)<=4 &&
            std::abs(arranged->right-expected.right)<=4 && std::abs(arranged->bottom-expected.bottom)<=4)
            return *arranged;
        return expected;
    }
    void clipPopups(HWND owner,const RECT& ownerClient,RoundedBounds inside,RECT actualTitle,RECT expectedFooter,double scale,bool mayBind) {
        if (restoringGeometry_) {
            // Two fitted frames may have different screen origins while the
            // same-size owner is being dragged. Compare layout in owner space.
            const LONG dx=ownerClient.left-revealOwner_.left, dy=ownerClient.top-revealOwner_.top;
            const auto sameAfterMove=[dx,dy](RECT prior,const RECT& current) {
                OffsetRect(&prior,dx,dy);
                return EqualRect(&prior,&current)!=FALSE;
            };
            if (scale!=revealScale_ || !sameAfterMove(revealOwner_,ownerClient) ||
                !sameAfterMove(revealTitle_,actualTitle) || !sameAfterMove(revealFooter_,expectedFooter))
                previousFrameFit_=false;
            revealOwner_=ownerClient;
            revealTitle_=actualTitle;
            revealFooter_=expectedFooter;
            revealScale_=scale;
        }
        alignNative(title_,owner,ownerClient,actualTitle,scale,mayBind);
        const bool anchored=!footer_.presenterGuard && alignNative(footer_,owner,ownerClient,expectedFooter,scale,mayBind);
        // DWM's frame can still describe the pre-resize window. Any rounded
        // clip must also stay within the accepted USER32 client rectangle.
        if (inside.radius) {
            inside.left=std::max<int>(inside.left,ownerClient.left);
            inside.top=std::max<int>(inside.top,ownerClient.top);
            inside.right=std::max(inside.left,std::min<int>(inside.right,ownerClient.right));
            inside.bottom=std::max(inside.top,std::min<int>(inside.bottom,ownerClient.bottom));
        }
        clipStrip(title_,inside,actualTitle,scale);
        // The windowed popup can retain its arranged origin for one layout
        // turn. Keep its clip inside the owner at either possible origin.
        if (!anchored && footer_.popup && footer_.popup.IsOpen() && footer_.viewport.IsLoaded()) {
            try {
                const auto relative=footer_.viewport.TransformToVisual(root_).TransformPoint({0,0});
                POINT origin{};
                if (ClientToScreen(owner,&origin)) {
                    const LONG dx=origin.x+std::lround(relative.X*scale)-expectedFooter.left;
                    const LONG dy=origin.y+std::lround(relative.Y*scale)-expectedFooter.top;
                    if (dx || dy) {
                        if (!inside.radius)
                            inside={int(ownerClient.left),int(ownerClient.top),int(ownerClient.right),int(ownerClient.bottom),0};
                        inside.left+=std::max(0L,-dx);
                        inside.top+=std::max(0L,-dy);
                        inside.right=std::max(inside.left,inside.right-int(std::max(0L,dx)));
                        inside.bottom=std::max(inside.top,inside.bottom-int(std::max(0L,dy)));
                    }
                }
            } catch (winrt::hresult_error const&) {
                // A closing or reparented popup can briefly lose its transform.
            }
        }
        clipStrip(footer_,inside,expectedFooter,scale);
    }
    void clearPopupClip() {
        // The footer Popup can keep its HWND across a presenter change. Release
        // the windowed position pins and our region before WinUI arranges it.
        forgetNative(title_);
        if (!footer_.presenterGuard) forgetNative(footer_);
        clipStrip(title_,{},{},1);
        clipStrip(footer_,{},{},1);
    }
    bool roundedPopups() const noexcept {return title_.corners && footer_.corners;}
    void attach(Grid const& root, Grid const& title, Grid const& footer) {
        if (ready_) return;
        if (root_) detach();
        root_ = root;
        titleMargin_ = title.Margin();
        try {
            take(title_, title, true);
            take(footer_, footer);
            title.Margin({0, 0, 0, 0});
            ready_ = true;
        } catch (...) {
            detach();
            throw;
        }
    }
    void update(double width, double height, double leftInset, double rightInset,
                double footerHeight, bool showTitle, bool shown) {
        if (!ready_) return;
        const double bottom = std::clamp(footerHeight, 0., std::max(0., height));
        place(title_, leftInset, 0., width - leftInset - rightInset, std::min(32., height), shown && showTitle);
        place(footer_, 0., height - bottom, width, bottom, shown);
    }
private:
    static void hideSite(Strip& strip) noexcept {
        // Logical popup closure can reach the desktop one frame later.
        const HWND host=strip.native;
        if (host && GetPropW(host,stripProperty)==&strip && GetWindow(host,GW_OWNER)==strip.owner &&
            IsWindowVisible(host))
            SetWindowPos(host,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|
                SWP_NOOWNERZORDER|SWP_NOACTIVATE|SWP_HIDEWINDOW);
    }
    static void closePopup(Strip& strip) {
        hideSite(strip);
        forgetNative(strip);
        if (strip.popup && strip.popup.IsOpen()) strip.popup.IsOpen(false);
    }
public:
    void beginPresenterChange(HWND owner) {
        ++presenterGeneration_;
        previousFrameFit_=false;
        closePopup(title_);
        if (footer_.native && GetPropW(footer_.native,stripProperty)==&footer_ &&
            GetWindow(footer_.native,GW_OWNER)==owner && footer_.popup.IsOpen()) {
            // Keep the same logical popup open and its subclass installed.
            // WinUI may request a native show at its old size well after the
            // fullscreen owner has already finished moving.
            footer_.presenterGuard=true;
            footer_.presenterSuspended=false;
            footer_.presenterContentReady=false;
            footer_.presenterLayoutMeasured=false;
            footer_.pinned=false;
            hideSite(footer_);
            releaseFooterRegion(footer_);
        } else closePopup(footer_);
    }
    void updatePresenterFooter(HWND owner,LONG height,bool fullscreen,bool committed,double scale,
                               Grid const& progress,winrt::Microsoft::UI::Xaml::FrameworkElement const& seek,
                               winrt::Microsoft::UI::Xaml::FrameworkElement const& play) {
        if (!footer_.presenterGuard || footer_.presenterSuspended || height<=0 || !footer_.native) return;
        RECT bounds{};
        if (!screenClient(owner,bounds) || IsRectEmpty(&bounds)) return;
        if (fullscreen) {
            MONITORINFO monitor{};
            monitor.cbSize=sizeof(monitor);
            if (!GetMonitorInfoW(MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST),&monitor) ||
                !EqualRect(&bounds,&monitor.rcMonitor)) return;
        }
        const RECT target{bounds.left-footer_.offset.left,bounds.bottom-height-footer_.offset.top,
                          bounds.right+footer_.offset.right,bounds.bottom+footer_.offset.bottom};
        if (footer_.pinned && !EqualRect(&target,&footer_.pinnedBounds)) {
            footer_.presenterLayoutMeasured=false;
            footer_.presenterContentReady=false;
            hideSite(footer_);
        }
        footer_.ownerAtPin=bounds;
        footer_.pinnedBounds=target;
        footer_.pinned=true;
        if (!fullscreen) footer_.presenterContentReady=true;
        RECT actual{};
        if (!GetWindowRect(footer_.native,&actual) || !EqualRect(&actual,&target)) return;
        if (!footer_.presenterContentReady) {
            // The HWND can already fill the full monitor while WinUI still
            // displays the compact seek rail and transport at their old width.
            const double width=(bounds.right-bounds.left)/scale;
            if (!presenterLayoutFits(width,scale,progress,seek,play)) {
                footer_.presenterLayoutMeasured=false;
                return;
            }
            if (!footer_.presenterLayoutMeasured) {
                footer_.presenterLayoutMeasured=true;
                ++presenterLayoutRevision_;
                // A paused transport may otherwise have no further XAML work.
                // Request one layout pass and observe its completed frame.
                footer_.control.InvalidateArrange();
                return;
            }
            if (!committed) return;
            footer_.presenterContentReady=true;
        }
        if (!IsWindowVisible(footer_.native))
            SetWindowPos(footer_.native,nullptr,0,0,0,0,SWP_SHOWWINDOW|SWP_NOACTIVATE|
                         SWP_NOOWNERZORDER|SWP_NOZORDER|SWP_NOMOVE|SWP_NOSIZE);
        if (!fullscreen && IsWindowVisible(footer_.native)) footer_.presenterGuard=false;
    }
    bool needsPresenterPlacement() const noexcept {
        return footer_.presenterGuard && !footer_.presenterSuspended && footer_.native && !IsWindowVisible(footer_.native);
    }
    std::uint64_t pendingPresenter() const noexcept {
        return needsPresenterPlacement() && !footer_.presenterContentReady ? presenterGeneration_ : 0;
    }
    std::uint64_t measuredPresenterLayout() const noexcept {
        return pendingPresenter() && footer_.presenterLayoutMeasured ? presenterLayoutRevision_ : 0;
    }
    void refreshPresenterLayout() {
        if (!pendingPresenter() || !footer_.pinned || !ownerStillAtPin(footer_)) return;
        // An idle presenter can miss the final popup placement. Keep the site
        // hidden and bound during recovery, including the forced arrange.
        RECT actual{};
        const auto target=footer_.pinnedBounds;
        if (GetWindowRect(footer_.native,&actual) && !EqualRect(&actual,&target))
            SetWindowPos(footer_.native,nullptr,target.left,target.top,target.right-target.left,target.bottom-target.top,
                         SWP_HIDEWINDOW|SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_NOZORDER);
        footer_.viewport.InvalidateMeasure();
        footer_.viewport.UpdateLayout();
    }
private:
    bool presenterLayoutFits(double width,double scale,Grid const& progress,
                             winrt::Microsoft::UI::Xaml::FrameworkElement const& seek,
                             winrt::Microsoft::UI::Xaml::FrameworkElement const& play) const {
        if (!progress.IsLoaded() || !seek.IsLoaded() || !play.IsLoaded() || !footer_.popup.IsOpen() ||
            footer_.viewport.Visibility()!=Visibility::Visible || progress.Visibility()!=Visibility::Visible ||
            seek.Visibility()!=Visibility::Visible || play.Visibility()!=Visibility::Visible) return false;
        try {
            const auto relative=[this](auto const& element) {
                return element.TransformToVisual(footer_.control).TransformBounds(
                    {0,0,float(element.ActualWidth()),float(element.ActualHeight())});
            };
            const auto rail=relative(seek), button=relative(play);
            const auto padding=footer_.control.Padding(), margin=progress.Margin();
            const auto columns=progress.ColumnDefinitions();
            const auto matches=[scale](double a,double b) {return std::abs(a-b)*scale<=2.;};
            // Child-to-footer coordinates are expressed in the footer's flow
            // direction. A differently directed progress row mirrors its clocks.
            const bool reversed=progress.FlowDirection()!=footer_.control.FlowDirection();
            return rail.Width>0 && rail.Height>0 && button.Width>0 && button.Height>0 &&
                   matches(footer_.control.ActualWidth(),width) &&
                   matches(rail.X,padding.Left+margin.Left+columns.GetAt(reversed?2:0).ActualWidth()) &&
                   matches(rail.X+rail.Width,width-padding.Right-margin.Right-columns.GetAt(reversed?0:2).ActualWidth()) &&
                   matches(button.X+button.Width/2,width/2);
        } catch (winrt::hresult_error const&) {return false;}
    }
public:
    void hidePopups() {
        previousFrameFit_=false;
        for (auto* strip : {&title_, &footer_}) {
            closePopup(*strip);
        }
    }
    void showContents(bool show) {
        // A collapsed viewport also removes the otherwise-empty native popup's
        // hit area. Keep the XAML association so reveal can reuse the same clock.
        if (!show) {
            forgetNative(title_);
            if (footer_.presenterGuard && !footer_.presenterContentReady) {
                // This site was explicitly hidden before the presenter switch.
                // Keep its identity so a later user reveal can show it again.
                footer_.presenterSuspended=true;
                footer_.presenterLayoutMeasured=false;
                footer_.pinned=false;
                hideSite(footer_);
            } else forgetNative(footer_);
        } else if (footer_.presenterSuspended) {
            footer_.presenterSuspended=false;
            ++presenterGeneration_;
        }
        const auto value = show ? Visibility::Visible : Visibility::Collapsed;
        if (title_.viewport) title_.viewport.Visibility(value);
        if (footer_.viewport) footer_.viewport.Visibility(value);
    }
    void detach() {
        ready_ = false;
        restoringGeometry_=false;
        revealScale_=0.;
        if (!root_) return;
        // Removal changed the two saved indices. Restore them in reverse order.
        restore(footer_);
        if (title_.control) title_.control.Margin(titleMargin_);
        restore(title_);
        root_ = nullptr;
    }
};
}

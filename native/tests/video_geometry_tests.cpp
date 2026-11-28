#include "../ui_winui/video_geometry.h"
#include "../src/mpc_viewport_timing.h"
#ifdef _WIN32
#include "../src/mpc_viewport_schedule.h"
#include "../ui_winui/playback_frame_input.h"
#endif
#include <iostream>
#include <limits>

int main() {
    using namespace media::presentation;
    unsigned passed{}, failed{};
    auto check = [&](bool condition, char const *id) {
        std::cout << (condition ? "PASS " : "FAIL ") << id << '\n';
        condition ? ++passed : ++failed;
    };
    const auto normal = videoPlacement({0, 32, 1400, 751}, 1, 1400, 900);
    check(normal.ready() && normal.requested == PixelRect{0, 32, 1400, 783},
          "FRAME-001 normal-retains-actual-anchor-no-unmeasured-overlay");
    const auto full = videoPlacement({0, 0, 1920, 931}, 1, 1920, 1080);
    check(full.ready() && full.requested == PixelRect{0, 0, 1920, 931},
          "FRAME-002 fullscreen-reports-current-shortened-host");
    const auto compact = videoPlacement({0, 32, 320, 100}, 1, 320, 180);
    check(compact.ready() && compact.requested == PixelRect{0, 32, 320, 132},
          "FRAME-003 compact-uses-measured-anchor");
    check(videoPlacement({0, 0, 320, 0}, 1, 320, 70).status == PlacementStatus::empty,
          "FRAME-004 tiny-compact-collapsed-anchor-rejected");
    check(videoPlacement({0, 32, 320, -10}, 1, 320, 70).status == PlacementStatus::invalidInput,
          "FRAME-005 negative-compact-extent-rejected");
    for (double scale : {1., 1.25, 1.5, 1.75, 2., 2.5, 3.}) {
        const auto mapped = videoPlacement({0, 32, 960, 491}, scale,
                                           int(std::round(960 * scale)), int(std::round(640 * scale)));
        check(mapped.ready() && mapped.requested->left == 0 &&
                  mapped.requested->top == int(std::round(32 * scale)) &&
                  mapped.requested->right == int(std::round(960 * scale)) &&
                  mapped.requested->bottom == int(std::round(523 * scale)),
              "FRAME-006 supported-dpi-shared-edge-mapping");
    }
    const auto fractional = videoPlacement({.4, .4, .4, .4}, 1.25, 1, 1);
    check(fractional.status == PlacementStatus::empty,
          "FRAME-007 coincident-rounded-edges-do-not-invent-a-pixel");
    const auto shared = videoPlacement({.4, .4, 1, 1}, 1.25, 2, 2);
    check(shared.ready() && shared.requested == PixelRect{1, 1, 2, 2},
          "FRAME-008 rounded-endpoint-not-rounded-size");
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    check(!videoPlacement({0, 0, nan, 10}, 1, 100, 100).ready() &&
              !videoPlacement({inf, 0, 10, 10}, 1, 100, 100).ready() &&
              !videoPlacement({0, 0, 10, 10}, nan, 100, 100).ready() &&
              !videoPlacement({0, 0, 10, 10}, 0, 100, 100).ready() &&
              !videoPlacement({0, 0, 10, 10}, -1, 100, 100).ready(),
          "FRAME-009 invalid-layout-and-scale-rejected");
    check(!videoPlacement({0, 0, 1e100, 10}, 3, 100, 100).requested &&
              !videoPlacement({1e308, 0, 1e308, 10}, 1, 100, 100).requested,
          "FRAME-010 unrepresentable-edges-rejected-before-integer-conversion");
    const auto stale = videoPlacement({0, 32, 1400, 751}, 1, 900, 640);
    check(stale.status == PlacementStatus::outsideClient && stale.requested == normal.requested,
          "FRAME-011 stale-before-shrink-layout-rejected-and-diagnosable");
    const auto rounded = videoPlacement({0, 0, 80.8, 80.8}, 1.25, 100, 100);
    check(rounded.ready() && rounded.requested == PixelRect{0, 0, 100, 100} &&
              videoPlacement({0, 0, 81.6, 80}, 1.25, 100, 100).status == PlacementStatus::outsideClient,
          "FRAME-native-host-tolerates-one-pixel-of-right-or-bottom-rounding");
    check(videoPlacement({-1, 0, 101, 100}, 1, 100, 100).status == PlacementStatus::outsideClient &&
              !videoPlacement({0, 0, 100, 100}, 1, 0, 100).ready(),
          "FRAME-012 outside-and-minimized-client-rejected");
    check(appliedVideoPlacement(normal, normal.requested),
          "FRAME-013 successful-readback-can-enable-surface");
    check(!appliedVideoPlacement(normal, PixelRect{0, 0, 1400, 751}) &&
              !appliedVideoPlacement(normal, {}) && !appliedVideoPlacement(stale, normal.requested),
          "FRAME-014 failed-moved-or-stale-placement-cannot-enable-surface");
    const auto overlay = footerOverlayPlacement(1920, 1080, 1, 149);
    check(overlay.ready() && overlay.requested == PixelRect{0, 931, 1920, 1080} &&
              videoPlacement({0, 0, 1920, 1080}, 1, 1920, 1080).ready(),
          "FRAME-015 independent-footer-over-full-client-video");
    check(footerOverlayPlacement(2400, 1350, 1.25, 149).requested == PixelRect{0, 1164, 2400, 1350},
          "FRAME-016 overlay-physical-bounds-at-fractional-dpi");
    check(!footerOverlayPlacement(320, 70, 1, 149).ready() &&
              !footerOverlayPlacement(1920, 1080, 0, 149).ready() &&
              !footerOverlayPlacement(1920, 1080, 1, inf).ready(),
          "FRAME-017 unavailable-overlay-layout-is-hidden");
    media::BasicMpcViewportSchedule<int> timing;
    check(timing.notify(0,true,0) && timing.takePublication(0) && !timing.takePublication(0),
          "A final placement at clock zero publishes exactly once");
    timing.holdSource(12);
    check(timing.notify(1,false,13) && !timing.notify(1,false,14) && !timing.takePublication(102) &&
          timing.takePublication(103) && timing.deferSourceLayout(300) && !timing.shouldCheckMoveLoop(261) &&
          timing.shouldCheckMoveLoop(262), "Held source remains stable while the native move loop is active");
    check(timing.notify(1,true,300) && timing.takePublication(300) && !timing.deferSourceLayout(300) &&
          !timing.shouldCheckMoveLoop(301), "Missed exit recovery releases and publishes the last destination");
#ifdef _WIN32
    bool corners=true;
    for (const int dpi:{96,120,144,168,192,240,288}) {
        const int radius=MulDiv(8,dpi,96);
        PlaybackFrameShape frame{1280,720,radius,radius,MulDiv(32,dpi,96),48,1142,{0,0,1280,720,radius}};
        HRGN region=frame.region();
        if (!region) {corners=false;continue;}
        for(int sx:{-1,1}) for(int sy:{-1,1}) {
            bool soft=false;
            for(int cy=0;cy<radius;++cy) for(int cx=0;cx<radius;++cx) {
                const int x=sx<0?cx:frame.width-1-cx,y=sy<0?cy:frame.height-1-cy;
                const auto alpha=frame.outline.coverage(x,y);
                soft|=alpha>0 && alpha<255;
                const auto hit=frame.hit({x,y});
                corners&=bool(PtInRegion(region,x,y))==(alpha>=128) && (hit!=HTTRANSPARENT)==(alpha>=128);
            }
            corners&=soft;
        }
        DeleteObject(region);
    }
    check(corners,"FRAME-018 antialiased-window-corners-and-native-input-agree-at-seven-DPIs");
    media::MpcViewportSchedule schedule;
    media::MpcViewportGeometry snapped{{0,0,1920,2160},{0,0,1920,2160},96,reinterpret_cast<HMONITOR>(1)};
    unsigned scheduled=0,publications=0,settledLayouts=0;
    bool observing=false;
    ULONGLONG firstPublication=0;
    for (ULONGLONG now=0;now<=11000;now+=20) {
        if (schedule.notify(snapped,false,now)) { ++scheduled; observing=true; }
        if (observing && now%40==0) {
            if (schedule.takePublication(now)) { ++publications; firstPublication=now; }
            if (!schedule.settling(now)) { ++settledLayouts; observing=false; }
        }
    }
    check(scheduled==1 && settledLayouts==1 && publications==1 && firstPublication==120,
          "FRAME-019 unchanged 20 ms Snap storm publishes and aligns once within three observer ticks");
    check(schedule.notify(snapped,true,11001) && schedule.takePublication(11001) &&
          !schedule.takePublication(11080),
          "FRAME-020 drop at identical geometry publishes once on release");
    bool timely=true;
    ULONGLONG lastPublished=12000;
    publications=0;settledLayouts=0;
    for (ULONGLONG elapsed=0;elapsed<=1120;elapsed+=20) {
        const ULONGLONG now=12000+elapsed;
        if (elapsed<=1000) { OffsetRect(&snapped.ownerScreen,3,2); schedule.notify(snapped,false,now); }
        if (elapsed%40==0) {
            if (schedule.takePublication(now)) {timely &= now-lastPublished<=120;lastPublished=now;++publications;}
            if (!schedule.settling(now)) ++settledLayouts;
        }
    }
    check(timely && publications>=8 && publications<=11 && settledLayouts==1 && lastPublished==13120,
          "FRAME-021 genuine translations bound publication latency while deferring decoder alignment");
    ++snapped.dpi;
    const bool dpiChanged=schedule.notify(snapped,false,13200);
    snapped.monitor=reinterpret_cast<HMONITOR>(2);
    const bool monitorChanged=schedule.notify(snapped,false,13220);
    --snapped.videoClient.right;
    check(dpiChanged && monitorChanged && schedule.notify(snapped,false,13240) && !schedule.notify(snapped,false,13260),
          "FRAME-022 accepted DPI monitor and child geometry independently dirty the viewport");
    media::MpcViewportSchedule held;
    held.holdSource(14000);
    held.notify(snapped,false,14000);
    check(held.deferSourceLayout(15500) && held.takePublication(15500) && !held.takePublication(15600),
          "A stationary held edge keeps the decoder stable and publishes the last destination once");
    ++snapped.videoClient.right;
    held.notify(snapped,false,15600);
    check(held.deferSourceLayout(17000) && held.notify(snapped,true,17000) &&
          !held.deferSourceLayout(17000) && held.takePublication(17000),
          "The final drop releases the private source at its accepted size without another debounce");
    RECT submitted{0,0,1484,835};
    const RECT grown{0,0,1918,1079};
    unsigned sourceRefreshes=0;
    for (unsigned poll=0;poll<200;++poll) {
        const RECT observed=poll<100?RECT{0,0,1484,835}:grown;
        if (media::changedWholeMpcSource(false,true,true,observed,submitted)) {
            submitted=observed;
            ++sourceRefreshes;
        }
    }
    check(sourceRefreshes==1 && EqualRect(&submitted,&grown),
          "FRAME-023 delayed whole-client source growth refreshes once with no owner resize notification");
    const RECT prior{0,0,1484,835};
    check(!media::changedWholeMpcSource(true,true,true,grown,prior) &&
          !media::changedWholeMpcSource(false,false,true,grown,prior) &&
          !media::changedWholeMpcSource(false,true,false,grown,prior),
          "FRAME-024 cropped hidden and newly visible thumbnails use their existing publication rules");
    const RECT floating{-1550, 80, -166, 980}, grownOwner{-1550, 80, 120, 980};
    const RECT floatingButtons{-304, 80, -166, 112};
    RECT overlap{};
    check(captionAtReservedEdge(floatingButtons, floating, 0, 138, 96) &&
          IntersectRect(&overlap, &floatingButtons, &grownOwner) &&
          !captionAtReservedEdge(floatingButtons, grownOwner, 0, 138, 96),
          "FRAME-025 an old intersecting caption after a Snap expansion cannot project interior buttons");
    const RECT smallerOwner{-1550, 80, -250, 980};
    check(IntersectRect(&overlap, &floatingButtons, &smallerOwner) &&
          !captionAtReservedEdge(floatingButtons, smallerOwner, 0, 138, 96) &&
          !captionAtReservedEdge({-18, 97, 120, 129}, grownOwner, 0, 138, 96),
          "FRAME-026 partially clipped and vertically stale captions stay unprojected");
    check(captionAtReservedEdge({-1550, 80, -1343, 128}, grownOwner, 207, 0, 144) &&
          captionAtReservedEdge({-87, 81, 119, 129}, grownOwner, 0, 207, 144) &&
          !captionAtReservedEdge({-87, 80, 120, 128}, grownOwner, 207, 0, 144) &&
          !captionAtReservedEdge({-87, 80, 120, 128}, grownOwner, 0, 138, 144),
          "FRAME-027 native left and right reservations in DPI-scaled pixels accept only the anchored side");
#endif
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}

#pragma once
#include "live_xaml_visual.h"
#include <windows.h>
#include <cmath>
#include <cstdint>

namespace media::presentation {
// Keep the floating menu on the floating picture during a presenter switch.
// Native relative offsets are evaluated for the same target size as the video.
class FullscreenTitleTransition {
    winrt::Windows::UI::Composition::ContainerVisual slot_{nullptr};
    winrt::Microsoft::UI::Composition::Visual originalParent_{nullptr};
    LiveXamlVisual mirror_;
    float originalOpacity_{1};
    bool parentHidden_{};
    std::uint64_t generation_{};

  public:
    void restoreOriginal(std::uint64_t generation) noexcept {
        if (generation!=generation_ || !parentHidden_) return;
        try { originalParent_.Opacity(originalOpacity_); } catch (winrt::hresult_error const&) {}
        parentHidden_=false;
    }
    void finish(std::uint64_t generation) noexcept {
        if (generation!=generation_) return;
        restoreOriginal(generation);
        try { if (slot_) slot_.IsVisible(false); } catch (winrt::hresult_error const&) {}
    }
    void cancel() noexcept { finish(generation_); }
    ~FullscreenTitleTransition() {
        cancel();
        try { if (slot_) if (auto p=slot_.Parent()) p.Children().Remove(slot_); } catch (winrt::hresult_error const&) {}
    }
    void open(winrt::Microsoft::UI::WindowId owner, winrt::Windows::UI::Composition::ContainerVisual const& root,
              winrt::Microsoft::UI::Xaml::FrameworkElement const& host, winrt::Microsoft::UI::Xaml::FrameworkElement const& title) {
        slot_=root.Compositor().CreateContainerVisual();
        slot_.IsHitTestVisible(false);
        slot_.IsPixelSnappingEnabled(true);
        slot_.IsVisible(false);
        root.Children().InsertAtTop(slot_);
        mirror_.open(owner,slot_,title);
        originalParent_=winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(host);
    }
    std::uint64_t begin(SIZE floating,SIZE screen,float height,float scale) {
        cancel();
        const float pixels=std::ceil(height*scale);
        if (!(scale>0 && pixels>0 && floating.cx>0 && screen.cy>floating.cy))
            throw winrt::hresult_invalid_argument();
        const float rate=-(pixels+1)/static_cast<float>(screen.cy-floating.cy);
        slot_.Size({static_cast<float>(floating.cx),pixels});
        slot_.RelativeOffsetAdjustment({0,rate,0});
        slot_.Offset({0,-rate*floating.cy,0});
        mirror_.size(floating.cx/scale,height,scale);
        originalOpacity_=originalParent_.Opacity();
        slot_.IsVisible(true);
        originalParent_.Opacity(0);
        parentHidden_=true;
        return ++generation_;
    }
};
}

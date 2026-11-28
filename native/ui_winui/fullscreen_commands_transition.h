#pragma once
#include "live_xaml_visual.h"
#include "presentation_policy.h"
#include <windows.h>
#include <array>
#include <cmath>
#include <cstdint>

namespace media::presentation {
// Keep the live commands on the same native geometry as the desktop picture
// until their XAML island submits the new arrangement. Input and accessibility
// stay on the original controls.
class FullscreenCommandsTransition {
    using Element=winrt::Microsoft::UI::Xaml::FrameworkElement;
    using Visual=winrt::Windows::UI::Composition::ContainerVisual;
    static constexpr std::array anchors{0.f,.5f,1.f};
    struct Part {
        Visual slot{nullptr};
        Element element{nullptr};
        LiveXamlVisual picture;
    };
    std::array<Part,anchors.size()> parts_;
    winrt::Microsoft::UI::Composition::Visual original_{nullptr};
    bool replaced_{};
    float opacity_{1.f};
    std::uint64_t generation_{};

public:
    void restoreOriginal(std::uint64_t generation) noexcept {
        if (!replaced_ || generation!=generation_) return;
        try { original_.Opacity(opacity_); } catch (winrt::hresult_error const&) {}
        replaced_=false;
    }
    void finish(std::uint64_t generation) noexcept {
        if (generation!=generation_) return;
        restoreOriginal(generation);
        for (auto& part:parts_)
            try { if (part.slot) part.slot.IsVisible(false); } catch (winrt::hresult_error const&) {}
    }
    void cancel() noexcept { finish(generation_); }
    ~FullscreenCommandsTransition() {
        cancel();
        for (auto& part:parts_)
            try { if (part.slot) if (auto parent=part.slot.Parent()) parent.Children().Remove(part.slot); }
            catch (winrt::hresult_error const&) {}
    }
    void open(winrt::Microsoft::UI::WindowId owner, Visual const& root, Element const& bar,
              std::array<Element,anchors.size()> const& elements) {
        original_=winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(bar);
        for (std::size_t i=0;i<parts_.size();++i) {
            auto& part=parts_[i];
            part.element=elements[i];
            part.slot=root.Compositor().CreateContainerVisual();
            part.slot.IsVisible(false);
            part.slot.IsHitTestVisible(false);
            part.slot.IsPixelSnappingEnabled(true);
            root.Children().InsertAtTop(part.slot);
            part.picture.open(owner,part.slot,part.element);
        }
    }
    std::uint64_t begin(Element const& footer, SIZE start, SIZE end, float scale,
                        Layout const& current, Layout const& destination) {
        cancel();
        const float dx=float(end.cx-start.cx);
        const float dy=float(end.cy-start.cy);
        if (!(scale>0) || std::abs(dx)<128*scale || std::abs(dy)<128*scale ||
            current.sideColumnWidth!=destination.sideColumnWidth || current.centerWidth!=destination.centerWidth ||
            current.windowButtonsVisible!=destination.windowButtonsVisible ||
            current.volumeVisible!=destination.volumeVisible || original_.Opacity()!=1.f) return 0;
        const float bottomRate=1.f-float(destination.footerBottomInset-current.footerBottomInset)*scale/dy;
        try {
            for (std::size_t i=0;i<parts_.size();++i) {
                auto& part=parts_[i];
                const auto size=part.element.ActualSize();
                if (size.x<=0 || size.y<=0) {
                    cancel();
                    return 0;
                }
                const auto point=part.element.TransformToVisual(footer).TransformPoint({0,0});
                const float x=float(point.X)*scale;
                const float y=float(start.cy)+(float(point.Y)-float(footer.ActualHeight()))*scale;
                const float horizontalRate=anchors[i]+(i==0 ? float(destination.titleInset-current.titleInset)*scale/dx : 0.f);
                part.slot.RelativeOffsetAdjustment({horizontalRate,bottomRate,0});
                part.slot.Offset({x-horizontalRate*start.cx,y-bottomRate*start.cy,0});
                part.slot.Size({std::ceil(size.x*scale),std::ceil(size.y*scale)});
                part.picture.size(size.x,size.y,scale);
                part.slot.IsVisible(true);
            }
            opacity_=original_.Opacity();
            original_.Opacity(0);
            replaced_=true;
        } catch (...) {
            cancel();
            throw;
        }
        return ++generation_;
    }
};
}

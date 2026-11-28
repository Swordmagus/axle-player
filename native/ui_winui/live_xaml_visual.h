#pragma once
#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Content.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Composition.h>

namespace media::presentation {
// Display a real XAML subtree on an existing system-compositor visual.
// The source element continues to own input, focus and accessibility.
class LiveXamlVisual {
    winrt::Microsoft::UI::Composition::CompositionVisualSurface surface_{nullptr};
    winrt::Microsoft::UI::Content::ContentIsland island_{nullptr};
    winrt::Microsoft::UI::Content::SystemVisualSiteBridge bridge_{nullptr};

  public:
    LiveXamlVisual() = default;
    LiveXamlVisual(LiveXamlVisual const&) = delete;
    LiveXamlVisual& operator=(LiveXamlVisual const&) = delete;
    ~LiveXamlVisual() {
        try { if (bridge_) bridge_.Close(); } catch (winrt::hresult_error const&) {}
        try { if (island_) island_.Close(); } catch (winrt::hresult_error const&) {}
        try { if (surface_) surface_.SourceVisual(nullptr); } catch (winrt::hresult_error const&) {}
    }
    void open(winrt::Microsoft::UI::WindowId owner,
              winrt::Windows::UI::Composition::ContainerVisual const& target,
              winrt::Microsoft::UI::Xaml::FrameworkElement const& element) {
        if (surface_ || island_ || bridge_) throw winrt::hresult_illegal_method_call();
        namespace lifted=winrt::Microsoft::UI::Composition;
        namespace content=winrt::Microsoft::UI::Content;
        auto factory=winrt::get_activation_factory<content::SystemVisualSiteBridge,content::ISystemVisualSiteBridgeStatics>();
        const auto source=winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(element);
        const auto compositor=source.Compositor();
        surface_=compositor.CreateVisualSurface();
        surface_.SourceVisual(source);
        const auto brush=compositor.CreateSurfaceBrush(surface_);
        brush.Stretch(lifted::CompositionStretch::None);
        auto image=compositor.CreateSpriteVisual();
        image.RelativeSizeAdjustment({1,1});
        image.Brush(brush);
        auto container=compositor.CreateContainerVisual();
        container.RelativeSizeAdjustment({1,1});
        container.IsHitTestVisible(false);
        container.Children().InsertAtTop(image);
        island_=content::ContentIsland::Create(container);
        island_.IsIslandEnabled(false);
        island_.IsHitTestVisibleWhenTransparent(false);
        bridge_=factory.Create(element.DispatcherQueue(),target,owner);
        bridge_.Connect(island_);
    }
    void size(float width, float height, float scale) {
        const winrt::Windows::Foundation::Numerics::float2 logical{width,height};
        if (bridge_.OverrideScale()!=scale) bridge_.OverrideScale(scale);
        const auto site=bridge_.Site();
        if (site.ActualSize()!=logical) site.ActualSize(logical);
        if (surface_.SourceSize()!=logical) surface_.SourceSize(logical);
        if (!site.IsSiteVisible()) site.IsSiteVisible(true);
    }
};
}

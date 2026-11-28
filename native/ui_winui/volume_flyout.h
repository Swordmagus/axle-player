#pragma once
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include "reference_icons.h"

namespace media::ui {
// Independent public WinUI controls. The extraction audit records the matching
// declarations and unresolved framework typography/slider-width dependency.
// No recovered Microsoft markup, implementation code or application assets load.
class VolumeFlyout final : public std::enable_shared_from_this<VolumeFlyout> {
public:
    using ChangeVolume = std::function<void(int)>;
    using ToggleMute = std::function<void()>;
    static std::shared_ptr<VolumeFlyout> create(int initialVolume, ChangeVolume change, ToggleMute mute) {
        auto result = std::shared_ptr<VolumeFlyout>(new VolumeFlyout);
        result->initialize(initialVolume, std::move(change), std::move(mute));
        return result;
    }
    winrt::Microsoft::UI::Xaml::Controls::Flyout flyout() const { return flyout_; }
    winrt::Microsoft::UI::Xaml::Controls::Slider slider() const { return slider_; }
    winrt::Microsoft::UI::Xaml::Controls::Button muteButton() const { return mute_; }
    std::wstring displayedVolume() const { return std::wstring(value_.Text()); }
    void synchronize(int volume, bool muted, bool enabled) {
        struct Guard {
            bool &flag;
            explicit Guard(bool &value) : flag(value) { flag = true; }
            ~Guard() { flag = false; }
        } guard(synchronizing_);
        volume = std::clamp(volume, 0, 100);
        if (slider_.Value() != volume)
            slider_.Value(volume);
        if (!synchronized_ || lastVolume_ != volume) {
            value_.Text(std::to_wstring(volume));
            lastVolume_ = volume;
        }
        if (!synchronized_ || lastMuted_ != muted) {
            muteGlyph_.Glyph(muted ? L"\xE74F" : L"\xE767");
            auto name = muted ? L"Unmute" : L"Mute";
            winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(mute_, name);
            winrt::Microsoft::UI::Xaml::Controls::ToolTipService::SetToolTip(mute_, winrt::box_value(winrt::hstring(name)));
            lastMuted_ = muted;
        }
        if (!synchronized_ || lastEnabled_ != enabled) {
            mute_.IsEnabled(enabled);
            slider_.IsEnabled(enabled);
            lastEnabled_ = enabled;
        }
        synchronized_ = true;
    }
private:
    winrt::Microsoft::UI::Xaml::Controls::Flyout flyout_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Slider slider_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button mute_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::FontIcon muteGlyph_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock value_{nullptr};
    bool synchronizing_{};
    bool synchronized_{}, lastMuted_{}, lastEnabled_{};
    int lastVolume_{};
    void initialize(int volume, ChangeVolume change, ToggleMute toggle) {
        namespace xaml = winrt::Microsoft::UI::Xaml;
        namespace controls = xaml::Controls;
        flyout_ = controls::Flyout();
        xaml::Style presenter(winrt::xaml_typename<controls::FlyoutPresenter>());
        auto base=xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"DefaultFlyoutPresenterStyle"));
        if (auto style=base.try_as<xaml::Style>()) presenter.BasedOn(style);
        presenter.Setters().Append(xaml::Setter(controls::Control::CornerRadiusProperty(),
                                               winrt::box_value(xaml::CornerRadius{8,8,8,8})));
        presenter.Setters().Append(xaml::Setter(controls::Control::PaddingProperty(),
                                               winrt::box_value(xaml::Thickness{})));
        presenter.Setters().Append(xaml::Setter(xaml::FrameworkElement::MaxWidthProperty(),
                                               winrt::box_value(std::numeric_limits<double>::infinity())));
        presenter.Setters().Append(xaml::Setter(xaml::FrameworkElement::MaxHeightProperty(),
                                               winrt::box_value(std::numeric_limits<double>::infinity())));
        flyout_.FlyoutPresenterStyle(presenter);
        controls::StackPanel row;
        row.Orientation(controls::Orientation::Horizontal);
        mute_ = controls::Button();
        auto subtle=xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"SubtleButtonStyle"));
        if (auto style=subtle.try_as<xaml::Style>()) mute_.Style(style);
        mute_.Padding({0});
        mute_.MinWidth(0);
        mute_.MinHeight(0);
        mute_.HorizontalContentAlignment(xaml::HorizontalAlignment::Center);
        mute_.VerticalContentAlignment(xaml::VerticalAlignment::Center);
        mute_.Width(36);
        mute_.Height(36);
        mute_.Margin({12, 12, 12, 12});
        muteGlyph_ = controls::FontIcon();
        muteGlyph_.FontFamily(xaml::Media::FontFamily(systemIconFonts));
        muteGlyph_.FontSize(16);
        mute_.Content(muteGlyph_);
        row.Children().Append(mute_);
        slider_ = controls::Slider();
        slider_.Minimum(0);
        slider_.Maximum(100);
        // Recovered MTCHorizontalVolumeSliderWidth declaration in the matched
        // system THEMERESOURCES.XBF: Default/Light/HighContrast all declare180.
        // Declaration provenance remains separate from live-property proof.
        slider_.Width(180);
        slider_.VerticalAlignment(xaml::VerticalAlignment::Center);
        slider_.IsThumbToolTipEnabled(false);
        xaml::Automation::AutomationProperties::SetName(slider_, L"Volume");
        row.Children().Append(slider_);
        controls::Grid number;
        number.VerticalAlignment(xaml::VerticalAlignment::Center);
        number.Margin({12, 12, 12, 12});
        controls::TextBlock spacer;
        spacer.Text(L"100");
        spacer.Opacity(0);
        spacer.IsHitTestVisible(false);
        xaml::Automation::AutomationProperties::SetAccessibilityView(
            spacer, xaml::Automation::Peers::AccessibilityView::Raw);
        value_ = controls::TextBlock();
        // Use a public framework style if available. Effective reference
        // typography remains unresolved rather than copied from a losing chain.
        auto caption = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"CaptionTextBlockStyle"));
        if (auto style = caption.try_as<xaml::Style>()) {
            spacer.Style(style);
            value_.Style(style);
        }
        spacer.FontSize(12);
        value_.FontSize(12);
        number.Children().Append(spacer);
        number.Children().Append(value_);
        row.Children().Append(number);
        flyout_.Content(row);
        synchronize(volume, false, true);
        auto weak = weak_from_this();
        slider_.ValueChanged([weak, change = std::move(change)](auto const &, auto const &args) {
            if (auto self = weak.lock(); self && !self->synchronizing_ && self->slider_.IsEnabled()) {
                const double value = args.NewValue();
                if (std::isfinite(value) && change)
                    change(int(std::clamp(value, 0., 100.)));
            }
        });
        mute_.Click([weak, toggle = std::move(toggle)](auto const &, auto const &) {
            if (auto self = weak.lock(); self && self->mute_.IsEnabled() && toggle)
                toggle();
        });
    }
};
}

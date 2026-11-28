#pragma once
#include <winrt/Microsoft.UI.Xaml.Controls.h>

namespace media::presentation::transport_visuals {
namespace xaml = winrt::Microsoft::UI::Xaml;
namespace controls = xaml::Controls;

// Collapse unavailable commands and move focus to the menu that exposes them.
class UtilityCommandSlot {
    enum class Placement {
        initial,
        visible,
        collapsed
    };
    Placement placement_{Placement::initial};
    controls::Grid slot_{nullptr};
    controls::Button command_{nullptr};
    bool tabStop_{};

  public:
    void append(controls::StackPanel const &panel, controls::Button const &button) {
        command_ = button;
        slot_ = controls::Grid();
        controls::StackPanel measure;
        measure.Orientation(controls::Orientation::Horizontal);
        measure.HorizontalAlignment(xaml::HorizontalAlignment::Left);
        measure.Children().Append(button);
        slot_.Children().Append(measure);
        panel.Children().Append(slot_);
        tabStop_ = button.IsTabStop();
    }
    bool visible() const noexcept {
        return placement_ == Placement::visible;
    }
    void show(bool visible, controls::Button const &overflow) {
        if (!command_)
            return;
        const auto next = visible ? Placement::visible : Placement::collapsed;
        if (placement_ == next)
            return;
        if (!visible && command_.FocusState() != xaml::FocusState::Unfocused && overflow &&
            overflow.IsLoaded())
            overflow.Focus(command_.FocusState());
        const auto shown = visible ? xaml::Visibility::Visible : xaml::Visibility::Collapsed;
        command_.Visibility(shown);
        slot_.Visibility(shown);
        slot_.IsHitTestVisible(visible);
        command_.IsTabStop(visible && tabStop_);
        placement_ = next;
    }
    static controls::Button commandAt(xaml::UIElement const &item) {
        if (auto direct = item.try_as<controls::Button>())
            return direct;
        auto measure = item.as<controls::Grid>().Children().GetAt(0).as<controls::StackPanel>();
        return measure.Children().GetAt(0).as<controls::Button>();
    }
};
} // namespace media::presentation::transport_visuals

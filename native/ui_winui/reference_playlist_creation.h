// Independent public arrangement from typed PlaylistLibraryPage090:20-36.
#pragma once
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>

namespace media::ui::reference_playlist_creation {
struct Parts {
    winrt::Microsoft::UI::Xaml::Controls::Flyout view;
    winrt::Microsoft::UI::Xaml::Controls::TextBox nameInput;
    winrt::Microsoft::UI::Xaml::Controls::Button createButton;
    winrt::Microsoft::UI::Xaml::Controls::TextBlock error;
};
inline Parts create(winrt::hstring const& defaultName=L"Untitled playlist",
                    winrt::Microsoft::UI::Xaml::Style const& accentStyle=nullptr) {
    namespace xaml=winrt::Microsoft::UI::Xaml;
    namespace controls=xaml::Controls;
    Parts out;
    out.view.Placement(controls::Primitives::FlyoutPlacementMode::Bottom);
    out.view.ShouldConstrainToRootBounds(false);
    controls::StackPanel panel;panel.MinWidth(280);panel.MaxWidth(400);
    out.nameInput.Text(defaultName);out.nameInput.Margin({0,0,0,16});
    xaml::Automation::AutomationProperties::SetName(out.nameInput,L"Playlist name");
    out.createButton.Content(winrt::box_value(L"Create playlist"));
    out.createButton.HorizontalAlignment(xaml::HorizontalAlignment::Center);
    if(accentStyle)out.createButton.Style(accentStyle);
    out.error.TextWrapping(xaml::TextWrapping::Wrap);
    out.error.Margin({0,0,0,12});
    out.error.Visibility(xaml::Visibility::Collapsed);
    xaml::Automation::AutomationProperties::SetLiveSetting(out.error,xaml::Automation::Peers::AutomationLiveSetting::Polite);
    panel.Children().Append(out.nameInput);panel.Children().Append(out.error);panel.Children().Append(out.createButton);
    out.view.Content(panel);
    // The owner supplies validation, callback, busy/enablement, error reporting,
    // selection/focus and closing behavior. No action or strong owner is added.
    return out;
}
} // namespace media::ui::reference_playlist_creation

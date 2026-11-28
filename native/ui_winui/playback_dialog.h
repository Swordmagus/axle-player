#pragma once
#include <functional>
#include <winrt/Microsoft.UI.Xaml.Controls.h>

namespace media::ui {
using PlaybackDialogPresenter = std::function<
    winrt::Windows::Foundation::IAsyncOperation<winrt::Microsoft::UI::Xaml::Controls::ContentDialogResult>(
        winrt::Microsoft::UI::Xaml::Controls::ContentDialog)>;
}

// Compile-only public API check: never linked or launched as an app.
#include "../ui_winui/reference_settings_entry.h"

winrt::Microsoft::UI::Xaml::Controls::Border referenceSettingsEntryCompile(
    winrt::Microsoft::UI::Xaml::Controls::TextBlock const& path,
    winrt::Microsoft::UI::Xaml::Controls::Button const& remove,
    winrt::Microsoft::UI::Xaml::Media::Brush const& separator) {
    return media::ui::reference_settings::libraryEntry(path,remove,separator);
}

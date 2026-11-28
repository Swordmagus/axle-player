#include "../ui_winui/reference_playlist_creation.h"
media::ui::reference_playlist_creation::Parts referencePlaylistCreationCompile(
    winrt::Microsoft::UI::Xaml::Style const& accentStyle) {
    return media::ui::reference_playlist_creation::create(L"Untitled playlist",accentStyle);
}

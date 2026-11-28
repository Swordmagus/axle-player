// Compile-only public API check. Never linked/launched as an application.
#include "../ui_winui/reference_empty_media.h"

media::ui::reference_empty_media::Parts referenceEmptyMediaCompile(
    media::ui::reference_empty_media::Kind kind,
    winrt::Microsoft::UI::Xaml::Media::ImageSource const& artwork,
    winrt::Microsoft::UI::Xaml::Controls::Button const& action,
    winrt::Microsoft::UI::Xaml::Controls::FontIcon const& semanticIcon,
    winrt::Microsoft::UI::Xaml::Media::Brush const& secondary,bool narrow) {
    namespace empty=media::ui::reference_empty_media;
    empty::prepareButton(kind,action,semanticIcon);
    auto out=empty::create(kind,artwork,action,secondary,narrow);
    empty::setNarrow(out,!narrow);
    return out;
}

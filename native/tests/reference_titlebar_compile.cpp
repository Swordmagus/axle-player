// Compile only. Does not activate a window or load an asset.
#include "../ui_winui/reference_titlebar.h"
static_assert(media::ui::reference_titlebar::backWidth==48);
static_assert(media::ui::reference_titlebar::iconBorderMaximum-2*media::ui::reference_titlebar::smallInset==24);
void compileReferenceTitlebar(){
    namespace controls=winrt::Microsoft::UI::Xaml::Controls;
    controls::Button back;controls::NavigationView navigation;controls::AutoSuggestBox search;
    auto parts=media::ui::reference_titlebar::create(back,nullptr,32);
    media::ui::reference_titlebar::attachSearch(navigation,search);
    (void)parts;
}

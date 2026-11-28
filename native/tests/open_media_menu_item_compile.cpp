// Compile only: no app/window/control is constructed by a tool invocation.
#include "../ui_winui/open_media_menu_item.h"
#include <type_traits>
static_assert(!std::is_copy_constructible_v<media::ui::OpenMediaMenuItems>);
static_assert(!std::is_copy_assignable_v<media::ui::OpenMediaMenuItems>);
void compileOpenMediaMenuItem() {
    namespace controls=winrt::Microsoft::UI::Xaml::Controls;
    media::ui::OpenMediaMenuItems helper;
    controls::FontIcon icon;
    icon.Glyph(L"\xE8E5");
    auto item=helper.create(L"Open file(s)",L"Browse for files to play",icon);
    item.AccessKey(L"F");
    item.IsEnabled(false);
    item.Click([](auto const&,auto const&){});
    controls::MenuFlyout flyout;
    flyout.Items().Append(item);
}

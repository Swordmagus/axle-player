// Compile only: public WinUI projection/type compatibility, no app activation.
#include "../ui_winui/reference_transport_style.h"
namespace values=media::ui::reference_transport;
static_assert(values::geometry(values::ButtonRole::play).size==50);
static_assert(values::geometry(values::ButtonRole::command).size==36);
static_assert(values::geometry(values::ButtonRole::play).radius*2==values::geometry(values::ButtonRole::play).size);
static_assert(values::zestNormal.size()==7&&values::zestPressed.size()==6);
static_assert(values::colors(values::Theme::dark).playbackSurface==0xB31C1C1C);
void compileReferenceTransportStyle(){
    winrt::Microsoft::UI::Xaml::Controls::Button button;
    values::Brushes palette(values::Theme::dark);
    values::Brushes systemPalette(values::Theme::light,values::Accent::system);
    (void)systemPalette.outline(values::Interaction::pointerOver);
    palette.install(button,values::ButtonRole::command);
    palette.install(button,values::ButtonRole::play);
    palette.install(button,values::ButtonRole::compactPlay);
    (void)palette.outline(values::Interaction::pressed);(void)palette.surface(true);
    values::Brushes::clearPalette(button);
}

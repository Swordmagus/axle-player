// Compile-only probe. No entry point, HWND creation, WinRT activation or playback
// runs during validation; these functions only force the actual API calls to emit.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include "../ui_winui/fullscreen_overlay.h"

using namespace media::presentation;
constexpr auto dark = experimentalOverlayPalette(false, false, {});
constexpr auto light = experimentalOverlayPalette(true, false, {});
constexpr auto contrast = experimentalOverlayPalette(false, true, {255, 1, 2, 3});
static_assert(dark.A == 179 && dark.R == 28 && dark.G == 28 && dark.B == 28);
static_assert(light.A == 201 && light.R == 255 && light.G == 255 && light.B == 255);
static_assert(contrast.A == 255 && contrast.R == 1 && contrast.G == 2 && contrast.B == 3);

void compileBackdropApi(winrt::Microsoft::UI::Xaml::Hosting::DesktopWindowXamlSource const &source,
                        winrt::Microsoft::UI::Xaml::Controls::Grid const &transport) {
    source.SystemBackdrop(makeExperimentalTransparentBackdrop());
    transport.Background(experimentalOverlayTransportBrush(transport));
    source.SystemBackdrop(nullptr);
}

void compileOverlayApi(FullscreenOverlay &overlay, winrt::Microsoft::UI::WindowId parent,
                       winrt::Microsoft::UI::Xaml::Controls::Grid const &root,
                       winrt::Microsoft::UI::Xaml::Controls::Grid const &transport) {
    overlay.open(parent, root, transport, true);
    overlay.refreshExperimentalAlphaBrush();
    overlay.hide();
    overlay.close();
}

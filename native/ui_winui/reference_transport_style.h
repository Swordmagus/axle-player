// Public WinUI Button adapter using independently expressed reference values.
// Event-free, cached per theme. No template copying, timers, decoding or HWNDs.
#pragma once
#include "reference_transport_values.h"
#include <array>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>

namespace media::ui::reference_transport {
namespace detail {
inline winrt::Windows::UI::Color color(std::uint32_t argb) noexcept {
    return {static_cast<std::uint8_t>(argb>>24),static_cast<std::uint8_t>(argb>>16),
            static_cast<std::uint8_t>(argb>>8),static_cast<std::uint8_t>(argb)};
}
inline winrt::Microsoft::UI::Xaml::Media::Brush solid(std::uint32_t argb){
    return winrt::Microsoft::UI::Xaml::Media::SolidColorBrush(color(argb));
}
template<std::size_t N>inline winrt::Microsoft::UI::Xaml::Media::Brush gradient(
    const std::array<GradientStop,N>& values,Interaction state){
    using namespace winrt::Microsoft::UI::Xaml::Media;
    LinearGradientBrush brush;const auto edge=endpoints(state);
    brush.StartPoint({0,static_cast<float>(edge.startY)});brush.EndPoint({1,static_cast<float>(edge.endY)});
    for(const auto& value:values){winrt::Microsoft::UI::Xaml::Media::GradientStop stop;
        stop.Offset(value.offset);stop.Color(color(value.argb));brush.GradientStops().Append(stop);}return brush;
}
inline constexpr std::array<std::wstring_view,4> backgroundKeys{
    L"ButtonBackground",L"ButtonBackgroundPointerOver",L"ButtonBackgroundPressed",L"ButtonBackgroundDisabled"};
inline constexpr std::array<std::wstring_view,4> foregroundKeys{
    L"ButtonForeground",L"ButtonForegroundPointerOver",L"ButtonForegroundPressed",L"ButtonForegroundDisabled"};
inline constexpr std::array<std::wstring_view,4> borderKeys{
    L"ButtonBorderBrush",L"ButtonBorderBrushPointerOver",L"ButtonBorderBrushPressed",L"ButtonBorderBrushDisabled"};
} // namespace detail

class Brushes {
    using Brush=winrt::Microsoft::UI::Xaml::Media::Brush;
    std::array<Brush,4> commandBackground_{nullptr,nullptr,nullptr,nullptr};
    std::array<Brush,4> foreground_{nullptr,nullptr,nullptr,nullptr};
    std::array<Brush,4> playBackground_{nullptr,nullptr,nullptr,nullptr};
    std::array<Brush,4> outline_{nullptr,nullptr,nullptr,nullptr};
    Brush transparent_{nullptr},librarySurface_{nullptr},playbackSurface_{nullptr},surfaceBorder_{nullptr};
  public:
    explicit Brushes(Theme theme,Accent accent=Accent::zest){const auto palette=colors(theme);
        for(std::size_t i=0;i<4;++i){commandBackground_[i]=detail::solid(palette.commandBackground[i]);
            foreground_[i]=detail::solid(palette.foreground[i]);playBackground_[i]=detail::solid(palette.playBackground[i]);}
        if(accent==Accent::system){
            using namespace winrt::Windows::UI::ViewManagement;
            // SystemColors.xbf uses Light2 for dark theme, Dark1 for light;
            // the hover/pressed solid brushes have opacity .9/.8.
            const auto actual=UISettings().GetColorValue(theme==Theme::light?UIColorType::AccentDark1:UIColorType::AccentLight2);
            for(std::size_t i=0;i<3;++i){winrt::Microsoft::UI::Xaml::Media::SolidColorBrush brush(actual);
                brush.Opacity(i==0?1:i==1?.9:.8);outline_[i]=brush;}
            outline_[3]=detail::solid(theme==Theme::light?0x0F000000:palette.foreground[3]);
        }else{
            outline_[0]=detail::gradient(zestNormal,Interaction::normal);
            outline_[1]=detail::gradient(zestPointerOver,Interaction::pointerOver);
            outline_[2]=detail::gradient(zestPressed,Interaction::pressed);
            outline_[3]=detail::solid(palette.disabledOutline);
        }
        transparent_=detail::solid(palette.transparent);librarySurface_=detail::solid(palette.librarySurface);
        playbackSurface_=detail::solid(palette.playbackSurface);surfaceBorder_=detail::solid(palette.surfaceBorder);
    }
    Brush outline(Interaction state)const{return outline_.at(static_cast<std::size_t>(state));}
    Brush playBackground(Interaction state)const{return playBackground_.at(static_cast<std::size_t>(state));}
    Brush foreground(Interaction state)const{return foreground_.at(static_cast<std::size_t>(state));}
    Brush surface(bool playback)const{return playback?playbackSurface_:librarySurface_;}
    Brush surfaceBorder()const{return surfaceBorder_;}

    // For app-owned Button instances only. Uses public WinUI Button state
    // resources; it is not the reference's private AppBarButton template.
    // Existing Click/Command, focus and enabled semantics remain caller-owned.
    void install(winrt::Microsoft::UI::Xaml::Controls::Button const& button,ButtonRole role)const{
        namespace xaml=winrt::Microsoft::UI::Xaml;
        const auto shape=geometry(role);const bool play=role!=ButtonRole::command;
        button.Width(shape.size);button.Height(shape.size);button.CornerRadius({shape.radius,shape.radius,shape.radius,shape.radius});
        button.BorderThickness({shape.border,shape.border,shape.border,shape.border});button.Padding({0});
        button.Margin({shape.margin,shape.margin,shape.margin,shape.margin});
        button.VerticalAlignment(xaml::VerticalAlignment::Center);button.AllowFocusOnInteraction(true);
        auto resources=button.Resources();
        for(std::size_t i=0;i<4;++i){resources.Insert(winrt::box_value(winrt::hstring(detail::backgroundKeys[i])),play?playBackground_[i]:commandBackground_[i]);
            resources.Insert(winrt::box_value(winrt::hstring(detail::foregroundKeys[i])),foreground_[i]);
            resources.Insert(winrt::box_value(winrt::hstring(detail::borderKeys[i])),play?outline_[i]:transparent_);}
        button.Background(play?playBackground_[0]:commandBackground_[0]);button.Foreground(foreground_[0]);
        button.BorderBrush(play?outline_[0]:transparent_);
    }
    // On entering high contrast, defer to public WinUI dynamic system brushes.
    // These keys/properties must be exclusively owned by this adapter. No red
    // placeholder or fixed light/dark colour may substitute for HC resources.
    static void clearPalette(winrt::Microsoft::UI::Xaml::Controls::Button const& button){
        namespace controls=winrt::Microsoft::UI::Xaml::Controls;auto resources=button.Resources();
        for(auto keys:{detail::backgroundKeys,detail::foregroundKeys,detail::borderKeys})for(auto key:keys){
            auto boxed=winrt::box_value(winrt::hstring(key));if(resources.HasKey(boxed))resources.Remove(boxed);}
        button.ClearValue(controls::Control::BackgroundProperty());button.ClearValue(controls::Control::ForegroundProperty());
        button.ClearValue(controls::Control::BorderBrushProperty());
    }
};
} // namespace media::ui::reference_transport

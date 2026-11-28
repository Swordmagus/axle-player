// Independent public WinUI arrangement from the pinned AppChrome declarations.
// Caller supplies the private local image source; no asset bytes are embedded.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Windowing.h>

namespace media::ui::reference_titlebar {
inline constexpr double backWidth=48, backGlyphSize=12, iconBorderMaximum=32;
inline constexpr double smallInset=4, captionSize=12;
// System theme fallback, not proof of an active dependency override/window size.
inline constexpr double systemBackStyleHeight=40;
inline constexpr double documentedOpenPaneDefault=320, compactPane=48;
inline constexpr wchar_t privateIconRelativePath[]=L"reference-assets/MediaPlayerAppList.png";

inline void applyButtonColors(winrt::Microsoft::UI::Windowing::AppWindowTitleBar const& bar,
                              bool darkSurface, bool highContrast) {
    if (!bar || !winrt::Microsoft::UI::Windowing::AppWindowTitleBar::IsCustomizationSupported())
        return;
    using Color = winrt::Windows::UI::Color;
    using ColorRef = winrt::Windows::Foundation::IReference<Color>;
    const auto color = [highContrast](uint8_t value, uint8_t alpha = 255) -> ColorRef {
        if (highContrast) return nullptr;
        return ColorRef{Color{alpha,value,value,value}};
    };
    const auto normal = color(darkSurface ? 241 : 26);
    const auto pressed = color(darkSurface ? 200 : 54);
    const uint8_t fill = darkSurface ? 255 : 0;
    const auto clear = color(0,0);
    bar.ButtonBackgroundColor(clear);
    bar.ButtonForegroundColor(normal);
    bar.ButtonInactiveBackgroundColor(clear);
    bar.ButtonInactiveForegroundColor(color(darkSurface ? 172 : 96));
    bar.ButtonHoverBackgroundColor(color(fill,darkSurface ? 24 : 16));
    bar.ButtonHoverForegroundColor(normal);
    bar.ButtonPressedBackgroundColor(color(fill,darkSurface ? 16 : 10));
    bar.ButtonPressedForegroundColor(pressed);
    // The system draws the Close button's hover and pressed backgrounds.
}

struct Parts {
    winrt::Microsoft::UI::Xaml::Controls::Grid view,dragRegion;
    winrt::Microsoft::UI::Xaml::Controls::StackPanel identity;
    winrt::Microsoft::UI::Xaml::Controls::Border iconBorder;
    winrt::Microsoft::UI::Xaml::Controls::Image icon;
    winrt::Microsoft::UI::Xaml::Controls::TextBlock caption;
    winrt::Microsoft::UI::Xaml::Controls::Button back{nullptr};
};

// Construct before inserting into the window. The back action already belongs
// to the caller; no handler, navigation policy or strong Ui capture is added.
// Native title-bar height is an explicit input, never guessed as 48 from a crop.
inline Parts create(winrt::Microsoft::UI::Xaml::Controls::Button const& back,
                    winrt::Microsoft::UI::Xaml::Media::ImageSource const& privateIcon,
                    double nativeTitlebarHeight,winrt::hstring const& caption=L"Media Player") {
    namespace xaml=winrt::Microsoft::UI::Xaml;
    namespace controls=xaml::Controls;
    if(!back||back.Parent()||!std::isfinite(nativeTitlebarHeight)||nativeTitlebarHeight<=0)
        throw winrt::hresult_invalid_argument();
    Parts out;out.back=back;
    for (auto unit : {xaml::GridUnitType::Auto, xaml::GridUnitType::Auto,
                      xaml::GridUnitType::Auto, xaml::GridUnitType::Star}) {
        controls::ColumnDefinition column;
        column.Width({1,unit});
        out.view.ColumnDefinitions().Append(column);
    }
    back.Width(backWidth);back.Height(std::min(systemBackStyleHeight,nativeTitlebarHeight));back.MinHeight(0);
    back.Padding({0});back.FontSize(backGlyphSize);
    back.HorizontalContentAlignment(xaml::HorizontalAlignment::Center);
    back.VerticalContentAlignment(xaml::VerticalAlignment::Center);
    // Remove only the disabled fill in the regular themes. Keep the stock
    // disabled glyph, enabled states, focus cues and high-contrast resources.
    auto themes = back.Resources().ThemeDictionaries();
    for (const wchar_t* name : {L"Light", L"Dark"}) {
        const auto key = winrt::box_value(winrt::hstring{name});
        const bool exists = themes.HasKey(key);
        auto resources = exists ? themes.Lookup(key).as<xaml::ResourceDictionary>()
                                : xaml::ResourceDictionary();
        resources.Insert(winrt::box_value(L"ButtonBackgroundDisabled"),
                         xaml::Media::SolidColorBrush({0,0,0,0}));
        if (!exists) themes.Insert(key, resources);
    }
    out.view.Children().Append(back);
    out.identity.Orientation(controls::Orientation::Horizontal);
    controls::Grid::SetColumn(out.identity,1);
    out.iconBorder.MaxWidth(iconBorderMaximum);
    out.iconBorder.Margin({smallInset,0,0,0});
    out.iconBorder.Padding({smallInset,smallInset,smallInset,smallInset});
    out.iconBorder.VerticalAlignment(xaml::VerticalAlignment::Center);
    // Reserve the known square extent before the asynchronous local image decode.
    out.icon.Width(24);out.icon.Height(24);
    out.icon.Source(privateIcon);
    xaml::Automation::AutomationProperties::SetAccessibilityView(out.icon,xaml::Automation::Peers::AccessibilityView::Raw);
    out.iconBorder.Child(out.icon);out.identity.Children().Append(out.iconBorder);
    out.caption.Text(caption);out.caption.FontSize(captionSize);out.caption.FontWeight({400});
    out.caption.FontFamily(xaml::Media::FontFamily(L"XamlAutoFontFamily"));
    out.caption.Margin({smallInset,0,0,0});out.caption.VerticalAlignment(xaml::VerticalAlignment::Center);
    out.caption.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
    out.identity.Children().Append(out.caption);out.view.Children().Append(out.identity);
    controls::Grid::SetColumn(out.dragRegion,3);
    out.dragRegion.Background(xaml::Media::SolidColorBrush({0,0,0,0}));
    out.view.Children().Append(out.dragRegion);
    return out;
}

// Keep Search in the NavigationView template's own pane slot. Add the
// vertical inset there, without moving the NavigationView content or title.
inline void attachSearch(winrt::Microsoft::UI::Xaml::Controls::NavigationView const& navigation,
                         winrt::Microsoft::UI::Xaml::Controls::AutoSuggestBox const& search) {
    namespace xaml=winrt::Microsoft::UI::Xaml;namespace controls=xaml::Controls;
    if(navigation.PaneHeader()==search)navigation.PaneHeader(nullptr);
    search.ClearValue(xaml::FrameworkElement::WidthProperty());
    search.ClearValue(xaml::FrameworkElement::HeightProperty());
    // The stock 40-DIP search host centers its child. Grow the host too,
    // so the menu below moves eight DIPs and the field keeps its full height.
    navigation.Resources().Insert(winrt::box_value(L"NavigationViewAutoSuggestAreaHeight"), winrt::box_value(48.));
    search.Margin({0,8,0,0});
    search.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
    search.QueryIcon(controls::SymbolIcon(controls::Symbol::Find));
    navigation.CompactPaneLength(compactPane);
    navigation.AutoSuggestBox(search);
}
} // namespace media::ui::reference_titlebar

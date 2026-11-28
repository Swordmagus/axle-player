// Factual Zest/Fluent palette values from pinned117 and framework002.
// Public resource adapter; owns no events, timers or playback objects.
#pragma once
#include <array>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
namespace media::ui::reference_accent {
namespace x=winrt::Microsoft::UI::Xaml;
using Brush=x::Media::SolidColorBrush;
inline winrt::Windows::UI::Color color(bool light,bool system) {
    using namespace winrt::Windows::UI::ViewManagement;
    return system ? UISettings().GetColorValue(light?UIColorType::AccentDark1:UIColorType::AccentLight2)
                  : light?winrt::Windows::UI::Color{255,208,63,10}:winrt::Windows::UI::Color{255,255,130,50};
}
// Template instances keep references to these brushes. Changing their colour
// updates existing controls on all XamlRoots in the same UI turn.
class LiveAccent {
    using Dictionary=x::ResourceDictionary;
    struct Shades {
        Brush normal, hover, pressed;
        void set(winrt::Windows::UI::Color value) const {
            normal.Color(value);
            hover.Color(value);
            pressed.Color(value);
            hover.Opacity(.9);
            pressed.Opacity(.8);
        }
        Dictionary resources() const {
            Dictionary d;
            auto put=[&](std::wstring const& key, Brush const& brush) {
                d.Insert(winrt::box_value(winrt::hstring(key)),brush);
            };
            for (auto prefix : {L"SliderTrackValueFill",L"SliderThumbBackground",L"ToggleSwitchFillOn",
                L"ToggleSwitchStrokeOn",L"RadioButtonOuterEllipseCheckedFill",L"RadioButtonOuterEllipseCheckedStroke",
                L"CheckBoxCheckBackgroundFillChecked",L"CheckBoxCheckBackgroundStrokeChecked",
                L"CheckBoxCheckBackgroundFillIndeterminate",L"CheckBoxCheckBackgroundStrokeIndeterminate",
                L"ToggleButtonBackgroundChecked",L"AccentButtonBackground",L"HyperlinkButtonForeground"}) {
                put(prefix,normal);
                put(std::wstring(prefix)+L"PointerOver",hover);
                put(std::wstring(prefix)+L"Pressed",pressed);
            }
            for (auto key : {L"AccentFillColorDefaultBrush",L"AccentTextFillColorPrimaryBrush",
                L"AccentFillColorSelectedTextBackgroundBrush",L"TextControlSelectionHighlightColor",
                L"TextControlBorderBrushFocused",L"NavigationViewSelectionIndicatorForeground",
                L"ComboBoxItemPillFillBrush",L"ListViewItemSelectionIndicatorBrush",
                L"ListViewItemSelectionIndicatorPointerOverBrush",L"ListViewItemSelectionIndicatorPressedBrush",
                L"ListViewItemCheckBoxSelectedBrush",L"ProgressRingForegroundThemeBrush"}) put(key,normal);
            for (auto key : {L"AccentFillColorSecondaryBrush",L"AccentTextFillColorSecondaryBrush",
                 L"ListViewItemCheckBoxSelectedPointerOverBrush"}) put(key,hover);
            for (auto key : {L"AccentFillColorTertiaryBrush",L"AccentTextFillColorTertiaryBrush",
                 L"ListViewItemCheckBoxSelectedPressedBrush"}) put(key,pressed);
            return d;
        }
    };
    Shades light_,dark_;
public:
    void select(bool system) const { light_.set(color(true,system)); dark_.set(color(false,system)); }
    Brush primary(bool light) const { return light?light_.normal:dark_.normal; }
    void attach(Dictionary const& destination) const {
        Dictionary overlay;
        auto themes=overlay.ThemeDictionaries();
        themes.Insert(winrt::box_value(L"Light"),light_.resources());
        themes.Insert(winrt::box_value(L"Default"),dark_.resources());
        themes.Insert(winrt::box_value(L"HighContrast"),Dictionary{});
        destination.MergedDictionaries().Append(overlay);
    }
};
class Palette {
    std::array<Brush,4> backgrounds_{nullptr,nullptr,nullptr,nullptr};
    std::array<Brush,4> foregrounds_{nullptr,nullptr,nullptr,nullptr};
  public:
    Palette(bool light,bool system) {
        const auto fill=color(light,system);
        for(unsigned i=0;i<3;++i){backgrounds_[i]=Brush(fill);backgrounds_[i].Opacity(i==0?1:i==1?.9:.8);}
        backgrounds_[3]=Brush(light?winrt::Windows::UI::Color{55,0,0,0}:winrt::Windows::UI::Color{40,255,255,255});
        foregrounds_[0]=Brush(light?winrt::Windows::UI::Color{255,255,255,255}:winrt::Windows::UI::Color{255,0,0,0});
        foregrounds_[1]=foregrounds_[0];
        foregrounds_[2]=Brush(light?winrt::Windows::UI::Color{179,255,255,255}:winrt::Windows::UI::Color{128,0,0,0});
        foregrounds_[3]=Brush(light?winrt::Windows::UI::Color{255,255,255,255}:winrt::Windows::UI::Color{135,255,255,255});
    }
    void install(x::Controls::Control const& control,bool split)const {
        auto resources=control.Resources();
        const std::wstring prefix=split?L"SplitButton":L"AccentButton";
        constexpr wchar_t const* suffixes[]={L"",L"PointerOver",L"Pressed",L"Disabled"};
        for(unsigned i=0;i<4;++i){
            resources.Insert(winrt::box_value(prefix+L"Background"+suffixes[i]),backgrounds_[i]);
            resources.Insert(winrt::box_value(prefix+L"Foreground"+suffixes[i]),foregrounds_[i]);
        }
        if(split){resources.Insert(winrt::box_value(L"SplitButtonForegroundSecondary"),foregrounds_[0]);
            resources.Insert(winrt::box_value(L"SplitButtonForegroundSecondaryPressed"),foregrounds_[2]);}
        control.Background(backgrounds_[0]);control.Foreground(foregrounds_[0]);
    }
};
}

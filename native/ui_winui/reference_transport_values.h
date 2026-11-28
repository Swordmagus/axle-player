// Independent factual values from the pinned 11.2609.11.0 declarations.
// No private templates, resource payloads, images or native bodies are copied.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace media::ui::reference_transport {
enum class Theme { dark, light };
enum class Accent { zest, system };
enum class Interaction : std::size_t { normal, pointerOver, pressed, disabled };
enum class ButtonRole { command, play, compactPlay };
struct Geometry {
    double size, radius, border, margin, iconSize;
};
// MediaTransportControlsStyle resources 59–64, 69–75, 355–364, 663–669.
constexpr Geometry geometry(ButtonRole role) noexcept {
    return role==ButtonRole::play ? Geometry{50,25,4,4,22}
         : role==ButtonRole::compactPlay ? Geometry{36,18,2,4,22}
                                        : Geometry{36,18,2,4,16};
}
constexpr double commandPanelHeaderHeight=80;
constexpr double commandContainerVerticalMargin=8;
constexpr double seekMinimumWidth=80;
constexpr double timelineSideMargin=16;
constexpr double surfaceTopBorder=1;

struct GradientStop {double offset;std::uint32_t argb;};
inline constexpr std::array<GradientStop,7> zestNormal{{
    {.29,0xFFED7525},{.41,0xFFE15963},{.52,0xFFCF427E},{.64,0xFFB5318B},
    {.76,0xFF962C8D},{.87,0xFF712E85},{1,0xFF483174}}};
inline constexpr std::array<GradientStop,7> zestPointerOver{{
    {.19,0xFFED7525},{.30,0xFFE15963},{.42,0xFFCF427E},{.53,0xFFB5318B},
    {.65,0xFF962C8D},{.77,0xFF712E85},{.89,0xFF483174}}};
inline constexpr std::array<GradientStop,6> zestPressed{{
    {.40,0xFFED7525},{.53,0xFFE15963},{.66,0xFFCF427E},{.79,0xFFB5318B},
    {.92,0xFF962C8D},{1,0xFF712E85}}};
struct GradientEndpoints {double startY,endY;};
constexpr GradientEndpoints endpoints(Interaction state) noexcept {
    return state==Interaction::pointerOver ? GradientEndpoints{.135,.865}
         : state==Interaction::pressed ? GradientEndpoints{.17,.83}
                                       : GradientEndpoints{.15,.85};
}
// State order: normal, pointer-over, pressed, disabled. Values resolve the
// actual reference's WinUI 2.8 semantic brush aliases, not current screen RGB.
struct Colors {
    std::array<std::uint32_t,4> commandBackground,foreground,playBackground;
    std::uint32_t transparent,disabledOutline,librarySurface,playbackSurface,surfaceBorder;
};
constexpr Colors colors(Theme theme) noexcept {
    if(theme==Theme::light)return {
        {0x00FFFFFF,0x09000000,0x06000000,0x00FFFFFF},
        {0xE4000000,0xE4000000,0x9E000000,0x5C000000},
        {0xB3FFFFFF,0x80F9F9F9,0x4DF9F9F9,0x4DF9F9F9},
        0x00FFFFFF,0x0F000000,0x80FFFFFF,0xC9FFFFFF,0x0F000000};
    return {
        {0x00FFFFFF,0x0FFFFFFF,0x0AFFFFFF,0x00FFFFFF},
        {0xFFFFFFFF,0xFFFFFFFF,0xC5FFFFFF,0x5DFFFFFF},
        {0x0FFFFFFF,0x15FFFFFF,0x08FFFFFF,0x0BFFFFFF},
        0x00FFFFFF,0x14FFFFFF,0x4C3A3A3A,0xB31C1C1C,0x19000000};
}

// This is declaration order, not recovered native CanExecute/visibility.
// Unsupported commands must not become working-looking UI placeholders.
enum class OverflowId { properties,separator,clipchamp,clipchampSeparator,equalizer,speed,
    cast,videoSettings,skipBackward,skipForward,shuffle,repeat,fullscreen };
struct OverflowEntry {OverflowId id;std::wstring_view label,glyphKey;bool initiallyCollapsed;};
inline constexpr std::array<OverflowEntry,13> overflowOrder{{
    {OverflowId::properties,L"Properties",L"MTCViewFileInfoGlyph",false},
    {OverflowId::separator,L"",L"",false},
    {OverflowId::clipchamp,L"Edit with Clipchamp",L"ClipChampGlyph",false},
    {OverflowId::clipchampSeparator,L"",L"",false},
    {OverflowId::equalizer,L"Equalizer",L"MTCEqualizerGlyph",false},
    {OverflowId::speed,L"Speed",L"MTCPlaybackRateGlyph",false},
    {OverflowId::cast,L"Cast to device",L"MTCCastToGlyph",false},
    {OverflowId::videoSettings,L"Video settings",L"VideoSettingsGlyph",false},
    {OverflowId::skipBackward,L"Skip back 10 seconds",L"MTCSkipBackwardGlyph",false},
    {OverflowId::skipForward,L"Skip forward 30 seconds",L"MTCSkipForwardGlyph",false},
    {OverflowId::shuffle,L"",L"MTCShuffleOffCommandGlyph",true},
    {OverflowId::repeat,L"",L"MTCRepeatOffGlyph",true},
    {OverflowId::fullscreen,L"",L"MTCEnterFullScreenGlyph",true}}};
// EN-US PRI numeric labels; command parameters in XBF are named enum values.
inline constexpr std::array<double,5> speedChoices{.25,.5,1,1.5,2};
} // namespace media::ui::reference_transport

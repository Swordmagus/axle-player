// Public WinUI arrangement from typed EmptyPageMessageControl015 and its
// library declarations. Private SVGs are separately staged; no asset embedded.
#pragma once
#include <string_view>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>

namespace media::ui::reference_empty_media {
namespace xaml=winrt::Microsoft::UI::Xaml;
namespace controls=xaml::Controls;
enum class Kind { music,video,playlists };
struct Content {
    std::wstring_view title,message,actionLabel,actionGlyphKey,assetRelativePath;
};
inline constexpr Content content(Kind kind) {
    switch(kind) {
    case Kind::music: return {L"We couldn't find any music",
        L"Your music library doesn't contain any music content.",L"Add folder",
        L"AddFolderGlyph",L"reference-assets/MusicGradient.svg"};
    case Kind::video: return {L"We couldn't find any videos",
        L"Your video library doesn't contain any video content.",L"Add folder",
        L"AddFolderGlyph",L"reference-assets/VideoGradient.svg"};
    case Kind::playlists: return {L"You don't have any playlists",L"",L"Create a new playlist",
        L"NewPlaylistGlyph",L"reference-assets/PlaylistGradient.svg"};
    }
    throw winrt::hresult_invalid_argument();
}
inline constexpr double artworkSize=150,artworkNarrowSize=90;
inline constexpr double textMaximumWidth=416,textGap=32,textNarrowGap=16;
inline constexpr double scrollSidePadding=40,scrollNarrowSidePadding=4;
inline constexpr double titleSize=28,titleLineHeight=36;
inline constexpr double messageSize=14,messageLineHeight=20,textBottomMargin=8;
inline constexpr double commandGlyphSize=12,commandGap=8;
// PlayQueuePage091 contains commands plus a list, no EmptyPageMessageControl.
// Keep its existing Open/Add toolbar; no invented empty-state art or message.
inline constexpr bool queueHasEmptyHero=false;

struct Parts {
    controls::ScrollViewer view;
    controls::Grid hero;
    controls::Image artwork;
    controls::StackPanel panel;
    controls::TextBlock title,message;
    controls::Button action{nullptr};
};

// No Resize event is added. The owner feeds its actual viewport-state decision;
// these declarations do not independently prove the Narrow width threshold.
inline void setNarrow(Parts const& parts,bool narrow) {
    const double size=narrow?artworkNarrowSize:artworkSize;
    const double side=narrow?scrollNarrowSidePadding:scrollSidePadding;
    parts.artwork.Width(size);parts.artwork.Height(size);
    parts.panel.Margin({narrow?textNarrowGap:textGap,0,0,0});
    parts.view.Padding({side,0,side,0});
}

// Existing actions remain on the supplied button; no handler is installed and
// no Ui/Store owner is captured. The caller applies its AccentButtonStyle and
// semantic icon factory. Do not supply an already parented FontIcon.
inline void prepareButton(Kind kind,controls::Button const& action,
                          controls::FontIcon const& semanticIcon) {
    if(!action||!semanticIcon||semanticIcon.Parent())
        throw winrt::hresult_invalid_argument();
    controls::StackPanel face;
    face.Orientation(controls::Orientation::Horizontal);
    semanticIcon.FontSize(commandGlyphSize);
    semanticIcon.Margin({0,0,commandGap,0});
    semanticIcon.VerticalAlignment(xaml::VerticalAlignment::Center);
    xaml::Automation::AutomationProperties::SetAccessibilityView(
        semanticIcon,xaml::Automation::Peers::AccessibilityView::Raw);
    face.Children().Append(semanticIcon);
    controls::TextBlock label;
    label.Text(winrt::hstring(content(kind).actionLabel));label.FontSize(messageSize);
    label.FontWeight({400});label.TextWrapping(xaml::TextWrapping::NoWrap);
    label.VerticalAlignment(xaml::VerticalAlignment::Center);
    xaml::Automation::AutomationProperties::SetAccessibilityView(
        label,xaml::Automation::Peers::AccessibilityView::Raw);
    face.Children().Append(label);
    action.Content(face);
    action.ClearValue(xaml::FrameworkElement::MinHeightProperty());
    action.HorizontalAlignment(xaml::HorizontalAlignment::Left);
}

// Place in the empty library content area (typically rows1+2), after hiding the
// data-only list/header commands. Do not use a search-filter result count as an
// empty-library predicate. An optional missing SVG leaves the existing action
// usable; source asset loading success must be checked by the UI owner.
inline Parts create(Kind kind,xaml::Media::ImageSource const& privateArtwork,
                    controls::Button const& existingAction,
                    xaml::Media::Brush const& secondaryText,bool narrow=false) {
    if(!existingAction||existingAction.Parent()||!secondaryText)
        throw winrt::hresult_invalid_argument();
    const auto copy=content(kind);
    Parts out;out.action=existingAction;
    out.view.HorizontalAlignment(xaml::HorizontalAlignment::Center);
    out.view.VerticalAlignment(xaml::VerticalAlignment::Center);
    out.view.VerticalScrollBarVisibility(controls::ScrollBarVisibility::Auto);
    controls::ColumnDefinition artColumn,textColumn;
    artColumn.Width({1,xaml::GridUnitType::Auto});
    textColumn.Width({1,xaml::GridUnitType::Star});
    out.hero.ColumnDefinitions().Append(artColumn);
    out.hero.ColumnDefinitions().Append(textColumn);
    out.artwork.Source(privateArtwork);
    out.artwork.Stretch(xaml::Media::Stretch::Uniform);
    xaml::Automation::AutomationProperties::SetAccessibilityView(
        out.artwork,xaml::Automation::Peers::AccessibilityView::Raw);
    out.hero.Children().Append(out.artwork);
    out.panel.MaxWidth(textMaximumWidth);
    out.panel.VerticalAlignment(xaml::VerticalAlignment::Center);
    controls::Grid::SetColumn(out.panel,1);
    for(auto const& text:{out.title,out.message}) {
        text.FontFamily(xaml::Media::FontFamily(L"XamlAutoFontFamily"));
        text.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
        text.TextWrapping(xaml::TextWrapping::Wrap);
        text.TextLineBounds(xaml::TextLineBounds::Full);
        text.LineStackingStrategy(xaml::LineStackingStrategy::MaxHeight);
        text.OpticalMarginAlignment(xaml::OpticalMarginAlignment::TrimSideBearings);
        text.HorizontalAlignment(xaml::HorizontalAlignment::Left);
        text.Margin({0,0,0,textBottomMargin});
    }
    out.title.Text(winrt::hstring(copy.title));
    out.title.FontSize(titleSize);out.title.FontWeight({600});out.title.LineHeight(titleLineHeight);
    out.message.Text(winrt::hstring(copy.message));
    out.message.FontSize(messageSize);out.message.FontWeight({350});
    out.message.LineHeight(messageLineHeight);out.message.Foreground(secondaryText);
    if(copy.message.empty())out.message.Visibility(xaml::Visibility::Collapsed);
    out.panel.Children().Append(out.title);out.panel.Children().Append(out.message);
    out.action.HorizontalAlignment(xaml::HorizontalAlignment::Left);
    out.panel.Children().Append(out.action);
    out.hero.Children().Append(out.panel);out.view.Content(out.hero);
    setNarrow(out,narrow);
    return out;
}
} // namespace media::ui::reference_empty_media

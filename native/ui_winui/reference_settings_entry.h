// Independent public WinUI arrangement of the observed library Settings row.
// Values: pinned typed002:13-23,094:31-45 and108 BigIconFontSize;
// raw assets/code not embedded.
#pragma once
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>

namespace media::ui::reference_settings {
inline constexpr double libraryEntryMinimumHeight=52;
inline constexpr double libraryEntryLeft=58,libraryEntryTop=8;
inline constexpr double libraryEntryRight=44,libraryEntryBottom=8;
inline constexpr double libraryEntrySeparator=1;
inline constexpr double removeLeft=5,removeTop=5,removeRight=4,removeBottom=4;
inline constexpr double pathFontSize=14,removeGlyphSize=16;

// Call before parenting either element. The caller owns path text, semantic
// Clear glyph, action, accessible name and tooltip. This adds no handlers and
// does not retain the caller/Store or change any folder/removal behavior.
// The enclosing expander's details container must have zero padding for this
// item collection; Theme/Accent content can retain their separate padding.
inline winrt::Microsoft::UI::Xaml::Controls::Border libraryEntry(
    winrt::Microsoft::UI::Xaml::Controls::TextBlock const& path,
    winrt::Microsoft::UI::Xaml::Controls::Button const& remove,
    winrt::Microsoft::UI::Xaml::Media::Brush const& separator) {
    namespace xaml=winrt::Microsoft::UI::Xaml;
    namespace controls=xaml::Controls;
    if(!path||!remove||!separator||path.Parent()||remove.Parent())
        throw winrt::hresult_invalid_argument();
    controls::Grid content;
    controls::ColumnDefinition nameColumn,removeColumn;
    nameColumn.Width({1,xaml::GridUnitType::Star});
    removeColumn.Width({1,xaml::GridUnitType::Auto});
    content.ColumnDefinitions().Append(nameColumn);
    content.ColumnDefinitions().Append(removeColumn);
    path.FontSize(pathFontSize);
    path.TextWrapping(xaml::TextWrapping::Wrap);
    path.Margin({0});
    path.VerticalAlignment(xaml::VerticalAlignment::Center);
    content.Children().Append(path);
    // main's general-purpose button helper supplies MinHeight36. That local
    // override would enlarge these compact source-derived Clear buttons.
    remove.ClearValue(xaml::FrameworkElement::WidthProperty());
    remove.ClearValue(xaml::FrameworkElement::HeightProperty());
    remove.MinHeight(0);remove.MinWidth(0);
    remove.Padding({removeLeft,removeTop,removeRight,removeBottom});
    remove.Margin({0});
    remove.HorizontalAlignment(xaml::HorizontalAlignment::Right);
    remove.VerticalAlignment(xaml::VerticalAlignment::Center);
    controls::Grid::SetColumn(remove,1);
    content.Children().Append(remove);
    controls::Border out;
    out.MinHeight(libraryEntryMinimumHeight);
    out.Padding({libraryEntryLeft,libraryEntryTop,libraryEntryRight,libraryEntryBottom});
    out.BorderThickness({0,libraryEntrySeparator,0,0});
    out.BorderBrush(separator);
    out.Child(content);
    return out;
}
} // namespace media::ui::reference_settings

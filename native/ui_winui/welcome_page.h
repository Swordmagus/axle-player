#pragma once
#include <filesystem>
#include <functional>
#include <cstdint>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
namespace media::ui {
// The local PNG is separately staged and hash-bound; no private resource bytes
// are embedded in this source. No image is a selectable library item.
inline winrt::fire_and_forget loadWelcomeArtwork(
    winrt::Microsoft::UI::Xaml::Media::Imaging::BitmapImage target,
    std::filesystem::path path,
    std::function<void(std::int32_t,wchar_t const*)> completed = {}) {
    wchar_t const* stage=L"get-file";
    try {
        path.make_preferred();
        auto file = co_await winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(path.wstring());
        stage=L"open-stream";
        auto stream = co_await file.OpenAsync(winrt::Windows::Storage::FileAccessMode::Read);
        stage=L"decode";
        co_await target.SetSourceAsync(stream);
        if(completed)completed(0,L"decoded");
    } catch (...) {
        const auto error=winrt::to_hresult().value;
        try {if(completed)completed(error,stage);}catch(...){}
        // Missing local art leaves the fully usable welcome commands.
    }
}
inline winrt::Microsoft::UI::Xaml::Controls::Grid welcomePage(
    winrt::Microsoft::UI::Xaml::Media::Imaging::BitmapImage const& artwork,
    winrt::Microsoft::UI::Xaml::Controls::SplitButton const& openMenu) {
    namespace x = winrt::Microsoft::UI::Xaml;
    namespace c = x::Controls;
    c::Grid hero;
    hero.HorizontalAlignment(x::HorizontalAlignment::Stretch);
    hero.VerticalAlignment(x::VerticalAlignment::Center);
    hero.MaxWidth(720);
    for (auto unit : {x::GridUnitType::Auto, x::GridUnitType::Star}) {
        c::ColumnDefinition column; column.Width({1, unit}); hero.ColumnDefinitions().Append(column);
    }
    c::Image image; image.Width(280); image.Height(280);
    x::Automation::AutomationProperties::SetAccessibilityView(image, x::Automation::Peers::AccessibilityView::Raw);
    image.Source(artwork); hero.Children().Append(image);
    c::StackPanel panel; panel.MaxWidth(416); panel.Margin({24,0,0,0});
    panel.VerticalAlignment(x::VerticalAlignment::Center); c::Grid::SetColumn(panel,1);
    c::TextBlock title; title.Text(L"Meet the new Media Player"); title.FontSize(28);
    title.FontWeight({600}); title.LineHeight(36); title.TextWrapping(x::TextWrapping::Wrap);
    panel.Children().Append(title);
    c::TextBlock message; message.Text(L"Use this app to play your audio and video files and explore your personal libraries.");
    message.FontSize(14); message.FontWeight({350}); message.LineHeight(20); message.Opacity(.7);
    message.TextWrapping(x::TextWrapping::Wrap); message.Margin({0,8,0,8});
    panel.Children().Append(message); panel.Children().Append(openMenu); hero.Children().Append(panel);
    auto weakImage=winrt::make_weak(image); auto weakPanel=winrt::make_weak(panel);
    hero.SizeChanged([weakImage,weakPanel](auto const&, x::SizeChangedEventArgs const& args) {
        if (auto target=weakImage.get()) {
            const bool narrow=args.NewSize().Width<720;
            target.Width(narrow?168:280); target.Height(narrow?168:280);
            if(auto p=weakPanel.get())p.Margin({narrow?12.:24.,0,0,0});
        }
    });
    // The UI owner shares one decoded source across page replacements.
    // This avoids starting unbounded overlapping reads during rapid navigation.
    return hero;
}
}

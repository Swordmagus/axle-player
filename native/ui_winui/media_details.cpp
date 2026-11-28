#include "media_details.h"
#include "../src/media_probe.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Text.h>
#include <atomic>
#include <cmath>
#include <cwchar>

namespace media {
namespace {
namespace xaml = winrt::Microsoft::UI::Xaml;
namespace controls = winrt::Microsoft::UI::Xaml::Controls;
std::atomic_flag detailsActive = ATOMIC_FLAG_INIT;

controls::TextBlock text(const std::wstring &value, double size = 14) {
  controls::TextBlock block;
  block.Text(value);
  block.FontSize(size);
  block.TextWrapping(xaml::TextWrapping::Wrap);
  return block;
}

void row(controls::StackPanel const &panel, const std::wstring &label, const std::wstring &value) {
  controls::Grid grid;
  grid.ColumnSpacing(16);
  controls::ColumnDefinition nameColumn, valueColumn;
  nameColumn.Width(xaml::GridLength{136, xaml::GridUnitType::Pixel});
  valueColumn.Width(xaml::GridLength{1, xaml::GridUnitType::Star});
  grid.ColumnDefinitions().Append(nameColumn);
  grid.ColumnDefinitions().Append(valueColumn);
  auto name = text(label);
  name.Opacity(0.72);
  auto data = text(value.empty() ? L"Not reported" : value);
  data.IsTextSelectionEnabled(true);
  controls::Grid::SetColumn(data, 1);
  grid.Children().Append(name);
  grid.Children().Append(data);
  panel.Children().Append(grid);
}

std::wstring duration(const std::wstring &milliseconds) {
  if (milliseconds.empty())
    return {};
  wchar_t *end = nullptr;
  double value = std::wcstod(milliseconds.c_str(), &end);
  if (!end || end == milliseconds.c_str() || *end || !std::isfinite(value) || value < 0 || value > 1e12)
    return milliseconds;
  long long seconds = static_cast<long long>(std::round(value / 1000));
  wchar_t formatted[64]{};
  if (seconds >= 3600)
    swprintf(formatted, 64, L"%lld:%02lld:%02lld", seconds / 3600, seconds / 60 % 60, seconds % 60);
  else
    swprintf(formatted, 64, L"%lld:%02lld", seconds / 60, seconds % 60);
  return formatted;
}

controls::StackPanel content(MediaDetails const &details, std::wstring const &path) {
  controls::StackPanel panel;
  panel.Spacing(11);
  panel.MinWidth(400);
  std::wstring name = L"Selected item";
  try {
    if (path.find(L"://") == std::wstring::npos)
      name = std::filesystem::path(path).filename().wstring();
  } catch (...) {
  }
  auto item = text(name, 16);
  item.FontWeight(winrt::Windows::UI::Text::FontWeight{600});
  panel.Children().Append(item);
  panel.Children().Append(text(L"Source format", 18));
  if (!details.available) {
    panel.Children().Append(text(details.error.empty() ? L"Source details could not be read for this item."
                                                      : details.error));
  } else {
    row(panel, L"Container", details.container);
    row(panel, L"Duration", duration(details.durationMilliseconds));
    row(panel, L"Video tracks", std::to_wstring(details.videoStreams));
    row(panel, L"Audio tracks", std::to_wstring(details.audioStreams));
    row(panel, L"Subtitle tracks", std::to_wstring(details.subtitleStreams));
    if (details.videoStreams) {
      panel.Children().Append(text(
          L"Stream numbers follow source metadata order and may differ from playback track IDs.", 12));
      for (const auto &stream : details.videoDetails) {
        auto heading = text(L"Video stream " + std::to_wstring(stream.index + 1), 16);
        heading.FontWeight(winrt::Windows::UI::Text::FontWeight{600});
        heading.Margin(xaml::Thickness{0, 10, 0, 0});
        panel.Children().Append(heading);
        row(panel, L"Source ID", stream.id);
        if (!stream.title.empty())
          row(panel, L"Title", stream.title);
        row(panel, L"Video codec", stream.codec);
        row(panel, L"Dimensions", stream.width.empty() || stream.height.empty()
                                     ? L""
                                     : stream.width + L" × " + stream.height);
        row(panel, L"Bit depth", stream.bitDepth.empty() ? L"" : stream.bitDepth + L" bit");
        row(panel, L"Transfer", stream.transfer);
        row(panel, L"Primaries", stream.primaries);
        row(panel, L"HDR metadata", stream.hdrFormat);
        if (!stream.dolbyVisionProfile.empty())
          row(panel, stream.dolbyVision ? L"Dolby Vision profile" : L"HDR profile", stream.dolbyVisionProfile);
        if (stream.dolbyVision || stream.pq || stream.hlg) {
          std::wstring signals;
          if (stream.dolbyVision) signals = L"Dolby Vision metadata";
          if (stream.pq) signals += (signals.empty() ? L"" : L", ") + std::wstring(L"PQ transfer");
          if (stream.hlg) signals += (signals.empty() ? L"" : L", ") + std::wstring(L"HLG transfer");
          row(panel, L"Source signals", signals);
        }
      }
      if (details.videoDetails.empty())
        panel.Children().Append(text(L"Per-stream video metadata was not reported.", 12));
      if (details.videoDetailsTruncated)
        panel.Children().Append(text(L"Showing source details for the first " +
            std::to_wstring(details.videoDetails.size()) + L" video streams; further streams were not inspected.", 12));
    }
    if (details.audioStreams)
      row(panel, details.audioStreams > 1 ? L"Audio codec (first stream)" : L"Audio codec", details.audioCodec);
  }
  auto output = text(L"Output and display", 18);
  output.Margin(xaml::Thickness{0, 12, 0, 0});
  panel.Children().Append(output);
  panel.Children().Append(text(L"Not measured"));
  panel.Children().Append(text(
      L"File metadata does not verify the display's output format, native Dolby Vision delivery, "
      L"Atmos playback, or measured colour accuracy.",
      12));
  return panel;
}
} // namespace

winrt::fire_and_forget showMediaDetails(winrt::Microsoft::UI::Xaml::XamlRoot const &root,
                                      std::filesystem::path const &projectRoot, std::wstring path, ui::PlaybackDialogPresenter present) {
  if (!root || detailsActive.test_and_set())
    co_return;
  struct ReleaseActive {
    ~ReleaseActive() { detailsActive.clear(); }
  } release;
  try {
    auto weakRoot = winrt::make_weak(root);
    auto ownedProject = projectRoot;
    auto ownedPath = std::move(path);
    winrt::apartment_context ui;
    co_await winrt::resume_background();
    MediaDetails details;
    try {
      MediaProbe probe(ownedProject / L"runtimes" / L"mpc-hc-x64");
      details = probe.inspect(ownedPath);
    } catch (...) {
      details.error = L"Source details could not be read for this item.";
    }
    co_await ui;
    auto currentRoot = weakRoot.get();
    if (!currentRoot)
      co_return;
    auto currentContent = currentRoot.Content().try_as<xaml::FrameworkElement>();
    if (!currentContent || !currentContent.IsLoaded())
      co_return;
    controls::ContentDialog dialog;
    dialog.Title(winrt::box_value(L"Media details"));
    dialog.CloseButtonText(L"Close");
    dialog.DefaultButton(controls::ContentDialogButton::Close);
    controls::ScrollViewer scroll;
    scroll.MaxHeight(480);
    scroll.HorizontalScrollBarVisibility(controls::ScrollBarVisibility::Disabled);
    scroll.VerticalScrollBarVisibility(controls::ScrollBarVisibility::Auto);
    scroll.Content(content(details, ownedPath));
    dialog.Content(scroll);
    co_await present(dialog);
  } catch (...) {
    // Window closure, disconnected dispatcher or an already-open modal dialog
    // must not escape fire_and_forget and terminate the application.
  }
}
} // namespace media

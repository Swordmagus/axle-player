#pragma once
#include <windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <winrt/base.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include "playback_dialog.h"
#include <filesystem>
#include <string>

namespace media {
// Explicit user action only. Copies inputs before suspension, probes on a worker,
// and uses a weak XamlRoot so a closed window cannot receive a late dialog.
winrt::fire_and_forget showMediaDetails(winrt::Microsoft::UI::Xaml::XamlRoot const &root,
                                      std::filesystem::path const &projectRoot, std::wstring path, ui::PlaybackDialogPresenter present);
}

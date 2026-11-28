// Semantic values from the pinned XBF declarations; no font bytes embedded.
#pragma once
#include <array>
#include <cmath>
#include <filesystem>
#include <string_view>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>

namespace media::ui {
inline constexpr wchar_t systemIconFonts[] = L"Segoe Fluent Icons, Segoe MDL2 Assets";

struct ReferenceIconBinding {
    std::wstring_view key;
    wchar_t glyph, fallback;
    bool privateFontCovered;
};
inline constexpr std::array<ReferenceIconBinding, 93> referenceIconBindings{{
    {L"NewPlaylistGlyph", L'\uE710', L'\uE710', true},
    {L"MusicLibraryCommandGlyph", L'\uE940', L'\uE8D6', true},
    {L"VideoLibraryCommandGlyph", L'\uE8B2', L'\uE8B2', true},
    {L"FileLibraryCommandGlyph", L'\uEA69', L'\uEA69', true},
    {L"FolderLibraryCommandGlyph", L'\uE8B7', L'\uE8B7', true},
    {L"AlbumLibraryCommandGlyph", L'\uE93C', L'\uE93C', true},
    {L"ArtistLibraryCommandGlyph", L'\uE77B', L'\uE77B', true},
    {L"PlaylistLibraryCommandGlyph", L'\uED3B', L'\uE93C', true},
    {L"PlaylistsCommandGlyph", L'\uED3B', L'\uE93C', true},
    {L"PlayQueueCommandGlyph", L'\uE93F', L'\uE8FD', true},
    {L"HomeGlyph", L'\uE80F', L'\uE80F', true},
    {L"OpenFilesCommandGlyph", L'\uE838', L'\uE838', true},
    {L"OpenFolderCommandGlyph", L'\uF2CE', L'\uE8B7', true},
    {L"OpenURLCommandGlyph", L'\uE774', L'\uE774', true},
    {L"MediaItemErrorBadgeGlyph", L'\uEA39', L'\uEA39', true},
    {L"CancelGlyph", L'\uE711', L'\uE711', true},
    {L"PlayCommandGlyph", L'\uE768', L'\uE768', true},
    {L"RemoveCommandGlyph", L'\uE894', L'\uE894', true},
    {L"MoveUpCommandGlyph", L'\uE74A', L'\uE74A', true},
    {L"MoveDownCommandGlyph", L'\uE74B', L'\uE74B', true},
    {L"ShowFilePropertiesCommandGlyph", L'\uE946', L'\uE946', true},
    {L"CheckMarkGlyph", L'\uE73E', L'\uE73E', true},
    {L"MTCShuffleOffCommandGlyph", L'\uE30D', L'\uE8B1', true},
    {L"MTCShuffleOnCommandGlyph", L'\uE8B1', L'\uE8B1', true},
    {L"MTCRepeatOffGlyph", L'\uF5E7', L'\uE8EE', true},
    {L"MTCRepeatOneGlyph", L'\uE8ED', L'\uE8ED', true},
    {L"MTCRepeatAllGlyph", L'\uE8EE', L'\uE8EE', true},
    {L"MTCEnterMiniPlayerGlyph", L'\uEE49', L'\uEE49', true},
    {L"MTCExitMiniPlayerGlyph", L'\uEE47', L'\uEE47', true},
    {L"MTCLanguagesAndSubsGlyph", L'\uED1E', L'\uED1E', true},
    {L"MTCSkipBackwardGlyph", L'\uED3C', L'\uED3C', true},
    {L"MTCSkipForwardGlyph", L'\uED3D', L'\uED3D', true},
    {L"MTCPlaybackRateGlyph", L'\uEC4A', L'\uEC4A', true},
    {L"MTCCastToGlyph", L'\uEC15', L'\uEC15', true},
    {L"MTCZoomToFillGlyph", L'\uE799', L'\uE799', true},
    {L"MTCViewFileInfoGlyph", L'\uE946', L'\uE946', true},
    {L"MTCEqualizerGlyph", L'\uE9E9', L'\uE9E9', true},
    {L"MTCPlayGlyph", L'\uF5B0', L'\uE768', true},
    {L"MTCPauseGlyph", L'\uE62E', L'\uE769', true},
    {L"MTCPreviousTrackGlyph", L'\uE622', L'\uE892', true},
    {L"MTCNextTrackGlyph", L'\uE623', L'\uE893', true},
    {L"MTCEnterFullScreenGlyph", L'\uE740', L'\uE740', true},
    {L"MTCExitFullScreenGlyph", L'\uE73F', L'\uE73F', true},
    {L"MTCOverFlowButtonGlyph", L'\uE712', L'\uE712', true},
    {L"MTCVolumeGlyph", L'\uE767', L'\uE767', true},
    {L"MTCVolume0Glyph", L'\uE992', L'\uE992', true},
    {L"MTCVolume1Glyph", L'\uE993', L'\uE993', true},
    {L"MTCVolume2Glyph", L'\uE994', L'\uE994', true},
    {L"MTCVolume3Glyph", L'\uE995', L'\uE995', true},
    {L"MTCMuteGlyph", L'\uE74F', L'\uE74F', true},
    {L"PlayQueueNowPlayingItemGlyph", L'\uEB1C', L'\uE768', true},
    {L"PlayQueueNowPlayingMusicItemGlyph", L'\uE93D', L'\uE8D6', true},
    {L"PlayQueueNowPlayingVideoItemGlyph", L'\uE714', L'\uE714', true},
    {L"PlayQueueSaveAsPlaylistGlyph", L'\uE792', L'\uE792', true},
    {L"PlayQueueAddItemsGlyph", L'\uE710', L'\uE710', true},
    {L"PlayQueueClearGlyph", L'\uE74D', L'\uE74D', true},
    {L"BackGlyph", L'\uE72B', L'\uE72B', true},
    {L"AddToNowPlaying", L'\uF5EB', L'\uE710', true},
    {L"MusicAlbum", L'\uE93C', L'\uE93C', true},
    {L"MusicArtist", L'\uE77B', L'\uE77B', true},
    {L"GenericFileGlyph", L'\uE7C3', L'\uE7C3', true},
    {L"OpenNewWindowGlyph", L'\uE8A7', L'\uE8A7', true},
    {L"DiscMusic", L'\uF414', L'\uE93C', true},
    {L"RenameGlyph", L'\uE8AC', L'\uE8AC', true},
    {L"ClearSelectionGlyph", L'\uE8E6', L'\uE8E6', true},
    {L"SelectAllGlyph", L'\uE8B3', L'\uE8B3', true},
    {L"EditInfoGlyph", L'\uE70F', L'\uE70F', true},
    {L"SingleSelectGlyph", L'\uEA20', L'\uE73A', true},
    {L"GridViewGlyph", L'\uF0E2', L'\uF0E2', true},
    {L"ListViewGlyph", L'\uEA37', L'\uEA37', true},
    {L"NowPlayingVideoGlyph", L'\uE714', L'\uE714', true},
    {L"VideoSettingsGlyph", L'\uE714', L'\uE714', true},
    {L"VideoEnhancerGlyph", L'\uE794', L'\uE794', true},
    {L"RotateVideoGlyph", L'\uE7AD', L'\uE7AD', true},
    {L"MediaGlyph", L'\uEA69', L'\uEA69', true},
    {L"ExitNowPlaying", L'\uE70D', L'\uE70D', true},
    {L"ClearGlyph", L'\uE894', L'\uE894', true},
    {L"ColorGlyph", L'\uE790', L'\uE790', true},
    {L"BrushGlyph", L'\uE795', L'\uE790', true},
    {L"FolderGlyph", L'\uE8B7', L'\uE8B7', true},
    {L"AddFolderGlyph", L'\uE8F4', L'\uE8F4', true},
    {L"ChevronDown", L'\uE70D', L'\uE70D', true},
    {L"ChevronRight", L'\uE974', L'\uE974', false},
    {L"LiveStreamGlyph", L'\uE93E', L'\uE93E', true},
    {L"MoreButtonGlyph", L'\uE712', L'\uE712', true},
    {L"SettingsGlyph", L'\uE713', L'\uE713', true},
    {L"QuickSearchTrackGlyph", L'\uE940', L'\uE8D6', true},
    {L"QuickSearchAlbumGlyph", L'\uE93C', L'\uE93C', true},
    {L"QuickSearchArtistGlyph", L'\uE77B', L'\uE77B', true},
    {L"QuickSearchVideoGlyph", L'\uE8B2', L'\uE8B2', true},
    {L"QuickSearchPlaylistGlyph", L'\uED3B', L'\uE93C', true},
    {L"ClipChampGlyph", L'\uF437', L'\uE714', true},
    {L"RepairGlyph", L'\uE90F', L'\uE90F', true},
}};
constexpr ReferenceIconBinding const *referenceIconBinding(std::wstring_view key) noexcept {
    for (auto const &entry : referenceIconBindings)
        if (entry.key == key) return &entry;
    return nullptr;
}
enum class ReferenceIcon {
    home, music, video, queue, playlists, settings, back, search,
    openFiles, openFolder, openUrl, volume, mute, more, fullscreen,
    exitFullscreen, mini, exitMini, play, pause, previous, next
};
constexpr std::wstring_view referenceIconKey(ReferenceIcon icon) noexcept {
    switch (icon) {
    case ReferenceIcon::home: return L"HomeGlyph";
    case ReferenceIcon::music: return L"MusicLibraryCommandGlyph";
    case ReferenceIcon::video: return L"VideoLibraryCommandGlyph";
    case ReferenceIcon::queue: return L"PlayQueueCommandGlyph";
    case ReferenceIcon::playlists: return L"PlaylistsCommandGlyph";
    case ReferenceIcon::settings: return L"SettingsGlyph";
    case ReferenceIcon::back: return L"BackGlyph";
    case ReferenceIcon::search: return {}; // AppChrome uses framework QueryIcon=Find.
    case ReferenceIcon::openFiles: return L"OpenFilesCommandGlyph";
    case ReferenceIcon::openFolder: return L"OpenFolderCommandGlyph";
    case ReferenceIcon::openUrl: return L"OpenURLCommandGlyph";
    case ReferenceIcon::volume: return L"MTCVolumeGlyph";
    case ReferenceIcon::mute: return L"MTCMuteGlyph";
    case ReferenceIcon::more: return L"MTCOverFlowButtonGlyph";
    case ReferenceIcon::fullscreen: return L"MTCEnterFullScreenGlyph";
    case ReferenceIcon::exitFullscreen: return L"MTCExitFullScreenGlyph";
    case ReferenceIcon::mini: return L"MTCEnterMiniPlayerGlyph";
    case ReferenceIcon::exitMini: return L"MTCExitMiniPlayerGlyph";
    case ReferenceIcon::play: return L"MTCPlayGlyph";
    case ReferenceIcon::pause: return L"MTCPauseGlyph";
    case ReferenceIcon::previous: return L"MTCPreviousTrackGlyph";
    case ReferenceIcon::next: return L"MTCNextTrackGlyph";
    }
    return {};
}

// UI-thread configuration once per Ui, after WinUI initialization. Availability
// means file/configuration succeeded, not that a live renderer loaded the font.
class ReferenceIcons {
    using Family = winrt::Microsoft::UI::Xaml::Media::FontFamily;
    Family reference_{nullptr}, fallback_{nullptr};
  public:
    static constexpr wchar_t familyName[] = L"Media Player Fluent Icons";
    static constexpr wchar_t relativeFontPath[] = L"reference-assets/MediaPlayerIcons.ttf";
    static constexpr wchar_t fontSource[] =
        L"ms-appx:///reference-assets/MediaPlayerIcons.ttf#Media Player Fluent Icons, Segoe Fluent Icons, Segoe MDL2 Assets";
    bool configure(std::filesystem::path const &executableDirectory) {
        reference_ = nullptr;
        fallback_ = Family(systemIconFonts);
        std::error_code error;
        if (std::filesystem::is_regular_file(executableDirectory / relativeFontPath, error) && !error) {
            try { reference_ = Family(fontSource); } catch (...) { reference_ = nullptr; }
        }
        return bool(reference_);
    }
    bool privateFontConfigured() const noexcept { return bool(reference_); }
    bool usesPrivateFont(std::wstring_view key) const noexcept {
        auto binding = referenceIconBinding(key);
        return reference_ && binding && binding->privateFontCovered;
    }
    winrt::Microsoft::UI::Xaml::Controls::FontIcon make(std::wstring_view key, double size = 20) const {
        winrt::Microsoft::UI::Xaml::Controls::FontIcon result;
        auto binding = referenceIconBinding(key);
        const bool custom = usesPrivateFont(key);
        result.FontFamily(custom ? reference_ : fallback_ ? fallback_ : Family(systemIconFonts));
        if (binding) {
            const wchar_t code = custom ? binding->glyph : binding->fallback;
            result.Glyph(winrt::hstring(std::wstring_view(&code, 1)));
        } // Unknown semantic keys deliberately produce no invented glyph.
        result.FontSize(std::isfinite(size) && size > 0 ? size : 20);
        return result;
    }
    winrt::Microsoft::UI::Xaml::Controls::FontIcon make(ReferenceIcon icon, double size = 20) const {
        if (icon != ReferenceIcon::search) return make(referenceIconKey(icon), size);
        // Search has no app-declared named glyph among the93. This independent
        // Segoe Fluent search alias does not pretend to be a recovered app key.
        winrt::Microsoft::UI::Xaml::Controls::FontIcon result;
        result.FontFamily(fallback_ ? fallback_ : Family(systemIconFonts));
        result.Glyph(L"\uE721");
        result.FontSize(std::isfinite(size) && size > 0 ? size : 20);
        return result;
    }
};
} // namespace media::ui

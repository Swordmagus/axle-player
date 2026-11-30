// Native WinUI integration target for the existing Media Player project.
// Optional hash-pinned local reference artwork/font are staged separately; no private bytes embedded.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <appmodel.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.UI.h>
#include <winrt/Microsoft.UI.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.XamlTypeInfo.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Provider.h>
#include <winrt/Windows.UI.Xaml.Interop.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.FileProperties.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include "../src/playback_controller.h"
#include "../probes/smoke_receipt.h"
#ifdef MEDIA_TEST_TITLE_MENUS
#include "../src/mpc_picture_clock.h"
#endif
#include "../src/media_probe.h"
#include "../src/disc_folder.h"
#include "navigation_picker.h"
#include "navigation_menu_read.h"
#include "../src/transport_commands.h"
#include "../src/playback_time.h"
#include "../src/control_acknowledgement.h"
#include "../src/pending_seek_acknowledgement.h"
#include "../src/library.h"
#include "../src/playlist_creation.h"
#include "reference_playlist_creation.h"
#include "../src/ab_repeat.h"
#include "../src/ab_restart.h"
#include "welcome_page.h"
#include "reference_icons.h"
#include "reference_transport_style.h"
#include "reference_titlebar.h"
#include "reference_settings_entry.h"
#include "open_media_menu_item.h"
#include "reference_empty_media.h"
#include "reference_accent.h"
#include "transport_visibility_animation.h"
#include <winrt/Windows.UI.ViewManagement.h>
#ifdef MEDIA_RESOURCE_HANDLE_TRACE
#include "../probes/resource_handle_trace.h"
#endif
#include "url_dialog.h"
#include "media_details.h"
#include "presentation_policy.h"
#include "video_geometry.h"
#include "video_surface_window.h"
#include "fullscreen_overlay.h"
#include "composed_video.h"
#include "desktop_playback_surface.h"
#include "utility_command_slot.h"
#include "library_preview_input.h"
#include "playback_window_input.h"
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Windows.Storage.Streams.h>
#include "volume_flyout.h"
#include "synchronization_dialog.h"
#include "equalizer_dialog.h"
#include "equalizer_window.h"
#include "resource_replay.h"
#include "resource_checkpoint_io.h"
#include <fstream>
#include <iomanip>
#include <sstream>
#include <span>
#include <thread>
#include <atomic>
#include <cmath>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <deque>
#include <future>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <random>

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace controls = winrt::Microsoft::UI::Xaml::Controls;
namespace mediaui = winrt::Microsoft::UI::Xaml::Media;
namespace shapes = winrt::Microsoft::UI::Xaml::Shapes;
namespace fs = std::filesystem;
using CommandId = media::commands::Id;
#include "../src/player_window_messages.h"

using winrt::hstring;
using winrt::Windows::Foundation::IInspectable;

namespace {
constexpr UINT_PTR playbackTimer = 0x4D50;
using media::windowMessages::requestPoll;
constexpr UINT_PTR scrubTimer = 0x4d55;
const UINT compositionChanged = RegisterWindowMessageW(L"MediaPlayer.CompositionChanged.v1");
std::wstring startupStage = L"process-entry";
bool startupFailed = false;
const GUID iidWindowNative{0xeecdbf0e, 0xbae9, 0x4cb6, {0xa6, 0x8e, 0x95, 0x98, 0xe1, 0xcb, 0x57, 0xbb}};
struct WindowNative : ::IUnknown {
    virtual HRESULT STDMETHODCALLTYPE get_WindowHandle(HWND *) = 0;
};
fs::path executableDirectory() {
    std::wstring file(32768,0);
    const auto length=GetModuleFileNameW(nullptr,file.data(),DWORD(file.size()));
    if(!length||length>=file.size()) winrt::throw_last_error();
    file.resize(length); return fs::path(file).parent_path();
}
fs::path findRoot() {
    const auto executable=executableDirectory();
    for (auto path=executable; !path.empty(); path=path.parent_path()) {
        // A packaged binary tree can be nested inside the development checkout.
        // Resolve its private runtimes before considering an enclosing checkout.
        if (fs::is_directory(path / L"runtimes") &&
            (fs::is_directory(path / L"native") ||
             (fs::is_regular_file(path / L"runtimes/vlc-x64/libvlc.dll") &&
              fs::is_regular_file(path / L"runtimes/mpc-hc-x64/mpc-hc64.exe"))))
            return path;
        if (path==path.parent_path()) break;
    }
    return executable;
}
void startupLog(std::wstring const &message) noexcept {
    try {
        auto directory = findRoot() / L"artifacts" / L"native-winui";
        std::error_code ec;
        fs::create_directories(directory, ec);
        std::ofstream log(directory / L"startup.log", std::ios::app);
        log << GetCurrentProcessId() << '\t' << GetTickCount64() << '\t' << media::utf8(message) << '\n';
    } catch (...) {
    }
}
void stage(std::wstring const &value) {
    startupStage = value;
    startupLog(value);
}
std::wstring nameOf(std::wstring const &path) {
    return path.find(L"://") != path.npos ? path : fs::path(path).filename().wstring();
}
std::wstring mediaCaption(std::wstring const &path) {
    if (path.find(L"://") != path.npos) return path;
    const auto filename = fs::path(path).filename();
    return media::mediaFile(filename) ? filename.stem().wstring() : filename.wstring();
}
std::wstring clockText(double seconds) {
    return media::presentation::clockText(seconds);
}
mediaui::SolidColorBrush brush(BYTE r, BYTE g, BYTE b, BYTE a = 255) {
    return mediaui::SolidColorBrush(winrt::Windows::UI::Color{a, r, g, b});
}
controls::TextBlock text(std::wstring const &value, double size = 14) {
    controls::TextBlock t;
    t.Text(value);
    t.FontSize(size);
    t.TextWrapping(xaml::TextWrapping::Wrap);
    return t;
}
controls::Button button(std::wstring const &label) {
    controls::Button b;
    b.Content(winrt::box_value(hstring(label)));
    b.MinHeight(36);
    b.MinWidth(0);
    xaml::Automation::AutomationProperties::SetName(b, label);
    controls::ToolTipService::SetToolTip(b, winrt::box_value(hstring(label)));
    return b;
}
controls::FontIcon glyph(wchar_t const *value, double size = 20) {
    controls::FontIcon f;
    f.FontFamily(mediaui::FontFamily(media::ui::systemIconFonts));
    f.Glyph(value);
    f.FontSize(size);
    return f;
}
std::vector<std::wstring> pickFiles(HWND owner, bool folder = false, bool subtitles = false) {
    std::vector<std::wstring> paths;
    winrt::com_ptr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(dialog.put()))))
        return paths;
    FILEOPENDIALOGOPTIONS flags{};
    if (FAILED(dialog->GetOptions(&flags)))
        return paths;
    if (FAILED(dialog->SetOptions(flags | FOS_FORCEFILESYSTEM |
                                  (folder ? FOS_PICKFOLDERS : FOS_ALLOWMULTISELECT))))
        return paths;
    COMDLG_FILTERSPEC mediaFilters[] = {
        {L"Media and playlists",
         L"*.mp4;*.mkv;*.avi;*.mov;*.webm;*.m2ts;*.mp3;*.flac;*.wav;*.m4a;*.aac;*.ogg;*.opus;*.m3u;*.m3u8"},
        {L"All files", L"*.*"}};
    COMDLG_FILTERSPEC subFilters[] = {{L"Subtitles", L"*.srt;*.ass;*.ssa;*.sub;*.vtt"},
                                      {L"All files", L"*.*"}};
    if (!folder)
        dialog->SetFileTypes(2, subtitles ? subFilters : mediaFilters);
    if (folder)
        dialog->SetTitle(L"Add a media folder");
    if (FAILED(dialog->Show(owner)))
        return paths;
    winrt::com_ptr<IShellItemArray> items;
    if (FAILED(dialog->GetResults(items.put())))
        return paths;
    DWORD count{};
    items->GetCount(&count);
    for (DWORD i = 0; i < count; ++i) {
        winrt::com_ptr<IShellItem> item;
        PWSTR path{};
        if (SUCCEEDED(items->GetItemAt(i, item.put())) &&
            SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            paths.emplace_back(path);
            CoTaskMemFree(path);
        }
    }
    return paths;
}
std::wstring saveSnapshotPath(HWND owner) {
    wchar_t path[32768] = L"Snapshot.png";
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFile = path;
    dialog.nMaxFile = 32768;
    dialog.lpstrFilter = L"PNG image (*.png)\0*.png\0\0";
    dialog.lpstrDefExt = L"png";
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetSaveFileNameW(&dialog) ? path : L"";
}
std::vector<wchar_t> toolEnvironment(fs::path const &roaming, fs::path const &local) {
    std::vector<std::wstring> variables;
    auto raw = GetEnvironmentStringsW();
    if (!raw)
        winrt::throw_last_error();
    for (auto p = raw; *p; p += wcslen(p) + 1) {
        std::wstring value = p;
        auto lower = media::lower(value);
        if (lower.rfind(L"appdata=", 0) != 0 && lower.rfind(L"localappdata=", 0) != 0)
            variables.push_back(std::move(value));
    }
    FreeEnvironmentStringsW(raw);
    variables.push_back(L"APPDATA=" + roaming.wstring());
    variables.push_back(L"LOCALAPPDATA=" + local.wstring());
    std::sort(variables.begin(), variables.end(), [](auto const &a, auto const &b) {
        return CompareStringOrdinal(a.c_str(), int(a.size()), b.c_str(), int(b.size()), TRUE) ==
               CSTR_LESS_THAN;
    });
    std::vector<wchar_t> block;
    for (auto const &value : variables) {
        block.insert(block.end(), value.begin(), value.end());
        block.push_back(0);
    }
    block.push_back(0);
    return block;
}
struct Options {
    std::wstring initial, backend, profile = L"userdata-winui-prototype";
    fs::path diagnostics, smokeReport, framingDiagnostics;
    bool smoke = false, playbackSmoke = false, featureSmoke = false, chromeSmoke = false, frameClockSmoke = false;
    bool equalizerSmoke{}, queueSmoke{}, variableFrameClockFixture{};
    bool experimentalFullscreenOverlay{};
    bool experimentalFullscreenAlpha{};
    bool isolatedVlc{};
    bool resourceReplay{};
    bool resourceReplayRequested{};
    media::resource_replay::Config resourceConfig;
    fs::path resourcePhaseFile;
    bool resourceArgumentsInvalid{};
};
Options options;
bool visibleUiSmoke=false;
class Ui : public std::enable_shared_from_this<Ui> {
  public:
    explicit Ui(fs::path p) : rootPath(std::move(p)), store(rootPath / options.profile), player(rootPath, options.isolatedVlc ? executableDirectory() / L"MediaPlayer.VlcWorker.exe" : fs::path{}) {
        player.volume(store.volume);
        std::ifstream theme(store.root / L"userdata" / L"theme.txt");
        theme >> themeChoice;
        std::ifstream accent(store.root / L"userdata" / L"accent.txt");
        int accentValue{};
        accent >> accentValue;
        useSystemAccent = accentValue == 1;
        if (themeChoice < 0 || themeChoice > 2)
            themeChoice = 2;
    }
    ~Ui() {
        // Final release cannot service backend retirement or reentrant window
        // messages. Ordinary close keeps its callbacks until retirement ends.
        detachWindowCallbacks();
        try {
            shutdown();
        } catch (...) {
            OutputDebugStringW(L"Media Player window cleanup did not complete.\n");
        }
    }
    fs::path rootPath;
    media::Store store;
    media::PlaybackController player;
    media::Snapshot state;
    media::PendingValueAck<bool> pendingMuteIntent;
    media::PendingValueAck<int> pendingVolumeIntent;
    media::PendingSeekAck& pendingSeekIntent{player.seekAcknowledgement()};
    bool timelinePressed{}, timelineDirty{};
    std::optional<double> timelineTarget;
    std::uint64_t timelineGeneration{}, lastPreviewAt{};
    std::weak_ptr<Ui> windowCallbackOwner;
    xaml::Window window{nullptr};
    xaml::UIElement dragRegion{nullptr};
    controls::Grid root{nullptr}, body{nullptr}, nowHost{nullptr};
    mediaui::Brush playbackMatte{nullptr};
    xaml::FrameworkElement videoAnchor{nullptr};
    winrt::event_token pendingVideoArrange{};
    controls::Grid footer{nullptr}, progressSurface{nullptr}, titlebarSurface{nullptr}, titlebarHost{nullptr};
    controls::Border headerBackdrop{nullptr};
    mediaui::RectangleGeometry libraryBackdropClip{nullptr};
    mediaui::CompositionTarget::Rendering_revoker libraryPaneRendering;
    mediaui::SolidColorBrush bodyLayerBrush{nullptr};
    controls::TextBlock titleCaption{nullptr};
    controls::StackPanel titleIdentity{nullptr};
    double lastTitleIdentityWidth{};
    controls::Border titleIconBorder{nullptr};
    mediaui::Imaging::BitmapImage titleIconBitmap{nullptr};
    controls::ColumnDefinition transportLeft{nullptr}, transportRight{nullptr};
    controls::StackPanel rightControls{nullptr}, centerControls{nullptr};
    controls::Grid transportBar{nullptr};
    media::presentation::transport_visuals::UtilityCommandSlot languageSlot, volumeSlot, fullscreenSlot, miniSlot;
    int themeChoice{2};
    bool useSystemAccent{};
    std::unique_ptr<media::ui::reference_transport::Brushes> transportBrushes;
    winrt::Windows::UI::ViewManagement::AccessibilitySettings accessibilitySettings;
    int transportPaletteKey{-1}, captionPaletteKey{-1};
    std::optional<COLORREF> libraryEraseColor;
    bool initialHomeFocusPending{}, initialHomeFocusQueued{};
    std::vector<controls::Border> themeCards;
    std::array<controls::RadioButton, 3> themeOptions{nullptr, nullptr, nullptr};
    struct SettingsRow {
        controls::Grid header{nullptr};
        controls::Primitives::ToggleButton toggle{nullptr};
        controls::Border content{nullptr};
        xaml::FrameworkElement trailing{nullptr};
    };
    std::vector<SettingsRow> settingsRows;
    std::vector<controls::Border> settingsSeparators;
    std::unordered_map<std::wstring, bool> settingsExpanded;
    controls::NavigationView nav{nullptr};
    controls::AutoSuggestBox search{nullptr};
    controls::ListViewBase list{nullptr};
    controls::Image nowArtwork{nullptr};
    controls::Grid artworkHost{nullptr};
    std::unique_ptr<media::presentation::ComposedVideo> composed;
    media::presentation::DesktopPlaybackSurface desktopPlayback;
    std::optional<std::uint64_t> desktopPlaybackAttempt;
    bool pictureInXaml{};
    bool solidPlaybackBackdrop{};
    controls::TextBlock heading{nullptr}, notice{nullptr}, nowTitle{nullptr}, elapsed{nullptr},
        remaining{nullptr};
    controls::Slider seekBar{nullptr}, volumeBar{nullptr};
    std::shared_ptr<media::ui::VolumeFlyout> volumeComponent;
    controls::Button playButton{nullptr}, muteButton{nullptr}, nowButton{nullptr};
    controls::Button shuffleButton{nullptr}, repeatButton{nullptr};
    controls::Button previousButton{nullptr}, skipBackButton{nullptr}, skipForwardButton{nullptr};
    controls::Button nextButton{nullptr}, fullscreenButton{nullptr};
    controls::Button backButton{nullptr}, miniButton{nullptr};
    controls::FontIcon playSymbol{nullptr};
    controls::Button moreButton{nullptr}, languageButton{nullptr};
    controls::MenuFlyout languageMenu{nullptr};
    controls::FontIcon pauseSymbol{nullptr};
    media::ui::ReferenceIcons referenceIcons;
    media::ui::OpenMediaMenuItems openMenuRows;
    struct AccentControl { controls::Control control{nullptr}; bool split{}; };
    std::vector<AccentControl> accentControls;
    media::ui::reference_accent::LiveAccent liveAccent;
    std::unique_ptr<media::ui::reference_accent::Palette> accentPalette;
    std::array<mediaui::Imaging::SvgImageSource,3> emptyArt{nullptr,nullptr,nullptr};
    std::optional<media::ui::reference_empty_media::Parts> emptyMedia;
    bool libraryDataReady{true};
    std::wstring previousBrowsePage=L"home";
    bool transportFullIcon{},transportMiniIcon{};
    controls::FontIcon muteGlyph{nullptr};
    HWND hwnd{}, video{};
    media::presentation::LibraryPreviewInput previewInput;
    unsigned systemMoveStarts{},systemMoveEnds{};
    bool closing{}, closePending{}, updating{}, videoPage{}, full{}, scanBusy{}, scanAgain{},
        applyingPresentation{};
    std::optional<media::presentation::Layout> appliedResizeLayout;
    bool playbackPollPosted{};
    int modalDepth{};
    template<typename Action>
    auto withModalPicker(Action action) {
        ++modalDepth;
        struct Leave { int& depth; ~Leave(){--depth;} } leave{modalDepth};
        return action();
    }
    media::AbRepeat abRepeat;
    media::AbRestart abRestart;
    media::presentation::TransportVisibilityPolicy transportVisibility;
    media::presentation::TransportVisibilityAnimator transportAnimation;
    bool transportPointer{}, transportCaptured{}, lastPointerValid{};
    POINT lastPointer{};
    bool transportTestOverride{};
    std::uint64_t nextOverlayId{};
    std::unordered_set<std::uint64_t> transportOverlays;
#ifdef MEDIA_RESOURCE_HANDLE_TRACE
    std::unique_ptr<media::handle_trace::Session> resourceHandleTrace;
#endif
    controls::Grid homeWelcome{nullptr};
    mediaui::Imaging::BitmapImage welcomeArtwork{nullptr};
    controls::StackPanel libraryCommands{nullptr};
    controls::Grid libraryPanel{nullptr}, libraryHeader{nullptr};
    controls::TextBlock librarySection{nullptr};
    struct EqualizerSession {
        std::uint64_t generation{};
        media::EqualizerSettings confirmed{};
        bool pending{};
    };
    std::optional<EqualizerSession> equalizerSession;
    RECT videoBounds{};
    xaml::FrameworkElement lastPlacedAnchor{nullptr};
    std::uint64_t lastPlacedGeneration{};
    bool editingWindowGeometry{};
    bool sizingWindowGeometry{};
    UINT systemGeometryCommand{};
    RECT restoredBounds{};
    bool compact{}, restoreMaximized{};
    bool switchingPresenter{};
    winrt::Windows::Foundation::IAsyncAction pendingFullscreenChange{nullptr};
    std::uint64_t fullscreenIntent{};
    SIZE floatingPlaybackClient{};
    std::optional<SIZE> presenterPlaybackClient;
    struct FloatingFrame {
        winrt::Microsoft::UI::Windowing::OverlappedPresenter presenter{nullptr};
        bool border{};
        bool title{};
        bool resizable{};
        bool frameChanged{};
        void restore() const {
            if (!frameChanged) return;
            if (presenter.HasBorder()!=border || presenter.HasTitleBar()!=title)
                presenter.SetBorderAndTitleBar(border,title);
            if (presenter.IsResizable()!=resizable) presenter.IsResizable(resizable);
        }
    };
    std::optional<FloatingFrame> fullscreenReturnFrame;
    bool positionedVideo = false;
    media::presentation::FullscreenOverlay fullscreenOverlay;
    std::optional<std::uint64_t> frameClockGeneration;
    ULONGLONG frameObservationUntil{};
    bool fullscreenOverlayFailed{};
    bool desktopTimelineVisible{}, timelinePointerOver{};
    unsigned framingRecordCount{};
    std::string lastFramingRecord;
    unsigned layoutEventCount{};
    xaml::XamlRoot watchedRoot{nullptr};
    winrt::event_token xamlRootChanged{};
    struct SmokeCheck {
        std::string name, detail;
        bool pass;
    };
    std::vector<SmokeCheck> smokeChecks;
    std::optional<bool> smokeFirstAdoptedPictureFit;
    winrt::weak_ref<controls::Grid> smokeEqualizerSurface;
    int smokePhase{};
    ULONGLONG smokeStarted{}, smokePhaseAt{};
    double smokePausedAt{};
    bool smokeVolumeMuteIntent{};
    bool smokeAckPolling{};
    bool smokeSeekPolicy{};
    uint64_t smokeGeneration{};
    std::unique_ptr<media::resource_replay::Replay> resourceRun;
    bool resourceIoFailed{};
    char const* resourceIoFailureStage{"none"};
    DWORD resourceIoWin32Error{};
    DWORD resourceIoCleanupError{};
    int resourceIoErrno{};
    unsigned resourceRecords{};
    ULONGLONG resourceStarted{};
    struct ThumbnailRequest {
        std::wstring path;
        winrt::weak_ref<controls::Image> image;
        unsigned pixels{160};
        IInspectable targetToken{nullptr};
    };
    std::deque<ThumbnailRequest> thumbnailRequests;
    unsigned activeThumbnails{};
    struct CachedThumbnail {
        mediaui::Imaging::BitmapImage bitmap{nullptr};
        unsigned pixels{};
    };
    std::unordered_map<std::wstring, CachedThumbnail> thumbnailImages;
    std::deque<std::wstring> thumbnailOrder;
    bool shuffle{};
    int repeatMode{};
    size_t queueIndex{};
    std::mt19937 random{GetTickCount() ^ GetCurrentProcessId()};
    fs::path pendingSnapshot;
    ULONGLONG snapshotDeadline{};
    std::wstring page = L"home", query, current;
    bool currentIsVideo{}, presentedVideoSource{}, sourceInspected{}, probeInFlight{};
    std::uint64_t openedSource{};
    std::vector<std::wstring> allFiles;
    std::optional<media::ui::reference_playlist_creation::Parts> playlistForm;
    controls::Button playlistAdd{nullptr};
    std::optional<media::playlist_creation::LoadResult> selectedPlaylist;
    uint64_t playlistPageGeneration{};
    bool playlistWritePending{};
    bool focusCreatedPlaylist{};
    unsigned scanGeneration{};
    std::shared_ptr<std::atomic_bool> libraryScanCancel, folderOpenCancel;
    ULONGLONG lastSeek{}, lastDiagnostic{};
    media::Status lastStatus = media::Status::stopped;
    xaml::RoutedEventHandler action(std::function<void(Ui &)> fn) {
        auto weak = weak_from_this();
        return [weak, fn = std::move(fn)](auto const &, auto const &) {
            if (auto self = weak.lock(); self && !self->closePending && !self->closing) {
                try {
                    fn(*self);
                    self->postPlaybackPoll();
                } catch (winrt::hresult_error const &e) {
                    self->notify(L"The action could not be completed (" +
                                 std::to_wstring(unsigned(e.code())) + L").");
                } catch (std::exception const &) {
                    self->notify(L"The action could not be completed.");
                }
            }
        };
    }
    void notify(std::wstring const &value) {
        if (notice)
            notice.Text(value);
    }
    static LRESULT CALLBACK videoSurfaceEvents(HWND site,UINT msg,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR data) {
        if (msg!=WM_NCDESTROY) return DefSubclassProc(site,msg,w,l);
        auto self=reinterpret_cast<const std::weak_ptr<Ui>*>(data)->lock();
        RemoveWindowSubclass(site,videoSurfaceEvents,id);
        if (self && self->video==site) self->video=nullptr;
        return DefSubclassProc(site,msg,w,l);
    }
    void initialize() {
        stage(L"window-construction");
        window = xaml::Window();
        window.Title(L"Media Player");
        auto unknown = reinterpret_cast<::IUnknown *>(winrt::get_abi(window));
        winrt::com_ptr<WindowNative> native;
        winrt::check_hresult(unknown->QueryInterface(iidWindowNative, native.put_void()));
        winrt::check_hresult(native->get_WindowHandle(&hwnd));
        windowCallbackOwner=weak_from_this();
        const auto callbackData=reinterpret_cast<DWORD_PTR>(&windowCallbackOwner);
        winrt::check_bool(SetWindowSubclass(hwnd, subclass, 1, callbackData));
        WNDCLASSW cls{};
        cls.lpfnWndProc = media::presentation::videoSurfaceWindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = L"MediaPlayer.WinUI.VideoSurface";
        RegisterClassW(&cls);
        video = CreateWindowExW(0, cls.lpszClassName, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0,
                                1, 1, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!video)
            winrt::throw_last_error();
        winrt::check_bool(SetWindowSubclass(video,videoSurfaceEvents,1,callbackData));
        winrt::check_bool(previewInput.create(hwnd));
        build();
        stage(L"attach-window-content");
        window.ExtendsContentIntoTitleBar(true);
        // Give the adaptive NavigationView the accepted window width when
        // it first loads and chooses its display mode.
        const double initialScale = GetDpiForWindow(hwnd) / 96.;
        int initialWidth = int(std::round(1400 * initialScale));
        int initialHeight = int(std::round(900 * initialScale));
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
            initialWidth = std::min(initialWidth, int(monitor.rcWork.right - monitor.rcWork.left));
            initialHeight = std::min(initialHeight, int(monitor.rcWork.bottom - monitor.rcWork.top));
        }
        window.AppWindow().Resize({initialWidth, initialHeight});
        window.Content(root);
        window.SetTitleBar(dragRegion);
        window.SystemBackdrop(mediaui::MicaBackdrop());
        auto weak = weak_from_this();
        window.Closed([weak](auto const &, auto const &) {
            if (auto self = weak.lock())
                self->shutdown();
        });
        window.AppWindow().Closing([weak](auto const &, auto const &args) {
            if (auto self = weak.lock()) {
                if (self->closing)
                    return;
                self->endTimeline(false);
                self->player.requestShutdown();
                if (self->player.backend()) {
                    args.Cancel(true);
                    self->closePending = true;
                    self->fullscreenOverlay.hide();
                    self->root.IsHitTestVisible(false);
                    self->nav.IsEnabled(false);
                    self->seekBar.IsEnabled(false);
                    self->volumeBar.IsEnabled(false);
                    self->notify(L"Finishing playback…");
                    SetTimer(self->hwnd, playbackTimer, 250, nullptr);
                } else
                    self->shutdown();
            }
        });
        root.SizeChanged([weak](auto const &, auto const &) {
            if (auto self = weak.lock()) {
                if (options.smoke && ++self->layoutEventCount < 64)
                    startupLog(L"diag root-SizeChanged closing=" + std::to_wstring(self->closing) + L" w=" +
                               std::to_wstring(self->root.ActualWidth()) + L" h=" +
                               std::to_wstring(self->root.ActualHeight()));
                self->applyPresentation(true);
                self->positionVideo(true);
            }
        });
        root.Loaded([weak](auto const &, auto const &) {
            if (auto self = weak.lock(); self && !self->watchedRoot && self->root.XamlRoot()) {
                self->updateTitleInsets();
                self->watchedRoot = self->root.XamlRoot();
                self->xamlRootChanged = self->watchedRoot.Changed([weak](auto const &, auto const &) {
                    if (auto target = weak.lock()) {
                        target->updateTitleInsets();
                        target->fitTitleMenus(target->titlebarSurface.ActualWidth());
                        target->positionVideo();
                    }
                });
            }
        });
        initialHomeFocusPending = options.initial.empty() && !options.smoke && !options.playbackSmoke;
        if (initialHomeFocusPending) {
            window.Activated([weak](auto const&, const xaml::WindowActivatedEventArgs& args) {
                if (args.WindowActivationState() != xaml::WindowActivationState::Deactivated)
                    if (auto ui = weak.lock()) ui->queueInitialHomeFocus();
            });
            root.PreviewKeyDown([weak](auto const&, auto const&) {
                if (auto ui = weak.lock()) ui->initialHomeFocusPending = false;
            });
            search.GotFocus([weak](auto const&, auto const&) {
                if (auto ui = weak.lock()) ui->queueInitialHomeFocus();
            });
            root.AddHandler(xaml::UIElement::PointerPressedEvent(), winrt::box_value(
                xaml::Input::PointerEventHandler([weak](auto const&, auto const&) {
                    if (auto ui = weak.lock()) ui->initialHomeFocusPending = false;
                })), true);
        }
        if (!options.backend.empty())
            store.backend = options.backend;
        showPage(L"home");
        stage(L"activate-window");
        if (options.chromeSmoke || (options.equalizerSmoke && !visibleUiSmoke)) {
            window.AppWindow().Show(false);
            if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        } else if ((!options.smoke && !options.playbackSmoke)||visibleUiSmoke)
            window.Activate();
        DragAcceptFiles(hwnd, TRUE);
        if (!options.initial.empty())
            openSelection({options.initial});
        stage(L"window-initialized");
        if (options.smoke || options.playbackSmoke) {
            // Hidden test setup must reflect the actual client, including
            // frame extents; a fake larger anchor is correctly rejected.
            RECT client{};
            winrt::check_bool(GetClientRect(hwnd, &client));
            const auto scale = root.XamlRoot() ? root.XamlRoot().RasterizationScale() : initialScale;
            const auto width = static_cast<float>(client.right / scale),
                       height = static_cast<float>(client.bottom / scale);
            root.Measure({width, height});
            root.Arrange({0, 0, width, height});
            root.UpdateLayout();
        }
        if (options.smoke) {
            root.DispatcherQueue().TryEnqueue([weak] {
                if (auto self = weak.lock()) {
                    self->layoutSmoke();
                }
            });
        }
        if (options.resourceReplay) {
#ifdef MEDIA_RESOURCE_HANDLE_TRACE
            resourceHandleTrace=std::make_unique<media::handle_trace::Session>(options.smokeReport.parent_path()/L"handle-trace");
#endif
            resourceStarted = GetTickCount64();
            resourceRun = std::make_unique<media::resource_replay::Replay>(options.resourceConfig);
            SetTimer(hwnd, playbackTimer, 250, nullptr);
            postPlaybackPoll();
        } else if (options.playbackSmoke) {
            smokeStarted = GetTickCount64();
            if (options.initial.empty())
                finishSmoke(false, "--open with a non-DRM local fixture is required");
            else
                SetTimer(hwnd, playbackTimer, 250, nullptr);
        }
    }
    void build() {
        stage(L"build-root");
        referenceIcons.configure(executableDirectory());
        root = controls::Grid();
        stage(L"palette-application");
        liveAccent.attach(xaml::Application::Current().Resources());
        stage(L"palette-root");
        liveAccent.attach(root.Resources());
        stage(L"palette-initialize");
        root.RequestedTheme(themeChoice == 0   ? xaml::ElementTheme::Dark
                            : themeChoice == 1 ? xaml::ElementTheme::Light
                                               : xaml::ElementTheme::Default);
        applyAccent();
        for (auto length :
             {xaml::GridLength{32, xaml::GridUnitType::Pixel}, xaml::GridLength{1, xaml::GridUnitType::Star},
              xaml::GridLength{116, xaml::GridUnitType::Pixel}}) {
            controls::RowDefinition r;
            r.Height(length);
            root.RowDefinitions().Append(r);
        }
        stage(L"build-title-controls");
        backButton = button(L"Back");
        backButton.IsEnabled(compact); // Home is the initial navigation selection.
        backButton.Background(nullptr);
        backButton.BorderThickness({0});
        backButton.Content(referenceIcons.make(media::ui::ReferenceIcon::back, 12));
        backButton.Click(action([](Ui &self) {
            const bool returning = self.videoPage;
            const bool keyboard = self.backButton.FocusState() == xaml::FocusState::Keyboard;
            if (self.compact) self.setCompact(false);
            const auto destination = self.page==L"now" ? self.previousBrowsePage : L"home";
            if(destination==L"settings") self.nav.SelectedItem(self.nav.SettingsItem());
            else for(auto entry:self.nav.MenuItems()) if(auto item=entry.try_as<controls::NavigationViewItem>();item && item.Tag() && winrt::unbox_value<hstring>(item.Tag())==destination) { self.nav.SelectedItem(item); break; }
            if (self.page != destination) self.showPage(destination);
            if (returning && !self.videoPage && self.player.backend() &&
                GetAncestor(GetForegroundWindow(), GA_ROOTOWNER) == self.hwnd) {
                const auto target = self.nowButton.Visibility() == xaml::Visibility::Visible ? self.nowButton : self.playButton;
                target.Focus(keyboard ? xaml::FocusState::Keyboard : xaml::FocusState::Programmatic);
            }
        }));
        titleIconBitmap = mediaui::Imaging::BitmapImage();
        media::ui::loadWelcomeArtwork(titleIconBitmap,
            executableDirectory() / media::ui::reference_titlebar::privateIconRelativePath);
        auto top = media::ui::reference_titlebar::create(backButton, titleIconBitmap, 48);
        titlebarSurface = top.view;
        titleIdentity = top.identity;
        titleCaption = top.caption;
        titleIconBorder = top.iconBorder;
        titlebarHost=controls::Grid();
        controls::Grid::SetRowSpan(titlebarHost, 2);
        titlebarHost.VerticalAlignment(xaml::VerticalAlignment::Top);
        titlebarHost.Children().Append(titlebarSurface);
        titlebarSurface.Height(48);
        titlebarSurface.VerticalAlignment(xaml::VerticalAlignment::Top);
        controls::Canvas::SetZIndex(titlebarHost, 10);
        dragRegion = top.dragRegion;
        // On the library page the native drag region starts beyond the menus.
        // A press on the title identity should still move the real window.
        top.identity.Background(brush(0,0,0,0));
        auto dragTitle=[owner=weak_from_this()](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
            auto ui=owner.lock();
            if (!ui || ui->closing || ui->full || ui->compact || ui->modalDepth || ui->titleMenuOpen() ||
                e.Pointer().PointerDeviceType()!=winrt::Microsoft::UI::Input::PointerDeviceType::Mouse ||
                !media::presentation::primaryButtonDown()) return;
            POINT p{};
            if (GetCursorPos(&p)) {
                e.Handled(true);
                ReleaseCapture();
                SendMessageW(ui->hwnd, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(p.x,p.y));
            }
        };
        top.identity.PointerPressed(dragTitle);
        buildTitleMenus();
        headerBackdrop = controls::Border();
        libraryBackdropClip=mediaui::RectangleGeometry();
        headerBackdrop.Clip(libraryBackdropClip);
        controls::Grid::SetRow(headerBackdrop, 0);
        headerBackdrop.IsHitTestVisible(false);
        root.Children().Append(headerBackdrop);
        search = controls::AutoSuggestBox();
        search.PlaceholderText(L"Search");
        auto weak = weak_from_this();
        search.TextChanged([weak](auto const &sender, auto const &) {
            if (auto self = weak.lock()) {
                self->query = std::wstring(sender.Text());
                self->filter();
            }
        });
        root.Children().Append(titlebarHost);
        root.ActualThemeChanged([weak](auto const &, auto const &) {
            if (auto self = weak.lock()) {
                self->applyAccent();
                self->surfaceColours();
                if (self->list && (self->page == L"home" || self->page == L"video"))
                    self->filter();
            }
        });
        root.PointerMoved([weak](auto const&,auto const&){if(auto ui=weak.lock())ui->transportActivity();});
        root.KeyDown([weak](auto const &, auto const &args) {
            if (auto self = weak.lock()) {
                if (self->key(unsigned(args.Key()), nullptr, args.KeyStatus().WasKeyDown)) args.Handled(true);
            }
        });
        stage(L"build-navigation");
        nav = controls::NavigationView();
        bodyLayerBrush = brush(58, 58, 58, 76);
        nav.Resources().Insert(winrt::box_value(L"NavigationViewContentBackground"), bodyLayerBrush);
        nav.Resources().Insert(winrt::box_value(L"NavigationViewContentGridCornerRadius"), winrt::box_value(xaml::CornerRadius{0, 0, 0, 0}));
        nav.Resources().Insert(winrt::box_value(L"NavigationViewContentGridBorderThickness"), winrt::box_value(xaml::Thickness{1, 0, 0, 0}));
        controls::Grid::SetRow(nav, 1);
        nav.PaneDisplayMode(controls::NavigationViewPaneDisplayMode::Auto);
        nav.ExpandedModeThresholdWidth(900);
        nav.CompactModeThresholdWidth(500);
        nav.OpenPaneLength(media::ui::reference_titlebar::documentedOpenPaneDefault);
        nav.IsBackButtonVisible(controls::NavigationViewBackButtonVisible::Collapsed);
        nav.IsPaneToggleButtonVisible(false);
        nav.IsSettingsVisible(true);
        nav.IsTitleBarAutoPaddingEnabled(false);
        media::ui::reference_titlebar::attachSearch(nav, search);
        nav.DisplayModeChanged([weak](auto const&,auto const&) {
            if (auto ui=weak.lock()) ui->updateLibraryNavigation();
        });
        nav.PaneOpened([weak](auto const&,auto const&) {if(auto ui=weak.lock()) ui->updateLibraryNavigation();});
        nav.PaneClosed([weak](auto const&,auto const&) {if(auto ui=weak.lock()) ui->updateLibraryNavigation();});
        for (auto const &item :
             std::vector<std::pair<std::wstring, std::wstring>>{{L"home", L"Home"},
                                                                {L"music", L"Music library"},
                                                                {L"video", L"Video library"},
                                                                {L"queue", L"Play queue"},
                                                                {L"playlists", L"Playlists"}}) {
            controls::NavigationViewItem n;
            n.Content(winrt::box_value(hstring(item.second)));
            n.Tag(winrt::box_value(hstring(item.first)));
            n.Icon(referenceIcons.make(item.first == L"home" ? media::ui::ReferenceIcon::home
                         : item.first == L"music" ? media::ui::ReferenceIcon::music
                         : item.first == L"video" ? media::ui::ReferenceIcon::video
                         : item.first == L"queue" ? media::ui::ReferenceIcon::queue
                                                  : media::ui::ReferenceIcon::playlists));
            nav.MenuItems().Append(n);
            if (item.first == L"video") {
                controls::NavigationViewItemSeparator separator;
                separator.Height(8);
                separator.MinHeight(8);
                separator.Margin({0, 0, 0, 0});
                nav.MenuItems().Append(separator);
            }
        }
        nav.SelectedItem(nav.MenuItems().GetAt(0));
        nav.SelectionChanged([weak](auto const &, auto const &e) {
            if (auto self = weak.lock()) {
                std::wstring next;
                if (e.IsSettingsSelected()) next = L"settings";
                else if (auto item = e.SelectedItem().template try_as<controls::NavigationViewItem>(); item && item.Tag())
                    next = winrt::unbox_value<hstring>(item.Tag());
                if (!next.empty() && self->page != next) self->showPage(next);
            }
        });
        body = controls::Grid();
        body.CornerRadius({0, 0, 0, 0});
        body.Loaded([weak](auto const&,auto const&) {if(auto ui=weak.lock()) ui->updateLibraryNavigation();});
        body.SizeChanged([weak](auto const&, xaml::SizeChangedEventArgs const& args) {
            if (auto ui=weak.lock()) {
                ui->alignLibraryBackdrop();
                ui->updateLibraryLayout(args.NewSize().Width);
            }
        });
        nav.Content(body);
        root.Children().Append(nav);
        // A separate full-width host avoids NavigationView pane/content insets.
        // The native video HWND is retained for every presentation transition.
        nowHost = controls::Grid();
        playbackMatte=brush(0, 0, 0);
        nowHost.Background(playbackMatte);
        nowHost.RequestedTheme(xaml::ElementTheme::Dark);
        nowHost.Visibility(xaml::Visibility::Collapsed);
        controls::Grid::SetRow(nowHost, 1);
        watchVideoAnchor(nowHost);
        root.Children().Append(nowHost);
        buildTransport();
        surfaceColours();
    }
    void watchVideoAnchor(xaml::FrameworkElement const& anchor) {
        // A library footer can move the preview without changing its own size.
        // The viewport event also covers ancestor arrangement and clipping.
        auto changed=[weak=weak_from_this()](auto const& sender,auto const&) {
            if (auto ui=weak.lock(); ui && !ui->closing && !ui->closePending &&
                ui->videoAnchor==sender && ui->currentIsVideo && ui->player.backend())
                ui->positionVideo();
        };
        anchor.Loaded(changed);
        anchor.SizeChanged(changed);
        anchor.EffectiveViewportChanged(changed);
    }
    void positionAfterVideoArrange() {
        if (pictureInXaml || !videoAnchor || pendingVideoArrange.value) return;
        // A presentation change can reparent an already measured anchor. Read
        // its final transform once XAML has finished the next arrange.
        pendingVideoArrange=videoAnchor.LayoutUpdated([weak=weak_from_this(),anchor=winrt::make_weak(videoAnchor)](auto const&,auto const&) {
            if (auto ui=weak.lock(); ui && ui->videoAnchor && ui->videoAnchor==anchor.get() && ui->pendingVideoArrange.value) {
                ui->videoAnchor.LayoutUpdated(std::exchange(ui->pendingVideoArrange,{}));
                if (!ui->closing && !ui->closePending && ui->currentIsVideo && ui->player.backend())
                    ui->positionVideo();
            }
        });
    }
    controls::Grid skipFace(bool forward) {
        // Independently drawn skip marker; no private Microsoft icon asset.
        controls::Grid face;
        face.Width(28);
        face.Height(28);
        shapes::Path arc;
        mediaui::PathGeometry geometry;
        mediaui::PathFigure figure;
        figure.StartPoint(forward ? winrt::Windows::Foundation::Point{7, 10}
                                  : winrt::Windows::Foundation::Point{21, 10});
        mediaui::ArcSegment curve;
        curve.Point(forward ? winrt::Windows::Foundation::Point{21, 10}
                            : winrt::Windows::Foundation::Point{7, 10});
        curve.Size({9, 9});
        curve.IsLargeArc(false);
        curve.SweepDirection(forward ? mediaui::SweepDirection::Clockwise
                                     : mediaui::SweepDirection::Counterclockwise);
        figure.Segments().Append(curve);
        geometry.Figures().Append(figure);
        mediaui::PathFigure arrow;
        arrow.StartPoint(forward ? winrt::Windows::Foundation::Point{17, 6}
                                 : winrt::Windows::Foundation::Point{11, 6});
        for (auto point :
             {forward ? winrt::Windows::Foundation::Point{22, 10} : winrt::Windows::Foundation::Point{6, 10},
              forward ? winrt::Windows::Foundation::Point{17, 14}
                      : winrt::Windows::Foundation::Point{11, 14}}) {
            mediaui::LineSegment line;
            line.Point(point);
            arrow.Segments().Append(line);
        }
        geometry.Figures().Append(arrow);
        arc.Data(geometry);
        arc.Stroke(brush(225, 225, 225));
        arc.StrokeThickness(1.25);
        face.Children().Append(arc);
        auto amount = text(forward ? L"30" : L"10", 10);
        amount.Foreground(brush(225, 225, 225));
        amount.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        amount.VerticalAlignment(xaml::VerticalAlignment::Center);
        amount.Margin({0, 9, 0, 0});
        face.Children().Append(amount);
        return face;
    }
    controls::Grid adjacentFace(bool forward) {
        controls::Grid face;
        face.Width(16);
        face.Height(16);
        face.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        face.VerticalAlignment(xaml::VerticalAlignment::Center);
        for (double width : {forward ? 12. : 2., 2., forward ? 2. : 12.}) {
            controls::ColumnDefinition column;
            column.Width({width, xaml::GridUnitType::Pixel});
            face.ColumnDefinitions().Append(column);
        }
        shapes::Polygon triangle;
        triangle.Width(12);
        triangle.Height(16);
        mediaui::PointCollection points;
        points.Append(forward ? winrt::Windows::Foundation::Point{0, 0}
                              : winrt::Windows::Foundation::Point{12, 0});
        points.Append(forward ? winrt::Windows::Foundation::Point{12, 8}
                              : winrt::Windows::Foundation::Point{0, 8});
        points.Append(forward ? winrt::Windows::Foundation::Point{0, 16}
                              : winrt::Windows::Foundation::Point{12, 16});
        triangle.Points(points);
        triangle.Fill(brush(255, 255, 255));
        controls::Grid::SetColumn(triangle, forward ? 0 : 2);
        face.Children().Append(triangle);
        shapes::Rectangle bar;
        bar.Width(2);
        bar.Height(16);
        bar.Fill(brush(255, 255, 255));
        controls::Grid::SetColumn(bar, forward ? 2 : 0);
        face.Children().Append(bar);
        return face;
    }
    void buildTransport() {
        stage(L"build-transport");
        controls::Grid transport;
        footer = transport;
        auto weak = weak_from_this();
        transport.PointerEntered([weak](auto const&,auto const&){if(auto ui=weak.lock()){ui->transportPointer=true;ui->updateTransportAnimation();}});
        transport.PointerExited([weak](auto const&,auto const&){if(auto ui=weak.lock()){ui->transportPointer=false;ui->transportActivity();}});
        transport.PointerPressed([weak](auto const&,auto const&){if(auto ui=weak.lock()){ui->transportCaptured=true;ui->updateTransportAnimation();}});
        transport.PointerReleased([weak](auto const&,auto const&){if(auto ui=weak.lock()){ui->transportCaptured=false;ui->transportActivity();}});
        transport.PointerCanceled([weak](auto const&,auto const&){if(auto ui=weak.lock()){ui->transportCaptured=false;ui->transportActivity();}});
        transport.PointerCaptureLost([weak](auto const&,auto const&){if(auto ui=weak.lock()){ui->transportCaptured=false;ui->updateTransportAnimation();ui->transportActivity();}});
        transport.KeyDown([weak](auto const &, auto const &args) {
            // A separate island has its own routed-event root. Normal mode
            // continues to use the existing root handler exactly once.
            if (auto self = weak.lock(); self && self->fullscreenOverlay.active())
                if (self->key(unsigned(args.Key()), self->footer.XamlRoot(), args.KeyStatus().WasKeyDown))
                    args.Handled(true);
        });
        controls::Grid::SetRow(transport, 2);
        transport.Padding({5, 0, 5, 0});
        controls::RowDefinition timeline;
        timeline.Height({34, xaml::GridUnitType::Pixel});
        transport.RowDefinitions().Append(timeline);
        controls::RowDefinition buttons;
        buttons.Height({1, xaml::GridUnitType::Star});
        transport.RowDefinitions().Append(buttons);
        controls::Grid progress;
        progressSurface = progress;
        progress.Margin({8, 0, 10, 0});
        for (int i = 0; i < 3; ++i) {
            controls::ColumnDefinition c;
            c.Width({i == 1 ? 1. : 57., i == 1 ? xaml::GridUnitType::Star : xaml::GridUnitType::Pixel});
            progress.ColumnDefinitions().Append(c);
        }
        elapsed = text(L"0:00", 12);
        elapsed.TextWrapping(xaml::TextWrapping::NoWrap);
        elapsed.VerticalAlignment(xaml::VerticalAlignment::Center);
        progress.Children().Append(elapsed);
        seekBar = controls::Slider();
        xaml::Automation::AutomationProperties::SetName(seekBar, L"Seek");
        seekBar.Minimum(0);
        seekBar.Maximum(1);
        seekBar.MinWidth(80);
        seekBar.IsThumbToolTipEnabled(false);
        seekBar.IsEnabled(false);
        seekBar.PointerEntered([weak](auto const&,auto const&){if(auto ui=weak.lock()){
            ui->timelinePointerOver=true;ui->syncDesktopTimeline();
        }});
        seekBar.PointerExited([weak](auto const&,auto const&){if(auto ui=weak.lock()){
            ui->timelinePointerOver=false;ui->syncDesktopTimeline();
        }});
        seekBar.GotFocus([weak](auto const&,auto const&){if(auto ui=weak.lock()) ui->syncDesktopTimeline();});
        seekBar.LostFocus([weak](auto const&,auto const&){if(auto ui=weak.lock()) ui->syncDesktopTimeline();});
        controls::Grid::SetColumn(seekBar, 1);
        progress.Children().Append(seekBar);
        seekBar.AddHandler(xaml::UIElement::PointerPressedEvent(),winrt::box_value(xaml::Input::PointerEventHandler(
            [weak](auto const&,auto const& args) {
                if (auto ui=weak.lock(); ui && args.GetCurrentPoint(ui->seekBar).Properties().IsLeftButtonPressed())
                    ui->beginTimeline();
            })),true);
        auto endDrag=xaml::Input::PointerEventHandler([weak](auto const&,auto const&) {
            if(auto ui=weak.lock()) ui->endTimeline(true);
        });
        seekBar.AddHandler(xaml::UIElement::PointerReleasedEvent(),winrt::box_value(endDrag),true);
        seekBar.AddHandler(xaml::UIElement::PointerCaptureLostEvent(),winrt::box_value(endDrag),true);
        seekBar.AddHandler(xaml::UIElement::PointerCanceledEvent(),winrt::box_value(xaml::Input::PointerEventHandler(
            [weak](auto const&,auto const&) {if(auto ui=weak.lock()) ui->endTimeline(false);})),true);
        seekBar.ValueChanged([weak](auto const &, auto const &args) {
            if (auto ui=weak.lock(); ui && !ui->updating && ui->player.backend()) {
                // A track click can set Value in the slider's class handler before
                // its handled-events-too PointerPressed listener sees the event.
                if (!ui->timelinePressed && GetKeyState(VK_LBUTTON)<0) {
                    // WinUI can return a null collection before the slider captures its first pointer.
                    const auto captures = ui->seekBar.PointerCaptures();
                    if ((captures && captures.Size()) || ui->seekBar.FocusState()==xaml::FocusState::Pointer)
                        ui->beginTimeline();
                }
                if (ui->timelinePressed) ui->previewTimeline(args.NewValue());
                else ui->command({CommandId::seekTo,args.NewValue()});
            }
        });
        remaining = text(L"0:00", 12);
        remaining.HorizontalAlignment(xaml::HorizontalAlignment::Right);
        remaining.VerticalAlignment(xaml::VerticalAlignment::Center);
        controls::Grid::SetColumn(remaining, 2);
        progress.Children().Append(remaining);
        transport.Children().Append(progress);
        controls::Grid bar;
        transportBar = bar;
        controls::Grid::SetRow(bar, 1);
        for (int i = 0; i < 3; ++i) {
            controls::ColumnDefinition c;
            c.Width({i == 1 ? 1. : 330., i == 1 ? xaml::GridUnitType::Star : xaml::GridUnitType::Pixel});
            if (i == 0)
                transportLeft = c;
            if (i == 2)
                transportRight = c;
            bar.ColumnDefinitions().Append(c);
        }
        nowButton = button(L"Now playing");
        nowButton.RegisterPropertyChangedCallback(xaml::FrameworkElement::MarginProperty(),[weak](auto const&,auto const&) {
            if (auto ui=weak.lock(); ui && !ui->closing && !ui->closePending && ui->nowArtwork && ui->videoAnchor==ui->nowArtwork)
                ui->positionAfterVideoArrange();
        });
        nowButton.Padding({0});
        nowButton.HorizontalAlignment(xaml::HorizontalAlignment::Left);
        nowButton.Background(nullptr);
        nowButton.BorderThickness({0});
        controls::StackPanel nowPanel;
        nowPanel.Orientation(controls::Orientation::Horizontal);
        nowPanel.Spacing(7);
        nowArtwork = controls::Image();
        artworkHost = controls::Grid();
        watchVideoAnchor(nowArtwork);
        nowArtwork.Width(128);
        nowArtwork.Height(72);
        nowArtwork.Stretch(mediaui::Stretch::UniformToFill);
        artworkHost.Children().Append(nowArtwork);
        nowPanel.Children().Append(artworkHost);
        nowTitle = text(L"Nothing playing", 20);
        nowTitle.FontWeight({600});
        nowTitle.MaxWidth(185);
        nowTitle.TextWrapping(xaml::TextWrapping::NoWrap);
        nowTitle.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
        nowTitle.VerticalAlignment(xaml::VerticalAlignment::Center);
        nowPanel.Children().Append(nowTitle);
        nowButton.Content(nowPanel);
        nowButton.Click(action([](Ui &s) { s.openNowPlaying(); }));
        bar.Children().Append(nowButton);
        controls::StackPanel center;
        centerControls = center;
        center.Orientation(controls::Orientation::Horizontal);
        center.Spacing(0);
        center.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        center.VerticalAlignment(xaml::VerticalAlignment::Center);
        controls::Grid::SetColumn(center, 1);
        shuffleButton = button(L"Shuffle");
        shuffleButton.Width(36);
        shuffleButton.Padding({0});
        shuffleButton.Content(referenceIcons.make(L"MTCShuffleOffCommandGlyph",16));
        shuffleButton.Background(nullptr);
        shuffleButton.BorderThickness({0});
        shuffleButton.Click(action([](Ui &s) { s.command({CommandId::toggleShuffle}); }));
        center.Children().Append(shuffleButton);
        auto previous = button(L"Previous");
        previousButton = previous;
        previous.Width(36);
        previous.Padding({0});
        previous.Background(nullptr);
        previous.BorderThickness({0});
        previous.Content(referenceIcons.make(media::ui::ReferenceIcon::previous,16));
        previous.Click(action([](Ui &s) { s.command({CommandId::previous}); }));
        center.Children().Append(previous);
        skipBackButton = button(L"Skip back 10 seconds");
        skipBackButton.Width(36);
        skipBackButton.Padding({0});
        skipBackButton.Background(nullptr);
        skipBackButton.BorderThickness({0});
        skipBackButton.Content(referenceIcons.make(L"MTCSkipBackwardGlyph",16));
        skipBackButton.IsEnabled(false);
        skipBackButton.Visibility(xaml::Visibility::Collapsed);
        skipBackButton.Click(action([](Ui &s) { s.skip(media::presentation::SkipCommand::back10); }));
        center.Children().Append(skipBackButton);
        playButton = button(L"Play");
        controls::Grid playFace;
        playSymbol=referenceIcons.make(media::ui::ReferenceIcon::play,22);
        pauseSymbol=referenceIcons.make(media::ui::ReferenceIcon::pause,22);
        for(auto const& symbol : {playSymbol,pauseSymbol}) {
            symbol.HorizontalAlignment(xaml::HorizontalAlignment::Center);
            symbol.VerticalAlignment(xaml::VerticalAlignment::Center);
        }
        pauseSymbol.Visibility(xaml::Visibility::Collapsed);
        playFace.Children().Append(playSymbol);
        playFace.Children().Append(pauseSymbol);
        playButton.Content(playFace);
        playButton.Click(action([](Ui &s) { s.command({CommandId::playPause}); }));
        center.Children().Append(playButton);
        skipForwardButton = button(L"Skip forward 30 seconds");
        skipForwardButton.Width(36);
        skipForwardButton.Padding({0});
        skipForwardButton.Background(nullptr);
        skipForwardButton.BorderThickness({0});
        skipForwardButton.Content(referenceIcons.make(L"MTCSkipForwardGlyph",16));
        skipForwardButton.IsEnabled(false);
        skipForwardButton.Visibility(xaml::Visibility::Collapsed);
        skipForwardButton.Click(action([](Ui &s) { s.skip(media::presentation::SkipCommand::forward30); }));
        center.Children().Append(skipForwardButton);
        auto next = button(L"Next");
        nextButton = next;
        next.Width(36);
        next.Padding({0});
        next.Background(nullptr);
        next.BorderThickness({0});
        next.Content(referenceIcons.make(media::ui::ReferenceIcon::next,16));
        next.Click(action([](Ui &s) { s.command({CommandId::next}); }));
        center.Children().Append(next);
        repeatButton = button(L"Repeat off");
        repeatButton.Width(36);
        repeatButton.Padding({0});
        repeatButton.Background(nullptr);
        repeatButton.BorderThickness({0});
        repeatButton.Content(referenceIcons.make(L"MTCRepeatOffGlyph",16));
        repeatButton.Click(action([](Ui &s) { s.command({CommandId::cycleRepeat}); }));
        center.Children().Append(repeatButton);
        bar.Children().Append(center);
        controls::StackPanel right;
        rightControls = right;
        right.Orientation(controls::Orientation::Horizontal);
        right.Spacing(0);
        right.HorizontalAlignment(xaml::HorizontalAlignment::Right);
        right.VerticalAlignment(xaml::VerticalAlignment::Center);
        controls::Grid::SetColumn(right, 2);
        languageButton = button(L"Languages and subtitles");
        languageButton.Content(referenceIcons.make(L"MTCLanguagesAndSubsGlyph", 16));
        languageMenu = controls::MenuFlyout();
        languageMenu.Opening([weak](auto const& sender, auto const&) {
            if (auto self = weak.lock()) self->populateLanguages(sender.template as<controls::MenuFlyout>());
        });
        watchTransportPopup(languageMenu);
        languageButton.Flyout(languageMenu);
        languageButton.Visibility(xaml::Visibility::Collapsed);
        languageSlot.append(right, languageButton);
        muteButton = button(L"Volume");
        muteButton.Width(36);
        muteButton.Padding({0});
        muteButton.Background(nullptr);
        muteButton.BorderThickness({0});
        muteGlyph = referenceIcons.make(media::ui::ReferenceIcon::volume,16);
        muteButton.Content(muteGlyph);
        volumeComponent = media::ui::VolumeFlyout::create(
            store.volume,
            [weak](int value) {
                if (auto s = weak.lock(); s && !s->updating && !s->closing && !s->closePending) {
                    s->command({CommandId::setVolume, double(value)});
                    s->postPlaybackPoll();
                }
            },
            [weak] {
                if (auto s = weak.lock(); s && !s->closing && !s->closePending) {
                    s->command({CommandId::toggleMute});
                    s->postPlaybackPoll();
                }
            });
        volumeBar = volumeComponent->slider();
        liveAccent.attach(volumeBar.Resources());
        volumeComponent->flyout().Opening([weak](auto const& sender, auto const&) {
            if (auto self=weak.lock()) sender.template as<controls::Flyout>().Content().template as<xaml::FrameworkElement>().RequestedTheme(self->footer.ActualTheme());
        });
        watchTransportPopup(volumeComponent->flyout());
        muteButton.Flyout(volumeComponent->flyout());
        volumeSlot.append(right, muteButton);
        auto fullButton = button(L"Fullscreen");
        fullscreenButton = fullButton;
        fullButton.Width(36);
        fullButton.Padding({0});
        fullButton.Background(nullptr);
        fullButton.BorderThickness({0});
        fullButton.Content(referenceIcons.make(media::ui::ReferenceIcon::fullscreen,16));
        fullButton.Click(action([](Ui &s) { s.toggleFull(); }));
        fullscreenSlot.append(right, fullButton);
        miniButton = button(L"Mini player");
        miniButton.Width(36);
        miniButton.Padding({0});
        miniButton.Background(nullptr);
        miniButton.BorderThickness({0});
        miniButton.Content(referenceIcons.make(media::ui::ReferenceIcon::mini,16));
        miniButton.Click(action([](Ui &self) { self.setCompact(!self.compact); }));
        miniSlot.append(right, miniButton);
        auto more = button(L"More");
        moreButton = more;
        more.Width(36);
        more.Padding({0});
        more.Background(nullptr);
        more.BorderThickness({0});
        more.Content(referenceIcons.make(media::ui::ReferenceIcon::more,16));
        controls::MenuFlyout flyout;
        flyout.Opening([weak](auto const &sender, auto const &) {
            if (auto s = weak.lock())
                s->populateMore(sender.template as<controls::MenuFlyout>());
        });
        watchTransportPopup(flyout);
        more.Flyout(flyout);
        right.Children().Append(more);
        bar.Children().Append(right);
        transport.Children().Append(bar);
        root.Children().Append(transport);
    }
    controls::MenuFlyoutItem menu(std::wstring const &label, std::function<void(Ui &)> fn) {
        controls::MenuFlyoutItem m;
        m.Text(label);
        m.Click(action(std::move(fn)));
        return m;
    }
#include "title_commands.inl"
#ifdef MEDIA_TEST_TITLE_MENUS
#include "../probes/title_menus.inl"
#endif
    controls::MenuFlyoutSubItem trackMenu(bool audio, std::uint64_t generation) {
        controls::MenuFlyoutSubItem sub;
        sub.Text(audio ? L"Audio track" : L"Subtitles");
        auto backend = state.status == media::Status::error ? nullptr : player.backend();
        const auto entries = backend ? (audio ? backend->audioTracks() : backend->subtitleTracks()) : std::vector<media::Track>{};
        for (const auto& track : entries) {
            controls::ToggleMenuFlyoutItem item;
            item.Text(track.name);
            item.IsChecked(track.selected);
            item.Click(action([generation, id = track.id, audio](Ui& ui) {
                if (ui.player.generation() != generation) return;
                if (auto currentBackend = ui.player.backend()) {
                    if (audio) currentBackend->audioTrack(id); else currentBackend->subtitleTrack(id);
                }
            }));
            sub.Items().Append(item);
        }
        sub.IsEnabled(!entries.empty());
        return sub;
    }
    void populateLanguages(controls::MenuFlyout const& menuRoot) {
        menuRoot.Items().Clear();
        const auto generation = player.generation();
        menuRoot.Items().Append(trackMenu(true, generation));
        menuRoot.Items().Append(trackMenu(false, generation));
        if (auto backend = player.backend(); backend && backend->capabilities().externalSubtitles) {
            menuRoot.Items().Append(controls::MenuFlyoutSeparator());
            menuRoot.Items().Append(subtitleFileItem(generation));
        }
    }
    controls::MenuFlyoutSubItem playbackSpeeds(std::uint64_t generation) {
        static constexpr double choices[]{.25,.5,.75,1.,1.25,1.5,1.75,2.,3.,4.};
        controls::MenuFlyoutSubItem speed;
        speed.Text(L"Speed");
        speed.Icon(referenceIcons.make(L"MTCPlaybackRateGlyph", 16));
        for (const double value : choices) {
            auto label = std::to_wstring(value);
            while (label.size() > 1 && label.back() == L'0') label.pop_back();
            if (label.back() == L'.') label.pop_back();
            controls::ToggleMenuFlyoutItem item;
            item.Text(label + L"×");
            item.IsChecked(std::abs(state.rate - value) < .001);
            item.Click(action([value, generation](Ui& ui) { ui.command({CommandId::setRate, value, generation}); }));
            speed.Items().Append(item);
        }
        speed.IsEnabled(bool(media::commands::resolve({CommandId::setRate, 1.}, commandContext())));
        return speed;
    }
    controls::MenuFlyoutSubItem abMenu(std::uint64_t generation) {
        controls::MenuFlyoutSubItem ab;
        ab.Text(abRepeat.active()?L"A-B repeat (on)":L"A-B repeat");
        auto markA=menu(L"Set A at current position",[generation](Ui& ui){ui.markAb(false,generation);});
        markA.IsEnabled(skipReady()&&state.duration>0); ab.Items().Append(markA);
        auto markB=menu(L"Set B and repeat",[generation](Ui& ui){ui.markAb(true,generation);});
        markB.IsEnabled(skipReady()&&abRepeat.hasA()&&state.position>abRepeat.start());ab.Items().Append(markB);
        auto clearAb=menu(L"Clear A-B repeat",[generation](Ui& ui){
            if (ui.player.generation()!=generation) return;
            ui.clearAb();
            ui.notify(L"A-B repeat off");
        });
        clearAb.IsEnabled(abRepeat.hasA());ab.Items().Append(clearAb);
        return ab;
    }
    void populateMore(controls::MenuFlyout const &menuRoot) {
        menuRoot.Items().Clear();
        const auto generation = player.generation();
        auto properties = menu(L"Properties", [generation](Ui& ui) {
            if (generation == ui.player.generation() && !ui.current.empty())
                ui.showProperties(generation);
        });
        properties.Icon(referenceIcons.make(L"MTCViewFileInfoGlyph", 16));
        properties.IsEnabled(!current.empty());
        menuRoot.Items().Append(properties);
        menuRoot.Items().Append(controls::MenuFlyoutSeparator());
        auto unavailable = [&](wchar_t const* label, wchar_t const* glyph) {
            controls::MenuFlyoutItem item;
            item.Text(label);
            item.Icon(referenceIcons.make(glyph, 16));
            item.IsEnabled(false);
            controls::ToolTipService::SetToolTip(item, winrt::box_value(L"Not available in this preview"));
            menuRoot.Items().Append(item);
        };
        auto equalizer = menu(L"Equalizer", [generation](Ui& ui) {
            runEqualizerDialog(ui.weak_from_this(), generation);
        });
        equalizer.Icon(referenceIcons.make(L"MTCEqualizerGlyph", 16));
        equalizer.IsEnabled(canShowEqualizer(generation));
        xaml::Automation::AutomationProperties::SetAutomationId(equalizer, L"EqualizerMenuItem");
        menuRoot.Items().Append(equalizer);
        menuRoot.Items().Append(playbackSpeeds(generation));
        unavailable(L"Cast to device", L"MTCCastToGlyph");
        auto videoSettings = menu(L"Video settings", [generation](Ui& ui) {
            if (generation == ui.player.generation())
                if (auto backend = ui.player.backend(); backend && backend->capabilities().nativeSettings)
                    backend->settings(ui.hwnd);
        });
        videoSettings.Icon(referenceIcons.make(L"VideoSettingsGlyph", 16));
        videoSettings.IsEnabled(player.backend() && player.backend()->capabilities().nativeSettings &&
                                currentIsVideo);
        menuRoot.Items().Append(videoSettings);
        menuRoot.Items().Append(controls::MenuFlyoutSeparator());
        controls::MenuFlyoutSubItem advanced;
        advanced.Text(L"Advanced controls");
        controls::MenuFlyoutSubItem original;
        original.Text(L"Original player tools (separate window)");
        original.Items().Append(menu(L"VLC tools", [](Ui &s) { s.launchTools(true); }));
        original.Items().Append(menu(L"MPC-HC tools", [](Ui &s) { s.launchTools(false); }));
        advanced.Items().Append(original);
        menuRoot.Items().Append(advanced);
    }
    struct AdvancedNavigation {
        media::NavigationChoices engine;
    };
    std::shared_ptr<const AdvancedNavigation> navigationCatalog;
    std::shared_ptr<const std::vector<media::FileChapter>> navigationFileChapters;
    struct DiscNavigationGroup {
        std::array<controls::MenuFlyoutItem,3> items{{nullptr,nullptr,nullptr}};
        controls::MenuFlyoutSubItem discMenu{nullptr};
    };
    std::array<DiscNavigationGroup,2> discNavigationGroups;
    struct VideoTrackGroup {
        controls::MenuFlyoutSubItem menu{nullptr};
        std::vector<media::Track> tracks;
        int title{-1};
    };
    std::array<VideoTrackGroup,2> videoTrackGroups;
    std::uint64_t navigationGeneration{};
    media::ui::NavigationMenuRead navigationRead;
    bool chapterFileLoading{}, navigationDialogOpen{};
    winrt::weak_ref<controls::ContentDialog> activePlaybackDialog;
    std::uint64_t dialogGeneration{};
    static constexpr std::array<const wchar_t*,3> navigationLabels{L"Video track",L"Title",L"Chapter"};

    void refreshVideoTracks(size_t heading) {
        auto& group=videoTrackGroups[heading==size_t(TitleGroup::overflow)];
        auto videoTrackMenu=group.menu;
        if (!videoTrackMenu) return;
        const auto* data=navigationCatalog.get();
        const bool available=data && data->engine.videoTracks.size()>1;
        videoTrackMenu.Visibility(available ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
        auto items=videoTrackMenu.Items();
        if (!available) {
            if (items.Size()) items.Clear();
            group.tracks.clear();
            return;
        }
        const auto& tracks=data->engine.videoTracks;
        const auto title=data->engine.title;
        const bool same=title==group.title && std::equal(tracks.begin(),tracks.end(),
            group.tracks.begin(),group.tracks.end(),[](auto const& a,auto const& b) {
                return a.id==b.id && a.name==b.name;
            });
        if (same) {
            for (uint32_t i=0;i<items.Size();++i)
                items.GetAt(i).as<controls::ToggleMenuFlyoutItem>().IsChecked(tracks[i].selected);
            return;
        }
        items.Clear();
        group.tracks=tracks;
        group.title=title;
        for (const auto& track:tracks) {
            controls::ToggleMenuFlyoutItem item;
            item.Text(track.name);
            item.IsChecked(track.selected);
            item.Click(action([id=track.id,title,heading,generation=navigationGeneration](Ui& ui) {
                if (ui.player.generation()!=generation || !ui.skipReady() || !ui.navigationCatalog) return;
                const auto& live=ui.navigationCatalog->engine;
                if (live.title!=title) return;
                auto chosen=std::find_if(live.videoTracks.begin(),live.videoTracks.end(),[id](auto const& e){return e.id==id;});
                if (chosen!=live.videoTracks.end() && !chosen->selected)
                    ui.submitNavigation(media::NavigationKind::videoTrack,id,title,false);
                else ui.refreshVideoTracks(heading);
            }));
            items.Append(item);
        }
        watchTitlePresenters(heading,items);
    }
    void refreshNavigationItems() {
        refreshVideoTracks(size_t(TitleGroup::video));
        refreshVideoTracks(size_t(TitleGroup::overflow));
        const auto* data = navigationCatalog.get();
        const bool available[] = {
            data && data->engine.videoTracks.size() > 1,
            data && data->engine.titles.size() > 1,
            data && (!data->engine.chapters.empty() || (navigationFileChapters &&
                media::navigation::usableChapters(*navigationFileChapters,state.duration)>0))
        };
        for (auto& [items,discMenu] : discNavigationGroups) {
            for (size_t i=0; i<items.size(); ++i)
                if (items[i]) items[i].Visibility(available[i] ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
            if (!discMenu) continue;
            const bool hasMenu = data && data->engine.interactiveMenu >= 0;
            discMenu.Visibility(hasMenu ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
            if (hasMenu)
                for (unsigned i=1; i<discMenu.Items().Size(); ++i)
                    discMenu.Items().GetAt(i).IsEnabled(data->engine.title == data->engine.interactiveMenu);
        }
    }
    void discardStaleNavigation() {
        if (dialogGeneration!=player.generation())
            if (auto dialog=activePlaybackDialog.get()) dialog.Hide();
        if (navigationGeneration==player.generation() || (!navigationCatalog && !navigationFileChapters && !navigationDialogOpen)) return;
        navigationCatalog.reset(); navigationFileChapters.reset();
        refreshNavigationItems();
    }
    void appendNavigation(TitleItems const& rows,bool videoTracks,bool discNavigation,size_t heading) {
        if (!skipReady()) return;
        const auto generation = player.generation();
        discardStaleNavigation();
        navigationGeneration = generation;
        if (!navigationCatalog) navigationCatalog = std::make_shared<AdvancedNavigation>();
        if (videoTracks) {
            auto& group=videoTrackGroups[heading==size_t(TitleGroup::overflow)];
            group.menu=controls::MenuFlyoutSubItem{};
            group.menu.Text(navigationLabels[0]);
            group.tracks.clear();
            rows.Append(group.menu);
        }
        auto& [navigationItems,discMenu]=discNavigationGroups[heading==size_t(TitleGroup::overflow)];
        for (unsigned i=1; discNavigation && i<navigationItems.size(); ++i) {
            auto item = menu(std::wstring(navigationLabels[i])+L"…", [generation, i](Ui& ui) {
                if (generation == ui.player.generation() && ui.skipReady() && ui.navigationCatalog && !ui.navigationDialogOpen)
                    chooseNavigation(ui.weak_from_this(),generation,static_cast<media::NavigationKind>(i),ui.navigationCatalog,ui.navigationFileChapters);
            });
            navigationItems[i] = item;
            rows.Append(item);
        }
        if (discNavigation) {
            discMenu=controls::MenuFlyoutSubItem{};
            discMenu.Text(L"Disc menu");
            using Action = media::DiscAction;
            const std::pair<Action, const wchar_t*> actions[] = {
                {Action::open, L"Open menu"}, {Action::activate, L"Activate selection"},
                {Action::up, L"Move up"}, {Action::down, L"Move down"}, {Action::left, L"Move left"},
                {Action::right, L"Move right"}
            };
            for (auto [operation, label] : actions) {
                discMenu.Items().Append(menu(label, [generation, operation](Ui& ui) {
                    if (generation!=ui.player.generation() || !ui.skipReady() || !ui.navigationCatalog) return;
                    const auto& catalog=ui.navigationCatalog->engine;
                    if (catalog.interactiveMenu<0 || (operation!=Action::open && catalog.title!=catalog.interactiveMenu)) return;
                    ui.submitNavigation(media::NavigationKind::discMenu,static_cast<int>(operation),catalog.title,
                                        operation==Action::activate || operation==Action::open);
                }));
            }
            rows.Append(discMenu);
        }
        refreshNavigationItems();
        loadNavigation();
        if (discNavigation) loadFileChapters();
    }
    static winrt::fire_and_forget openDiscFolder(std::weak_ptr<Ui> owner, fs::path folder, std::uint64_t generation) {
        winrt::apartment_context uiThread;
        try {
            co_await winrt::resume_background();
            const auto url=media::dvdFolderUrl(std::move(folder));
            co_await uiThread;
            auto ui=owner.lock();
            if (!ui || ui->closing || ui->closePending || ui->player.generation()!=generation || ui->store.backend!=L"vlc") co_return;
            if (url.empty()) {ui->notify(L"Choose a DVD folder containing VIDEO_TS, or the VIDEO_TS folder itself."); co_return;}
            ui->open(url);
        } catch (...) {}
    }
    void loadNavigation() {
        if (!skipReady() || navigationGeneration != player.generation()) return;
        applyNavigationReply();
        navigationRead.request(navigationGeneration, player.backend()->requestNavigation());
        applyNavigationReply();
    }
    void applyNavigationReply() {
        auto choices = navigationRead.take(player.generation());
        if (!choices || navigationGeneration != player.generation() || !skipReady()) return;
        navigationCatalog = std::make_shared<AdvancedNavigation>(AdvancedNavigation{std::move(*choices)});
        refreshNavigationItems();
    }
    void loadFileChapters() {
        if (chapterFileLoading || !skipReady() || navigationGeneration!=player.generation() || !navigationCatalog ||
            !navigationCatalog->engine.chapters.empty() || navigationFileChapters || current.find(L"://")!=current.npos) return;
        chapterFileLoading=true;
        scanFileChapters(weak_from_this(),navigationGeneration,current,rootPath/L"runtimes"/L"mpc-hc-x64");
    }
    static winrt::fire_and_forget scanFileChapters(std::weak_ptr<Ui> owner,std::uint64_t generation,
            fs::path path,fs::path runtime) {
        winrt::apartment_context uiThread;
        std::shared_ptr<std::vector<media::FileChapter>> chapters;
        try {
            co_await winrt::resume_background();
            media::MediaProbe reader(std::move(runtime));
            auto details=reader.inspect(path,true);
            chapters=std::make_shared<std::vector<media::FileChapter>>(std::move(details.chapters));
        } catch (...) {}
        try {
            co_await uiThread;
            auto ui=owner.lock();
            if (!ui) co_return;
            ui->chapterFileLoading=false;
            if (!ui->skipReady()) co_return;
            if (generation!=ui->navigationGeneration || generation!=ui->player.generation()) {
                ui->loadFileChapters();
                co_return;
            }
            ui->navigationFileChapters=std::move(chapters);
            ui->refreshNavigationItems();
        } catch (...) {}
    }
    void submitNavigation(media::NavigationKind kind,int id,int title,bool resetsClock) {
        auto receipt=player.backend()->submitNavigation(kind,id,title);
        if (!receipt.valid()) {notify(L"The selected item is no longer available.");return;}
        finishNavigation(weak_from_this(),player.generation(),std::move(receipt),resetsClock);
    }
    static winrt::fire_and_forget finishNavigation(std::weak_ptr<Ui> owner,std::uint64_t generation,
            std::shared_future<media::NavigationSubmission> receipt,bool resetsClock) {
        winrt::apartment_context uiThread;
        auto outcome=media::NavigationSubmission::unknown;
        try {
            if (receipt.wait_for(std::chrono::seconds(0))!=std::future_status::ready) co_await winrt::resume_background();
            if (receipt.wait_for(std::chrono::milliseconds(2200))==std::future_status::ready) outcome=receipt.get();
        } catch (...) {}
        try {
            co_await uiThread;
            auto ui=owner.lock();
            if (!ui || !ui->skipReady() || generation!=ui->player.generation()) co_return;
            if (outcome==media::NavigationSubmission::submitted) {
                if (resetsClock) {
                    ui->clearAb(); ui->pendingSeekIntent.reset(); ui->frameClockGeneration.reset();
                }
                ui->postPlaybackPoll();
            } else ui->notify(outcome==media::NavigationSubmission::rejected ? L"The selected item is no longer available." :
                              L"The player did not confirm the selection.");
        } catch (...) {}
    }
    static winrt::fire_and_forget chooseNavigation(std::weak_ptr<Ui> owner,std::uint64_t generation,
            media::NavigationKind kind,std::shared_ptr<const AdvancedNavigation> data,
            std::shared_ptr<const std::vector<media::FileChapter>> fileChapters) {
        auto ui=owner.lock();
        if (!ui || !ui->skipReady() || generation!=ui->player.generation() || ui->navigationDialogOpen) co_return;
        ui->navigationDialogOpen=true;
        struct Dismiss {
            std::weak_ptr<Ui> owner;
            ~Dismiss() { if (auto ui=owner.lock()) ui->navigationDialogOpen=false; }
        } dismiss{owner};
        try {
            controls::ContentDialog dialog;
            dialog.Title(winrt::box_value(hstring(navigationLabels[static_cast<unsigned>(kind)])));
            dialog.PrimaryButtonText(L"Select"); dialog.CloseButtonText(L"Cancel");
            const auto& tracks=kind==media::NavigationKind::title ? data->engine.titles :
                               kind==media::NavigationKind::chapter ? data->engine.chapters : data->engine.videoTracks;
            const bool useFile=kind==media::NavigationKind::chapter && tracks.empty() && fileChapters;
            const auto count=useFile ? media::navigation::usableChapters(*fileChapters,ui->state.duration) : tracks.size();
            if (!count) co_return;
            int selected=-1;
            if (useFile) {
                const auto active=std::upper_bound(fileChapters->begin(),fileChapters->begin()+count,ui->state.position,
                    [](double seconds,const media::FileChapter& chapter){return seconds<chapter.seconds;});
                selected=static_cast<int>(active-fileChapters->begin())-1;
            } else {
                auto active=std::find_if(tracks.begin(),tracks.end(),[](const auto& entry){return entry.selected;});
                if (active!=tracks.end()) selected=static_cast<int>(active-tracks.begin());
            }
            media::ui::NavigationPicker picker(dialog,count,selected,[useFile,fileChapters,data,kind](size_t index) {
                if (useFile) {
                    const auto& chapter=fileChapters->at(index);
                    return clockText(chapter.seconds)+L"   "+chapter.name;
                }
                const auto& native=kind==media::NavigationKind::title ? data->engine.titles :
                                   kind==media::NavigationKind::chapter ? data->engine.chapters : data->engine.videoTracks;
                return native.at(index).name;
            });
            ui.reset();
            if (co_await presentPlaybackDialog(owner,generation,dialog,360, std::min(590,190+40*int(std::min<size_t>(count,10))))!=controls::ContentDialogResult::Primary) co_return;
            ui=owner.lock();
            if (!ui || generation!=ui->player.generation() || !ui->skipReady()) co_return;
            const int selectedIndex=picker.selection();
            if (selectedIndex<0 || size_t(selectedIndex)>=count) co_return;
            if (useFile) {
                if (size_t(selectedIndex)>=media::navigation::usableChapters(*fileChapters,ui->state.duration) ||
                    !ui->command({CommandId::seekTo,fileChapters->at(selectedIndex).seconds,generation}))
                    ui->notify(L"This chapter is outside the current playback timeline.");
            } else ui->submitNavigation(kind,tracks[selectedIndex].id,data->engine.title,kind!=media::NavigationKind::videoTrack);
        } catch (...) {}
    }

    bool equalizerPlaybackActive(std::uint64_t generation) const {
        return !closing && !closePending && !compact && generation == player.generation() &&
               !current.empty() && (state.status == media::Status::playing || state.status == media::Status::paused);
    }
    bool canShowEqualizer(std::uint64_t generation) {
        if (!equalizerPlaybackActive(generation) || modalDepth ||
            (equalizerSession && equalizerSession->generation == generation && equalizerSession->pending))
            return false;
        const auto backend = player.backend();
        return backend && backend->equalizerSupported();
    }
    static winrt::Windows::Foundation::IAsyncOperation<std::int32_t> waitForEqualizer(
        std::shared_future<media::SubmissionResult> submission) {
        co_await winrt::resume_background();
        auto outcome = media::SubmissionResult::unknown;
        try {
            if (submission.wait_for(std::chrono::seconds(4)) == std::future_status::ready)
                outcome = submission.get();
        } catch (...) {
            // An exceptional completion does not prove the request was never dispatched.
        }
        submission = {}; // Release the future on the worker, not the dispatcher.
        co_return static_cast<std::int32_t>(outcome);
    }
    static winrt::fire_and_forget runEqualizerDialog(std::weak_ptr<Ui> owner, std::uint64_t generation) {
        try {
            auto ui = owner.lock();
            if (!ui || !ui->canShowEqualizer(generation) || !ui->root || !ui->root.IsLoaded())
                co_return;
            const auto dialogRoot = ui->root.XamlRoot();
            if (!dialogRoot) co_return;
            const bool wasVideoPage = ui->videoPage;
            const auto initial = ui->equalizerSession && ui->equalizerSession->generation == generation
                ? ui->equalizerSession->confirmed : media::EqualizerSettings{};
            media::EqualizerSettings settings;
            {
                struct CommandModal {
                    std::weak_ptr<Ui> owner;
                    ~CommandModal() { if (auto u = owner.lock()) --u->modalDepth; }
                } commandModal{owner};
                ++ui->modalDepth; // Guard commands, not the native picture.
                using Host = media::ui::equalizer::OwnedWindow;
                const auto parent = ui->hwnd;
                const auto theme = ui->root.ActualTheme();
                const auto editorAccent=ui->liveAccent.primary(theme==xaml::ElementTheme::Light);
                std::function<void()> cancelEditor;
                Host host(parent, [owner, parent] {
                    auto u = owner.lock();
                    return u && u->hwnd == parent && !u->closing && !u->closePending;
                });
                auto dismiss = [&] { host.dismissed = true; if (cancelEditor) cancelEditor(); };
                auto unloaded = ui->root.Unloaded(winrt::auto_revoke,
                    [dismiss](auto const&, auto const&) { dismiss(); });
                winrt::com_ptr<WindowNative> native;
                winrt::check_hresult(reinterpret_cast<::IUnknown*>(winrt::get_abi(host.window))->QueryInterface(
                    iidWindowNative, native.put_void()));
                HWND hwnd{};
                winrt::check_hresult(native->get_WindowHandle(&hwnd));
                host.stage(hwnd, theme, L"Equalizer", 600, 470, dismiss);
                ui->liveAccent.attach(host.grid.Resources());
                ui.reset();
                auto valid = [&] {
                    auto u = owner.lock();
                    return !host.dismissed && IsWindow(hwnd) && u && u->equalizerPlaybackActive(generation) &&
                           u->videoPage == wasVideoPage && u->root && u->root.XamlRoot() == dialogRoot;
                };
                const auto deadline = GetTickCount64() + 2500;
                do {
                    co_await Host::pulse(); // Let the new AppWindow attach and lay out its own root.
                    if (!valid() || GetTickCount64() >= deadline) co_return;
                } while (!host.loaded());
                using Editor = media::ui::equalizer::Dialog;
                Editor editor(host.grid, theme, editorAccent, initial);
                cancelEditor = editor.cancellation();
                if (!valid()) co_return;
                host.reveal();
                editor.focus();
                if (options.equalizerSmoke)
                    if (auto observer = owner.lock()) observer->smokeEqualizerSurface = winrt::make_weak(host.grid);
                while (valid() && editor.choice() == Editor::Choice::editing)
                    co_await Editor::waitForInput(editor.changedEvent());
                if (!valid() || editor.choice() != Editor::Choice::apply) co_return;
                settings = editor.settings();
            } // Release input modality and close the host before validating/submitting.

            ui = owner.lock();
            if (!ui || !ui->canShowEqualizer(generation) || ui->videoPage != wasVideoPage ||
                !ui->root || ui->root.XamlRoot() != dialogRoot || !settings.valid())
                co_return;
            if (!ui->equalizerSession || ui->equalizerSession->generation != generation)
                ui->equalizerSession = EqualizerSession{generation, {}, false};
            ui->equalizerSession->pending = true;
            auto outcome = media::SubmissionResult::rejected;
            try {
                auto submission = ui->player.backend()->applyEqualizer(settings);
                ui.reset();
                if (submission.valid())
                    outcome = static_cast<media::SubmissionResult>(co_await waitForEqualizer(std::move(submission)));
            } catch (...) {
                outcome = media::SubmissionResult::unknown;
            }

            ui = owner.lock();
            if (!ui || generation != ui->player.generation() || !ui->equalizerSession ||
                ui->equalizerSession->generation != generation)
                co_return;
            ui->equalizerSession->pending = false;
            if (outcome == media::SubmissionResult::submitted) {
                ui->equalizerSession->confirmed = settings;
            } else if (!ui->closing && !ui->closePending) {
                ui->notify(outcome == media::SubmissionResult::unknown
                    ? L"The player did not confirm the equalizer change. You can apply it again."
                    : L"The player did not accept the equalizer change.");
            }
        } catch (...) {
            // This optional dialog can be disconnected during navigation or window closure.
        }
    }

    enum class PlaybackDialog { synchronization,goToTime };

    static controls::Border playbackDialogCard(controls::ContentDialog const& dialog) {
        if (!mediaui::VisualTreeHelper::GetChildrenCount(dialog)) return nullptr;
        auto tree=mediaui::VisualTreeHelper::GetChild(dialog,0).try_as<xaml::FrameworkElement>();
        return tree ? tree.FindName(L"BackgroundElement").try_as<controls::Border>() : nullptr;
    }
    static winrt::Windows::Foundation::IAsyncOperation<controls::ContentDialogResult> presentPlaybackDialog(
            std::weak_ptr<Ui> owner, std::uint64_t generation, controls::ContentDialog dialog, int width, int height) {
        using Result = controls::ContentDialogResult;
        auto self = owner.lock();
        if (!self || self->closing || self->closePending || self->modalDepth ||
            self->player.generation()!=generation || !self->root.IsLoaded()) co_return Result::None;
        self->liveAccent.attach(dialog.Resources());
        const auto parent = self->hwnd;
        ++self->modalDepth;
        struct Release {
            std::weak_ptr<Ui> owner;
            ~Release() {
                if (auto ui=owner.lock()) {
                    ui->activePlaybackDialog={};
                    --ui->modalDepth;
                    try { if (!ui->closing && !ui->closePending) ui->positionVideo(); } catch (...) {}
                }
            }
        } release{owner};
        self->activePlaybackDialog=winrt::make_weak(dialog);
        self->dialogGeneration=generation;
        auto hide=[weak=winrt::make_weak(dialog)] {
            try { if (auto d=weak.get()) d.Hide(); } catch (...) {}
        };
        auto unloaded=self->root.Unloaded(winrt::auto_revoke,[hide](auto const&,auto const&){hide();});
        if (self->pictureInXaml || !self->currentIsVideo || !self->player.backend()) {
            dialog.XamlRoot(self->root.XamlRoot());
            self.reset();
            co_return co_await dialog.ShowAsync();
        }
        // Native video is a separate presentation surface. Give the dialog its
        // own owned HWND, above both the picture and the playback controls.
        using Host=media::ui::equalizer::OwnedWindow;
        Host host(parent,[owner,parent]{
            auto ui=owner.lock();
            return ui && ui->hwnd==parent && !ui->closing && !ui->closePending;
        });
        winrt::com_ptr<WindowNative> native;
        winrt::check_hresult(reinterpret_cast<::IUnknown*>(winrt::get_abi(host.window))->QueryInterface(
            iidWindowNative,native.put_void()));
        HWND handle{};
        winrt::check_hresult(native->get_WindowHandle(&handle));
        const auto theme=self->root.ActualTheme();
        const auto caption=winrt::unbox_value_or<hstring>(dialog.Title(),L"Media Player");
        host.stage(handle,theme,caption,width,height,hide);
        self.reset();
        auto deadline=GetTickCount64()+3000;
        while (!host.loaded()) {
            co_await Host::pulse();
            auto ui=owner.lock();
            if (!ui || ui->closing || ui->closePending || ui->player.generation()!=generation ||
                host.dismissed || GetTickCount64()>=deadline) co_return Result::None;
        }
        dialog.RequestedTheme(theme);
        dialog.XamlRoot(host.grid.XamlRoot());
        // The owned window supplies the exterior edge and corner clipping. Size
        // the stock dialog surface to its client; preserve the content/footer padding.
        dialog.BorderThickness({0});
        dialog.CornerRadius({0});
        host.grid.Children().Append(dialog);
        auto shown=dialog.ShowAsync(controls::ContentDialogPlacement::InPlace);
        struct HideOnFailure {
            decltype(hide)& dismiss;
            bool armed{true};
            ~HideOnFailure() { if (armed) dismiss(); }
        } failure{hide};
        dialog.ApplyTemplate();
        host.grid.UpdateLayout();
        if (auto card=playbackDialogCard(dialog)) {
            // Preserve the template's measured content size. Shrink the cloaked
            // native client around the card before stretching it to the last pixel.
            RECT outer{},client{};
            const double scale=host.grid.XamlRoot().RasterizationScale();
            if (card.ActualWidth()>0 && card.ActualHeight()>0 && GetWindowRect(handle,&outer) &&
                GetClientRect(handle,&client) && scale>0) {
                const LONG dx=std::max(0L,client.right-LONG(std::ceil(card.ActualWidth()*scale)));
                const LONG dy=std::max(0L,client.bottom-LONG(std::ceil(card.ActualHeight()*scale)));
                if (dx || dy) SetWindowPos(handle,nullptr,outer.left+dx/2,outer.top+dy/2,
                    outer.right-outer.left-dx,outer.bottom-outer.top-dy,SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOOWNERZORDER);
            }
            card.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
            card.VerticalAlignment(xaml::VerticalAlignment::Stretch);
            card.MinWidth(0); card.MinHeight(0);
            card.MaxWidth(std::numeric_limits<double>::infinity());
            card.MaxHeight(std::numeric_limits<double>::infinity());
        }
        host.grid.UpdateLayout();
        host.reveal();
        const auto result=co_await shown;
        failure.armed=false;
        co_return result;
    }
    media::ui::PlaybackDialogPresenter dialogPresenter(std::uint64_t generation, int width, int height) {
        return [owner=weak_from_this(),generation,width,height](controls::ContentDialog dialog) {
            return presentPlaybackDialog(owner,generation,dialog,width,height);
        };
    }
    void showProperties(std::uint64_t generation) {
        if (generation==player.generation() && !current.empty() && !closing && !closePending)
            media::showMediaDetails(root.XamlRoot(),rootPath,current,dialogPresenter(generation,552,610));
    }
    static winrt::Windows::Foundation::IAsyncOperation<bool> timeSeekAvailable(std::shared_future<media::NavigationChoices> choices) {
        // MPC reports a finite title through its native slave API. Older VLC
        // workers likewise expose duration, and validate seeks in the decoder.
        if (!choices.valid()) co_return true;
        try {
            if (choices.wait_for(std::chrono::seconds(0))!=std::future_status::ready) {
                co_await winrt::resume_background();
                if (choices.wait_for(std::chrono::seconds(2))!=std::future_status::ready) co_return false;
            }
            co_return choices.get().seekable.value_or(true);
        } catch (std::future_error const&) { co_return false; }
    }
    bool canGoToTime(std::uint64_t generation) const {
        return skipReady() && generation==player.generation() && media::playbackTimeInRange(0.,state.duration);
    }
    bool showGoToTime(std::uint64_t generation) {
        if (modalDepth || !canGoToTime(generation)) return false;
        runPlaybackDialog(weak_from_this(),root.XamlRoot(),generation,PlaybackDialog::goToTime);
        return true;
    }
    void showSynchronization(std::uint64_t generation) {
        if (closing || closePending || compact || !skipReady() ||
            generation != player.generation() || !player.backend() ||
            !player.backend()->capabilities().timingDelays)
            return;
        runPlaybackDialog(weak_from_this(), root.XamlRoot(), generation,PlaybackDialog::synchronization);
    }
    static winrt::fire_and_forget runPlaybackDialog(std::weak_ptr<Ui> owner,
                                                    xaml::XamlRoot dialogRoot,
                                                    std::uint64_t generation,PlaybackDialog kind) {
        auto self = owner.lock();
        if (!self || self->closing || self->closePending || !dialogRoot)
            co_return;
        try {
            if (kind==PlaybackDialog::goToTime) {
                auto backend=self->player.backend();
                if (!backend || !self->canGoToTime(generation)) co_return;
                auto choices=backend->requestNavigation();
                self.reset();
                const auto available=co_await timeSeekAvailable(std::move(choices));
                self=owner.lock();
                if (!self || !self->canGoToTime(generation)) co_return;
                if (!available) {
                    self->notify(L"Seeking is unavailable for this media.");
                    co_return;
                }
                const auto context=self->commandContext();
                self.reset();
                controls::ContentDialog dialog;
                dialog.Title(winrt::box_value(L"Go to time"));
                dialog.PrimaryButtonText(L"Go");
                dialog.CloseButtonText(L"Cancel");
                dialog.DefaultButton(controls::ContentDialogButton::Primary);
                controls::StackPanel panel;
                panel.Spacing(8);
                controls::TextBox field;
                field.Header(winrt::box_value(L"Playback time"));
                field.MaxLength(32);
                const auto lastMillisecond=std::floor(context.duration*1000.)/1000.;
                field.Text(media::presentation::frameClockText(std::clamp(context.position,0.,lastMillisecond)));
                xaml::Automation::AutomationProperties::SetName(field,L"Playback time");
                panel.Children().Append(field);
                controls::TextBlock help;
                help.Text(L"Use h:mm:ss.fff, m:ss, or seconds. Maximum "+
                          media::presentation::frameClockText(lastMillisecond));
                help.TextWrapping(xaml::TextWrapping::Wrap);
                panel.Children().Append(help);
                dialog.Content(panel);
                auto validate=[weak=winrt::make_weak(dialog),duration=context.duration](controls::TextBox const& box) {
                    if (auto d=weak.get()) {
                        auto value=media::parsePlaybackTime(box.Text());
                        d.IsPrimaryButtonEnabled(value && media::playbackTimeInRange(*value,duration));
                    }
                };
                validate(field);
                field.TextChanged([validate](auto const& sender,auto const&){validate(sender.template as<controls::TextBox>());});
                auto focusField=dialog.Opened(winrt::auto_revoke,[weak=winrt::make_weak(field)](auto const&,auto const&) {
                    if (auto box=weak.get()) {
                        box.Focus(xaml::FocusState::Programmatic);
                        box.SelectAll();
                    }
                });
                if (co_await presentPlaybackDialog(owner,generation,dialog,426,290)==controls::ContentDialogResult::Primary) {
                    const auto value=media::parsePlaybackTime(field.Text());
                    auto ui=owner.lock();
                    if (!ui || !value || !ui->canGoToTime(generation)) co_return;
                    choices=ui->player.backend()->requestNavigation();
                    ui.reset();
                    const bool stillSeekable=co_await timeSeekAvailable(std::move(choices));
                    ui=owner.lock();
                    if (!ui || !ui->canGoToTime(generation) || !media::playbackTimeInRange(*value,ui->state.duration)) co_return;
                    if (stillSeekable) ui->command({CommandId::seekTo,*value,generation});
                    else ui->notify(L"Seeking is unavailable for this media.");
                }
                co_return;
            }
            auto present=self->dialogPresenter(generation,460,535);
            self.reset();
            co_await media::ui::SynchronizationDialog::show(
                dialogRoot, generation, [owner](media::timing::Request const &request) {
                    auto ui = owner.lock();
                    if (!ui || ui->closing || ui->closePending)
                        return media::timing::Outcome::unavailable;
                    return ui->player.setTimingDelay(request);
                },std::move(present));
        } catch (winrt::hresult_error const& error) {
            if (auto ui=owner.lock(); ui && !ui->closing && !ui->closePending) {
                startupLog(L"Playback dialog failed HRESULT="+std::to_wstring(error.code().value)+L" "+error.message().c_str());
                ui->notify(L"The playback dialog could not be opened.");
            }
        } catch (...) {
            if (auto ui=owner.lock(); ui && !ui->closing && !ui->closePending)
                ui->notify(L"The playback dialog could not be opened.");
        }
    }
    controls::SplitButton openMediaButton(bool accent) {
        controls::SplitButton button;
        controls::StackPanel face; face.Orientation(controls::Orientation::Horizontal); face.Spacing(8);
        face.Children().Append(referenceIcons.make(media::ui::ReferenceIcon::openFiles,12)); face.Children().Append(text(L"Open file(s)",14));
        button.Content(face); button.Height(32); button.MinWidth(0);
        button.HorizontalAlignment(xaml::HorizontalAlignment::Left);
        xaml::Automation::AutomationProperties::SetName(button,L"Open files");
        auto weak=weak_from_this(); button.Click([weak](auto const&,auto const&){if(auto ui=weak.lock())ui->chooseOpen();});
        controls::MenuFlyout flyout;
        auto files = openMenuRows.create(L"Open file(s)", L"Browse for files to play", referenceIcons.make(media::ui::ReferenceIcon::openFiles,16));
        files.AccessKey(L"F"); files.Click(action([](Ui& ui){ui.chooseOpen();})); flyout.Items().Append(files);
        auto folder = openMenuRows.create(L"Open folder", L"Choose a folder, and play all the media in that folder", glyph(L"\uE8B7",16));
        folder.AccessKey(L"O"); folder.Click(action([](Ui& ui){ui.openFolder();})); flyout.Items().Append(folder);
        auto url = openMenuRows.create(L"Open URL", L"Enter a URL, and stream media from that address", referenceIcons.make(media::ui::ReferenceIcon::openUrl,16));
        url.AccessKey(L"U"); url.Click(action([](Ui& ui){ui.openUrl();})); flyout.Items().Append(url);
        watchTransportPopup(flyout);
        button.Flyout(flyout);
        if(accent) styleAccent(button,true);
        return button;
    }
    void openNowPlaying() {
        if (!closing && !closePending && !current.empty()) showPage(L"now");
    }
    void queueInitialHomeFocus() {
        if (!initialHomeFocusPending || initialHomeFocusQueued) return;
        initialHomeFocusQueued = root.DispatcherQueue().TryEnqueue(
            winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = weak_from_this()] {
                auto ui = weak.lock();
                if (!ui) return;
                ui->initialHomeFocusQueued = false;
                if (!ui->initialHomeFocusPending || ui->closing || ui->page != L"home" ||
                    !ui->libraryCommands || !ui->libraryCommands.IsLoaded() || !ui->root.XamlRoot() ||
                    GetForegroundWindow() != ui->hwnd) return;

                auto focused = xaml::Input::FocusManager::GetFocusedElement(ui->root.XamlRoot());
                bool automatic = !focused || focused == ui->root;
                for (auto node = focused.try_as<xaml::DependencyObject>(); node && !automatic;
                     node = mediaui::VisualTreeHelper::GetParent(node)) {
                    automatic = node == ui->search || bool(node.try_as<controls::MenuBarItem>());
                }
                if (!automatic) {
                    ui->initialHomeFocusPending = false;
                    return;
                }
                auto area = ui->libraryCommands.Visibility() == xaml::Visibility::Visible
                    ? ui->libraryCommands.as<xaml::FrameworkElement>() : ui->homeWelcome.as<xaml::FrameworkElement>();
                auto target = area ? xaml::Input::FocusManager::FindFirstFocusableElement(area).try_as<controls::Control>()
                                   : nullptr;
                if (target && target.Focus(xaml::FocusState::Programmatic)) {
                    ui->initialHomeFocusPending = false;
                    startupLog(L"initial-home-focus-open");
                } else if (auto home = ui->nav.SelectedItem().try_as<controls::Control>();
                           home && home.Focus(xaml::FocusState::Programmatic)) {
                    ui->initialHomeFocusPending = false;
                    startupLog(L"initial-home-focus-navigation");
                }
            });
    }
    bool alignLibraryBackdrop() {
        if (!body || !body.IsLoaded() || page==L"now" || !libraryBackdropClip) return true;
        const float right=float(root.ActualWidth());
        if (right<=0 || body.ActualWidth()<=0) return false;
        const float left=std::clamp(body.TransformToVisual(root).TransformPoint({0,0}).X,0.f,right);
        const winrt::Windows::Foundation::Rect clip{left,0,right-left,float(headerBackdrop.ActualHeight())};
        if (libraryBackdropClip.Rect()!=clip) libraryBackdropClip.Rect(clip);
        // The NavigationView animates its content after the logical pane mode
        // changes. Stop tracking when the actual translation reaches its layout slot.
        using Mode=controls::NavigationViewDisplayMode;
        const auto mode=nav.DisplayMode();
        const double pane=mode==Mode::Minimal ? 0. : mode==Mode::Expanded && nav.IsPaneOpen() ?
            nav.OpenPaneLength() : nav.CompactPaneLength();
        return std::abs(left-(right-body.ActualWidth()))<1. && std::abs(left-pane)<=2.;
    }
    void updateLibraryNavigation() {
        if (closing || closePending || !body || !body.IsLoaded() || !nav.IsLoaded()) return;
        using Mode=controls::NavigationViewDisplayMode;
        const auto mode=nav.DisplayMode();
        const bool expanded=mode==Mode::Expanded;
        if (expanded && !nav.IsPaneOpen()) nav.IsPaneOpen(true);
        nav.IsPaneToggleButtonVisible(!expanded);
        libraryPaneRendering.revoke();
        if (page!=L"now" && !alignLibraryBackdrop()) {
            libraryPaneRendering=mediaui::CompositionTarget::Rendering(winrt::auto_revoke,
                [weak=weak_from_this(),frames=0u](auto const&,auto const&) mutable {
                    if(auto ui=weak.lock(); ui && (ui->closing || ui->alignLibraryBackdrop() || ++frames>=60))
                        ui->libraryPaneRendering.revoke();
                });
        }
        if (body) updateLibraryLayout(body.ActualWidth());
    }
    void updateLibraryLayout(double width) {
        if (!libraryPanel || width<=0 || closing) return;
        const bool home=page==L"home";
        const double gutter=width>=640 ? 56. : width>=480 ? 24. : 16.;
        const xaml::Thickness margin=compact ? xaml::Thickness{0} :
            xaml::Thickness{gutter-(home && gutter==56. ? 1. : 0.),home?4.:2.,gutter,24.};
        if (libraryPanel.Margin()!=margin) libraryPanel.Margin(margin);
        if (emptyMedia) media::ui::reference_empty_media::setNarrow(*emptyMedia,width<720);
        if (!libraryHeader || compact) return;
        // Minimal mode shares the top of the content with the pane toggle.
        const double menuInset=nav.DisplayMode()==controls::NavigationViewDisplayMode::Minimal ? nav.CompactPaneLength() : 0.;
        libraryHeader.Padding({menuInset,0,0,0});
        if (!libraryCommands) return;
        const double available=width-margin.Left-margin.Right-menuInset;
        const bool single=libraryCommands.Children().Size()==1;
        const bool stacked=available < (single ? 300. : 550.);
        controls::Grid::SetRow(libraryCommands,stacked?1:0);
        controls::Grid::SetColumn(libraryCommands,stacked?0:1);
        controls::Grid::SetColumnSpan(libraryCommands,stacked?2:1);
        controls::Grid::SetColumnSpan(heading,stacked?2:1);
        libraryCommands.Orientation(!single && available<400. ? controls::Orientation::Vertical : controls::Orientation::Horizontal);
        libraryCommands.HorizontalAlignment(stacked ? xaml::HorizontalAlignment::Left : xaml::HorizontalAlignment::Right);
        libraryCommands.Margin({stacked?0.:8.,stacked?4.:home?12.:4.,0,stacked?4.:0.});
    }
    void showPage(std::wstring const &next) {
        ++playlistPageGeneration;
        playlistForm.reset();
        playlistAdd=nullptr;
        selectedPlaylist.reset();
        playlistWritePending=false;
        focusCreatedPlaylist=false;
        if (next!=page) dismissTitleMenus();
        if (next != L"home") initialHomeFocusPending = false;
        if (libraryScanCancel) libraryScanCancel->store(true);
        resetTransportAnimation();
        if (next == L"now" && page != L"now") previousBrowsePage = page;
        page = next;
        transportOverlays.clear();
        if (backButton) backButton.IsEnabled(compact || page!=L"home");
        const bool nextVideoPage = page == L"now";
        if (videoPage != nextVideoPage) {
            positionedVideo = false;
            refreshVideoVisibility();
        }
        videoPage = nextVideoPage;
        list = nullptr;
        body.Children().Clear();
        homeWelcome = nullptr;
        emptyMedia.reset();
        accentControls.clear();
        libraryDataReady = page != L"music" && page != L"video";
        libraryCommands = nullptr;
        libraryHeader=nullptr;
        libraryPanel=nullptr;
        librarySection = nullptr;
        themeCards.clear();
        settingsRows.clear();
        settingsSeparators.clear();
        themeOptions = {nullptr, nullptr, nullptr};
        list = nullptr;
        heading = nullptr;
        uint32_t noticeIndex{};
        if (notice && nowHost.Children().IndexOf(notice, noticeIndex))
            nowHost.Children().RemoveAt(noticeIndex);
        notice = nullptr;
        applyPresentation();
        if (videoPage) {
            notice = text(L"", 14);
            notice.Foreground(brush(225, 225, 225));
            notice.Margin({16, 16, 16, 16});
            notice.HorizontalAlignment(xaml::HorizontalAlignment::Center);
            notice.VerticalAlignment(xaml::VerticalAlignment::Center);
            nowHost.Children().Append(notice);
            positionVideo();
            return;
        }
        inspectLibrarySource();
        controls::Grid panel;
        libraryPanel=panel;
        const bool homeLayout = page == L"home" && !compact;
        for (auto len :
             {xaml::GridLength{1, xaml::GridUnitType::Auto},
              xaml::GridLength{56, xaml::GridUnitType::Pixel}, xaml::GridLength{1, xaml::GridUnitType::Star},
              xaml::GridLength{28, xaml::GridUnitType::Auto}}) {
            controls::RowDefinition r;
            r.Height(len);
            panel.RowDefinitions().Append(r);
        }
        const auto label = page == L"home"        ? L"Home"
                           : page == L"music"     ? L"Music"
                           : page == L"video"     ? L"Video"
                           : page == L"queue"     ? L"Play queue"
                           : page == L"playlists" ? L"Playlists"
                           : page == L"settings"  ? L"Settings"
                                                  : L"Now playing";
        heading = text(label, 40);
        heading.FontWeight({600});
        heading.TextWrapping(xaml::TextWrapping::NoWrap);
        heading.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
        libraryHeader=controls::Grid();
        libraryHeader.MinHeight(compact ? 0. : homeLayout ? 70. : 64.);
        for(auto unit:{xaml::GridUnitType::Star,xaml::GridUnitType::Auto}) {
            controls::ColumnDefinition column; column.Width({1,unit}); libraryHeader.ColumnDefinitions().Append(column);
            controls::RowDefinition row; row.Height({1,xaml::GridUnitType::Auto}); libraryHeader.RowDefinitions().Append(row);
        }
        libraryHeader.Children().Append(heading);
        panel.Children().Append(libraryHeader);
        updateLibraryLayout(body.ActualWidth());
        notice = text(L"", 12);
        controls::Grid::SetRow(notice, 3);
        panel.Children().Append(notice);
        surfaceColours();
        if (page == L"settings") {
            settings(panel);
            body.Children().Append(panel);
            return;
        }
        controls::StackPanel commands;
        commands.Orientation(controls::Orientation::Horizontal);
        commands.Spacing(8);
        commands.HorizontalAlignment(xaml::HorizontalAlignment::Right);
        commands.VerticalAlignment(xaml::VerticalAlignment::Top);
        commands.Margin({0, homeLayout ? 12. : 4., 0, 0});
        auto openButton = openMediaButton(false);
        commands.Children().Append(openButton);
        if (page == L"playlists") addPlaylistCommands(commands);
        if (page == L"music" || page == L"video") {
            auto add = button(L"Add folder");
            add.Click(action([](Ui &s) { s.addFolder(s.page == L"music"); }));
            commands.Children().Append(add);
        }
        if (page == L"queue") {
            auto save = button(L"Save as playlist");
            save.IsEnabled(!store.queue.empty());
            save.Click(action([](Ui &s) { s.savePlaylist(); }));
            commands.Children().Append(save);
            auto clear = button(L"Clear queue");
            clear.Click(action([](Ui &s) {
                s.cancelFolderOpen();
                s.store.queue.clear();
                s.queueIndex = 0;
                s.store.save();
                s.refresh();
            }));
            commands.Children().Append(clear);
        }
        libraryCommands = commands;
        controls::Grid::SetColumn(commands,1);
        libraryHeader.Children().Append(commands);
        updateLibraryLayout(body.ActualWidth());
        if (compact) {
            heading.Visibility(xaml::Visibility::Collapsed);
            commands.Visibility(xaml::Visibility::Collapsed);
            panel.RowDefinitions().GetAt(0).Height({0, xaml::GridUnitType::Pixel});
            panel.RowDefinitions().GetAt(1).Height({0, xaml::GridUnitType::Pixel});
            notice.Visibility(xaml::Visibility::Collapsed);
        }
        if (page != L"now") {
            auto section = text(page == L"home"    ? L"Recent media"
                                : page == L"music" ? L"Songs"
                                : page == L"video" ? L"All videos"
                                : page == L"queue" ? L"Up next"
                                                   : L"Your playlists",
                                20);
            librarySection = section;
            section.FontWeight({600});
            section.TextWrapping(xaml::TextWrapping::NoWrap);
            section.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
            section.Margin({0, 12, 0, 0});
            controls::Grid::SetRow(section, 1);
            panel.Children().Append(section);
        }
        if (page == L"home" || page == L"video") {
            controls::GridView grid;
            grid.Loaded([](auto const &sender, auto const &) {
                auto view = sender.template as<controls::GridView>();
                if (auto wrap = view.ItemsPanelRoot().template try_as<controls::ItemsWrapGrid>()) {
                    wrap.Orientation(controls::Orientation::Horizontal);
                    // Containers measure the recovered card content instead of fixed outer cells.
                }
            });
            list = grid;
        } else
            list = controls::ListView();
        list.SelectionMode(controls::ListViewSelectionMode::Single);
        list.IsItemClickEnabled(true);
        list.Margin({0, homeLayout ? 12. : 14., 0, 0});
        controls::Grid::SetRow(list, 2);
        auto weak = weak_from_this();
        list.ItemClick([weak](auto const &, auto const &args) {
            if (auto s = weak.lock()) {
                if (auto row = args.ClickedItem().template try_as<controls::StackPanel>(); row && row.Tag()) {
                    if (s->page == L"queue" && row.DataContext())
                        s->openAt(size_t(winrt::unbox_value<uint64_t>(row.DataContext())));
                    else if (s->page == L"playlists")
                        s->selectOwnedPlaylist(std::wstring(winrt::unbox_value<hstring>(row.Tag())),true);
                    else
                        s->open(std::wstring(winrt::unbox_value<hstring>(row.Tag())));
                }
            }
        });
        panel.Children().Append(list);
        if(page==L"home") {
            if(!welcomeArtwork && (options.initial.empty()||!current.empty())) {
                welcomeArtwork=mediaui::Imaging::BitmapImage(); welcomeArtwork.DecodePixelWidth(560);
                media::ui::loadWelcomeArtwork(welcomeArtwork,executableDirectory()/L"reference-assets"/L"HomeGradient.png",
                    [](std::int32_t error,wchar_t const* stage){startupLog(L"welcome-artwork stage="+std::wstring(stage)+L" hr="+std::to_wstring(error));});
            }
            homeWelcome = media::ui::welcomePage(welcomeArtwork, openMediaButton(true));
            controls::Grid::SetRow(homeWelcome,1); controls::Grid::SetRowSpan(homeWelcome,2);
            homeWelcome.Visibility(xaml::Visibility::Collapsed); panel.Children().Append(homeWelcome);
        }
        if(page==L"music" || page==L"video") {
            const bool audio = page == L"music";
            const auto kind = audio ? media::ui::reference_empty_media::Kind::music : media::ui::reference_empty_media::Kind::video;
            const auto index = audio ? 0u : 1u;
            if (!emptyArt[index]) {
                emptyArt[index] = mediaui::Imaging::SvgImageSource();
                loadEmptyArtwork(emptyArt[index], executableDirectory()/media::ui::reference_empty_media::content(kind).assetRelativePath);
            }
            auto add = button(L"Add folder");
            add.Click(action([audio](Ui& ui){ui.addFolder(audio);}));
            styleAccent(add,false);
            media::ui::reference_empty_media::prepareButton(kind,add,referenceIcons.make(L"AddFolderGlyph",12));
            emptyMedia = media::ui::reference_empty_media::create(kind,emptyArt[index],add,brush(197,197,197),body.ActualWidth()<720);
            controls::Grid::SetRow(emptyMedia->view,1); controls::Grid::SetRowSpan(emptyMedia->view,2);
            emptyMedia->view.Visibility(xaml::Visibility::Collapsed); panel.Children().Append(emptyMedia->view);
        }
        if (initialHomeFocusPending && homeLayout) {
            panel.Loaded([weak](auto const&, auto const&) {
                if (auto ui = weak.lock()) ui->queueInitialHomeFocus();
            });
        }
        body.Children().Append(panel);
        refresh();
    }
    static winrt::fire_and_forget loadEmptyArtwork(mediaui::Imaging::SvgImageSource target, fs::path path) {
        try {
            path.make_preferred();
            auto file=co_await winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(path.wstring());
            auto stream=co_await file.OpenAsync(winrt::Windows::Storage::FileAccessMode::Read);
            auto result=co_await target.SetSourceAsync(stream);
            startupLog(L"empty-artwork status="+std::to_wstring(static_cast<int>(result)));
        } catch (...) { startupLog(L"empty-artwork failed hr="+std::to_wstring(winrt::to_hresult().value)); }
    }
    void refresh() {
        if (page == L"now" || page == L"settings")
            return;
        if (page == L"home") {
            allFiles = store.recent;
            filter();
            return;
        }
        if (page == L"queue") {
            allFiles = store.queue;
            filter();
            return;
        }
        if (page == L"playlists") {
            auto library=media::playlist_creation::listOwnedPlaylists(store.root);
            allFiles=std::move(library.paths);
            if (selectedPlaylist) {
                auto found=std::find(allFiles.begin(),allFiles.end(),selectedPlaylist->path.wstring());
                if (found==allFiles.end()) selectedPlaylist.reset();
                else std::rotate(allFiles.begin(),found,found+1);
            }
            filter();
            if (!library.ok) notify(library.error);
            return;
        }
        requestLibraryScan(false);
    }
    void requestLibraryScan(bool both) {
        if (closing || closePending) return;
        if (scanBusy) { scanAgain=true; return; }
        const auto cancelled=std::make_shared<std::atomic_bool>(false);
        const auto generation=++scanGeneration;
        const bool wantMusic=both || page==L"music", wantVideo=both || page==L"video";
        auto snapshot=store;
        auto dispatcher=root.DispatcherQueue();
        auto weak=weak_from_this();
        libraryScanCancel=cancelled;
        scanBusy=true;
        scanAgain=false;
        notify(both ? L"Refreshing your media libraries…" : L"Looking for media in your selected folders…");
        try {
            std::thread([weak,dispatcher,snapshot=std::move(snapshot),generation,cancelled,wantMusic,wantVideo] {
                media::ScanResult music,video;
                auto stop=[cancelled]{return cancelled->load();};
                try {
                    if (wantMusic) music=snapshot.scanDetailed(true,stop);
                    if (wantVideo && !stop()) video=snapshot.scanDetailed(false,stop);
                } catch (...) { ++music.errorCount; ++video.errorCount; }
                try {
                    dispatcher.TryEnqueue([weak,generation,cancelled,wantMusic,wantVideo,music=std::move(music),video=std::move(video)]() mutable {
                        auto ui=weak.lock();
                        if (!ui || ui->closing || ui->closePending || ui->libraryScanCancel!=cancelled) return;
                        ui->scanBusy=false;
                        ui->libraryScanCancel.reset();
                        if (std::exchange(ui->scanAgain,false) || generation!=ui->scanGeneration) {
                            if (ui->page==L"settings") ui->requestLibraryScan(true); else ui->refresh();
                            return;
                        }
                        if (cancelled->load()) return;
                        const bool audio=ui->page==L"music";
                        if ((audio && wantMusic) || (ui->page==L"video" && wantVideo)) {
                            auto& result=audio ? music : video;
                            if (result.cancelled) return;
                            ui->allFiles=std::move(result.files);
                            ui->libraryDataReady=!result.truncated && !result.errorCount;
                            ui->filter();
                            if (result.truncated) ui->notify(L"Library scan limit reached. Add a more specific folder to see additional files.");
                            else if (result.errorCount) ui->notify(L"Some library entries could not be read.");
                        } else if (ui->page==L"settings" && wantMusic && wantVideo) {
                            ui->notify(L"Library refresh complete: "+std::to_wstring(music.files.size())+L" music files, "+
                                std::to_wstring(video.files.size())+L" video files."+
                                ((music.truncated || video.truncated) ? L" Scan limit reached." : L"")+
                                ((music.errorCount || video.errorCount) ? L" Some entries could not be read." : L""));
                        }
                    });
                } catch (winrt::hresult_error const&) { /* The dispatcher is shutting down. */ }
            }).detach();
        } catch (...) {
            scanBusy=false; libraryScanCancel.reset(); notify(L"The library scan could not start.");
        }
    }
    void filter() {
        if (!list)
            return;
        list.Items().Clear();
        auto normalized = media::lower(query);
        size_t shown = 0;
        for (size_t entryIndex = 0; entryIndex < allFiles.size(); ++entryIndex) {
            auto const &file = allFiles[entryIndex];
            if (!normalized.empty() && media::lower(nameOf(file)).find(normalized) == std::wstring::npos)
                continue;
            if (shown >= 400)
                break;
            controls::StackPanel row;
            row.Tag(winrt::box_value(hstring(file)));
            if (page == L"queue")
                row.DataContext(winrt::box_value(uint64_t(entryIndex)));
            if (page == L"home" || page == L"video") {
                const bool wideVideo = page == L"video";
                // Recovered CardItemPresenterWithWideVideoImage/ImageWideSize values.
                // Square and wide covers share the recovered four-DIP image margins.
                row.Width(wideVideo ? 232 : 168);
                row.Spacing(0);
                row.Margin({0, 0, 0, 4});
                controls::Grid picture;
                picture.Width(wideVideo ? 224 : 160);
                picture.Height(wideVideo ? 126 : 160);
                picture.Margin({4, 4, 4, 4});
                picture.Background(root.ActualTheme() == xaml::ElementTheme::Light ? brush(230, 231, 233)
                                                                                   : brush(48, 49, 53));
                picture.CornerRadius({4, 4, 4, 4});
                auto fallback = glyph(media::audioFile(file) ? L"\xE8D6" : L"\xE714", 42);
                fallback.Opacity(.5);
                picture.Children().Append(fallback);
                controls::Image image;
                image.Width(wideVideo ? 224 : 160);
                image.Height(wideVideo ? 126 : 160);
                image.Stretch(mediaui::Stretch::UniformToFill);
                picture.Children().Append(image);
                auto weak = weak_from_this();
                auto weakImage = winrt::make_weak(image);
                image.Loaded([weak, weakImage, file, pixels = wideVideo ? 224u : 160u](auto const &, auto const &) {
                    if (auto owner = weak.lock())
                        if (auto target = weakImage.get())
                            owner->queueThumbnail(file, target, pixels);
                });
                row.Children().Append(picture);
                auto makeTitle = [](std::wstring const &value) {
                    auto title = text(value, 14);
                    title.FontWeight({600});
                    title.MaxLines(2);
                    title.TextWrapping(xaml::TextWrapping::Wrap);
                    title.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
                    title.Padding({8, 0, 8, 0});
                    return title;
                };
                // Measure two title lines plus a caption line without imposing a DIP height.
                controls::Grid captionArea;
                controls::StackPanel spacer;
                spacer.Opacity(0);
                spacer.IsHitTestVisible(false);
                auto measuredTitle = makeTitle(L"\n\n");
                auto measuredSubtitle = text(L"", 12);
                measuredSubtitle.TextWrapping(xaml::TextWrapping::NoWrap);
                measuredSubtitle.Padding({8, 0, 8, 0});
                for (auto const &item : {measuredTitle, measuredSubtitle}) {
                    xaml::Automation::AutomationProperties::SetAccessibilityView(
                        item, xaml::Automation::Peers::AccessibilityView::Raw);
                    spacer.Children().Append(item);
                }
                captionArea.Children().Append(spacer);
                auto caption = makeTitle(mediaCaption(file));
                caption.VerticalAlignment(xaml::VerticalAlignment::Top);
                captionArea.Children().Append(caption);
                row.Children().Append(captionArea);
            } else {
                row.Padding({12, 10, 12, 10});
                row.Children().Append(text(mediaCaption(file), 15));
                auto detail = text(file, 12);
                detail.Opacity(.65);
                row.Children().Append(detail);
            }
            controls::MenuFlyout context;
            context.Items().Append(menu(L"Play", [file, entryIndex, queue = page == L"queue"](Ui &s) {
                if (s.page==L"playlists")
                    s.selectOwnedPlaylist(file,true);
                else if (queue && entryIndex < s.store.queue.size() && s.store.queue[entryIndex] == file)
                    s.openAt(entryIndex);
                else
                    s.open(file);
            }));
            context.Items().Append(menu(L"Add to queue", [file](Ui &s) {
                if (s.page==L"playlists") {
                    auto contents=media::playlist_creation::loadForEditing(s.store.root,file);
                    if (!contents.ok && contents.win32Error!=ERROR_FILE_TOO_LARGE) {s.notify(contents.error);return;}
                    if (contents.ok && contents.entries.empty()) {s.selectOwnedPlaylist(file,false);return;}
                }
                s.store.queue.push_back(file);
                s.store.save();
                if (s.page == L"queue")
                    s.refresh();
            }));
            if (page==L"playlists") context.Items().Append(menu(L"Add files", [file](Ui& s) {
                s.selectOwnedPlaylist(file,false);
                if (s.selectedPlaylist && s.selectedPlaylist->path==fs::path(file)) s.addPlaylistFiles();
            }));
            row.ContextFlyout(context);
            list.Items().Append(row);
            if (selectedPlaylist && selectedPlaylist->path==fs::path(file)) list.SelectedItem(row);
            ++shown;
        }
        if (homeWelcome) {
            const bool welcome = shown==0 && query.empty();
            homeWelcome.Visibility(welcome?xaml::Visibility::Visible:xaml::Visibility::Collapsed);
            list.Visibility(welcome?xaml::Visibility::Collapsed:xaml::Visibility::Visible);
            if(libraryCommands) libraryCommands.Visibility(welcome?xaml::Visibility::Collapsed:xaml::Visibility::Visible);
            if(librarySection) librarySection.Visibility(welcome?xaml::Visibility::Collapsed:xaml::Visibility::Visible);
        }
        bool emptyLibrary = emptyMedia && libraryDataReady && allFiles.empty() && query.empty();
        if (emptyMedia) {
            emptyMedia->view.Visibility(emptyLibrary ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
            list.Visibility(emptyLibrary ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
            if(libraryCommands) libraryCommands.Visibility(emptyLibrary ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
            if(librarySection) librarySection.Visibility(emptyLibrary ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
        }
        if (playlistAdd) {
            const bool selected=selectedPlaylist && list.SelectedItem();
            playlistAdd.Visibility(selected ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
            if (selected && selectedPlaylist->entries.empty()) {
                notify(L"This playlist is empty. Add files to get started.");
                return;
            }
        }
        notify(emptyLibrary ? L"" : shown ? std::to_wstring(shown) + (shown == 1 ? L" item" : L" items") +
                           (shown == 400 ? L" shown. Search to narrow your library." : L"")
                     : (store.foldersFor(page == L"music").empty() && (page == L"music" || page == L"video")
                            ? L"Add a folder to build your library."
                            : L""));
    }
    static bool applyThumbnailIfCurrent(controls::Image const &image, IInspectable const &token,
                                        mediaui::Imaging::BitmapImage const &bitmap) noexcept {
        try {
            if (!image || image.Tag() != token)
                return false;
            image.Source(bitmap);
            return true;
        } catch (...) {
            return false;
        }
    }
    // Probe local stream headers only when the library needs a preview. This
    // handles audio-only MP4/MKV and video in misnamed files without a second
    // decoder. Keep at most one reader alive across rapid file replacements.
    void inspectLibrarySource() {
        if (videoPage || sourceInspected || probeInFlight || !player.backend() || current.empty() ||
            current.find(L"://") != current.npos || closing || closePending) return;
        sourceInspected = true;
        probeInFlight = true;
        inspectStreams(weak_from_this(), openedSource, current, rootPath / L"runtimes" / L"mpc-hc-x64");
    }
    static winrt::fire_and_forget inspectStreams(std::weak_ptr<Ui> owner, std::uint64_t source,
                                                  std::wstring path, fs::path runtime) {
        winrt::apartment_context uiThread;
        std::optional<bool> videoFound;
        try {
            co_await winrt::resume_background();
            media::MediaProbe reader(std::move(runtime));
            const auto details = reader.inspect(path);
            if (details.available && (details.audioStreams || details.videoStreams))
                videoFound = details.videoStreams > 0;
        } catch (...) {}
        try {
            co_await uiThread;
            auto self = owner.lock();
            if (!self || self->closing || self->closePending) co_return;
            self->probeInFlight = false;
            if (source != self->openedSource) {
                self->inspectLibrarySource();
                co_return;
            }
            if (!videoFound || *videoFound == self->currentIsVideo || !self->player.backend()) co_return;
            self->currentIsVideo = *videoFound;
            self->nowArtwork.Tag(nullptr);
            self->nowArtwork.Source(nullptr);
            if (!*videoFound) self->queueThumbnail(path, self->nowArtwork);
            self->applyPresentation();
            self->positionVideo();
        } catch (...) {}
    }
    void queueThumbnail(std::wstring const &path, controls::Image const &image, unsigned pixels = 160) {
        if (!image || closing || closePending)
            return;
        // Retag even URL requests so pending local artwork cannot overwrite a new source.
        auto token = winrt::box_value(hstring(path));
        image.Tag(token);
        if (path.find(L"://") != path.npos)
            return;
        pixels = std::clamp(pixels, 160u, 224u);
        if (auto cached = thumbnailImages.find(path);
            cached != thumbnailImages.end() && cached->second.pixels >= pixels) {
            image.Source(cached->second.bitmap);
            return;
        }
        if (thumbnailRequests.size() >= 48)
            return;
        thumbnailRequests.push_back({path, winrt::make_weak(image), pixels, token});
        pumpThumbnails();
    }
    void pumpThumbnails() {
        while (!closing && !closePending && activeThumbnails < 2 && !thumbnailRequests.empty()) {
            auto request = std::move(thumbnailRequests.front());
            thumbnailRequests.pop_front();
            if (!request.image.get())
                continue;
            ++activeThumbnails;
            loadThumbnail(weak_from_this(), std::move(request));
        }
    }
    static winrt::fire_and_forget loadThumbnail(std::weak_ptr<Ui> owner, ThumbnailRequest request) {
        mediaui::Imaging::BitmapImage result{nullptr};
        try {
            auto file = co_await winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(request.path);
            auto thumbnail = co_await file.GetThumbnailAsync(
                winrt::Windows::Storage::FileProperties::ThumbnailMode::SingleItem, request.pixels,
                winrt::Windows::Storage::FileProperties::ThumbnailOptions::UseCurrentScale);
            if (thumbnail) {
                result = mediaui::Imaging::BitmapImage();
                result.DecodePixelWidth(int(request.pixels));
                co_await result.SetSourceAsync(thumbnail);
            }
        } catch (...) {
            result = nullptr;
        }
        if (auto self = owner.lock(); self && !self->closing && !self->closePending) {
            if (result) {
                applyThumbnailIfCurrent(request.image.get(), request.targetToken, result);
                if (auto cached = self->thumbnailImages.find(request.path);
                    cached != self->thumbnailImages.end()) {
                    // Promote one entry per path; a late smaller request never downgrades it.
                    if (cached->second.pixels < request.pixels)
                        cached->second = {result, request.pixels};
                } else {
                    if (self->thumbnailImages.size() >= 48) {
                        self->thumbnailImages.erase(self->thumbnailOrder.front());
                        self->thumbnailOrder.pop_front();
                    }
                    self->thumbnailImages.emplace(request.path, CachedThumbnail{result, request.pixels});
                    self->thumbnailOrder.push_back(request.path);
                }
            }
            if (self->activeThumbnails)
                --self->activeThumbnails;
            self->pumpThumbnails();
        }
    }
    void applyAppTheme(int choice) {
        if (choice < 0 || choice > 2) return;
        themeChoice = choice;
        root.RequestedTheme(choice == 0 ? xaml::ElementTheme::Dark
                            : choice == 1 ? xaml::ElementTheme::Light : xaml::ElementTheme::Default);
        surfaceColours();
        std::error_code ec;
        fs::create_directories(store.root / L"userdata", ec);
        std::ofstream preference(store.root / L"userdata" / L"theme.txt");
        preference << themeChoice;
    }
    void settings(controls::Grid const &panel) {
        // SettingsPage (decoded094): 2DIP card gaps, 28/4 category margins,
        // separate libraries and collapsed personalization expanders.
        controls::ScrollViewer scroll;
        controls::Grid::SetRow(scroll, 1);
        controls::Grid::SetRowSpan(scroll, 2);
        scroll.Margin({0, 12, 0, 0});
        scroll.HorizontalScrollBarVisibility(controls::ScrollBarVisibility::Disabled);
        controls::StackPanel cards;
        cards.Spacing(2);
        cards.Padding({0, 0, 0, 24});
        mediaui::Animation::TransitionCollection transitions;
        mediaui::Animation::EntranceThemeTransition entrance;
        entrance.FromVerticalOffset(50);
        entrance.IsStaggeringEnabled(true);
        mediaui::Animation::RepositionThemeTransition reposition;
        reposition.IsStaggeringEnabled(false);
        transitions.Append(entrance);
        transitions.Append(reposition);
        cards.ChildrenTransitions(transitions);
        const auto weak = weak_from_this();
        auto category = [&](wchar_t const* title) {
            auto label = text(title, 14);
            label.FontWeight({600});
            label.Margin({1, 28, 0, 4});
            cards.Children().Append(label);
        };
        auto header = [&](wchar_t const* title, wchar_t const* icon, xaml::UIElement const& trailing,
                          wchar_t const* description = L"") {
            controls::Grid grid;
            grid.MinHeight(40);
            for (auto size : {xaml::GridLength{40, xaml::GridUnitType::Pixel},
                              xaml::GridLength{1, xaml::GridUnitType::Star},
                              xaml::GridLength{1, xaml::GridUnitType::Auto}}) {
                controls::ColumnDefinition column;
                column.Width(size);
                grid.ColumnDefinitions().Append(column);
            }
            auto symbol = referenceIcons.make(icon, 20);
            symbol.HorizontalAlignment(xaml::HorizontalAlignment::Left);
            symbol.VerticalAlignment(xaml::VerticalAlignment::Center);
            grid.Children().Append(symbol);
            controls::StackPanel labels;
            labels.VerticalAlignment(xaml::VerticalAlignment::Center);
            labels.Children().Append(text(title, 14));
            if (*description) {
                auto detail = text(description, 12);
                detail.Opacity(.8);
                detail.TextWrapping(xaml::TextWrapping::Wrap);
                labels.Children().Append(detail);
            }
            controls::Grid::SetColumn(labels, 1);
            grid.Children().Append(labels);
            if (trailing) {
                auto element = trailing.as<xaml::FrameworkElement>();
                element.VerticalAlignment(xaml::VerticalAlignment::Center);
                element.Margin({16, 0, 0, 0});
                controls::Grid::SetColumn(element, 2);
                grid.Children().Append(element);
            }
            return grid;
        };
        auto expandable = [&](wchar_t const* title, wchar_t const* icon, xaml::UIElement const& trailing,
                              xaml::UIElement const& content) {
            controls::Border card;
            card.CornerRadius({4, 4, 4, 4});
            controls::Grid layout;
            for (int i = 0; i < 2; ++i) {
                controls::RowDefinition row;
                row.Height({1, xaml::GridUnitType::Auto});
                layout.RowDefinitions().Append(row);
            }
            controls::Grid rowHeader;
            rowHeader.Height(68);
            for (auto width : {xaml::GridLength{1, xaml::GridUnitType::Star},
                               xaml::GridLength{1, xaml::GridUnitType::Auto},
                               xaml::GridLength{40, xaml::GridUnitType::Pixel}}) {
                controls::ColumnDefinition column;
                column.Width(width);
                rowHeader.ColumnDefinitions().Append(column);
            }
            controls::Primitives::ToggleButton toggle;
            toggle.Height(68);
            toggle.MinHeight(68);
            toggle.Padding({16, 0, 16, 0});
            toggle.BorderThickness({0});
            toggle.Background(brush(0, 0, 0, 0));
            toggle.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
            toggle.HorizontalContentAlignment(xaml::HorizontalAlignment::Stretch);
            controls::Grid::SetColumnSpan(toggle, 3);
            auto face = header(title, icon, nullptr);
            toggle.Content(face);
            xaml::Automation::AutomationProperties::SetName(toggle, title);
            rowHeader.Children().Append(toggle);
            auto trailingElement = trailing.as<xaml::FrameworkElement>();
            trailingElement.Margin({16, 0, 4, 0});
            trailingElement.VerticalAlignment(xaml::VerticalAlignment::Center);
            controls::Grid::SetColumn(trailingElement, 1);
            if (trailingElement.try_as<controls::TextBlock>()) trailingElement.IsHitTestVisible(false);
            auto weakFace = winrt::make_weak(face);
            trailingElement.SizeChanged([weakFace](auto const& sender, auto const&) {
                if (auto left = weakFace.get())
                    left.Margin({0, 0, sender.template as<xaml::FrameworkElement>().ActualWidth() + 60, 0});
            });
            rowHeader.Children().Append(trailingElement);
            auto chevron = glyph(L"\uE70D", 12);
            chevron.IsHitTestVisible(false);
            chevron.VerticalAlignment(xaml::VerticalAlignment::Center);
            chevron.HorizontalAlignment(xaml::HorizontalAlignment::Center);
            controls::Grid::SetColumn(chevron, 2);
            rowHeader.Children().Append(chevron);
            controls::Border details;
            details.Padding({58, 12, 16, 16});
            details.Child(content);
            details.Visibility(xaml::Visibility::Collapsed);
            controls::Grid::SetRow(details, 1);
            const std::wstring key(title);
            auto changed = [weak, key, weakDetails = winrt::make_weak(details), weakChevron = winrt::make_weak(chevron)](auto const& sender, auto const&) {
                const auto checked = sender.template as<controls::Primitives::ToggleButton>().IsChecked();
                const bool expanded = checked && checked.Value();
                if (auto self = weak.lock()) self->settingsExpanded[key] = expanded;
                if (auto body = weakDetails.get()) body.Visibility(expanded ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
                if (auto symbol = weakChevron.get()) symbol.Glyph(expanded ? L"\uE70E" : L"\uE70D");
            };
            toggle.IsChecked(false);
            toggle.Checked(changed);
            toggle.Unchecked(changed);
            if (auto previous = settingsExpanded.find(key); previous != settingsExpanded.end() && previous->second)
                toggle.IsChecked(true);
            layout.Children().Append(rowHeader);
            layout.Children().Append(details);
            card.Child(layout);
            themeCards.push_back(card);
            cards.Children().Append(card);
            settingsRows.push_back({rowHeader, toggle, details, trailingElement});
        };
        auto staticCard = [&](wchar_t const* title, wchar_t const* icon, xaml::UIElement const& trailing,
                              wchar_t const* description = L"") {
            controls::Border card;
            card.Padding({16, 12, 16, 12});
            card.MinHeight(70);
            card.CornerRadius({4, 4, 4, 4});
            card.Child(header(title, icon, trailing, description));
            cards.Children().Append(card);
            themeCards.push_back(card);
        };
        category(L"Libraries");
        for (const bool audio : {true, false}) {
            controls::StackPanel locations;
            locations.Spacing(2);
            locations.Margin({0});
            const auto folders = store.foldersFor(audio);
            if (folders.empty()) {
                controls::Border empty;
                empty.Padding({58, 12, 44, 8});
                empty.Child(text(L"There are no folders in this library.", 14));
                locations.Children().Append(empty);
            }
            for (const auto& folder : folders) {
                auto path = text(folder, 14);
                auto remove = button(L"Remove folder");
                remove.Content(referenceIcons.make(L"ClearGlyph", 16));
                remove.Click(action([audio, folder](Ui& ui) {
                    ui.store.removeFolder(audio, folder);
                    if (ui.scanBusy) ui.scanAgain=true;
                    ui.store.save();
                    ui.showPage(L"settings");
                }));
                auto separator = root.ActualTheme() == xaml::ElementTheme::Light ? brush(0, 0, 0, 15) : brush(0, 0, 0, 25);
                auto entry = media::ui::reference_settings::libraryEntry(path, remove, separator);
                settingsSeparators.push_back(entry);
                locations.Children().Append(entry);
            }
            auto add = button(L"Add folder");
            controls::StackPanel addFace;
            addFace.Orientation(controls::Orientation::Horizontal);
            addFace.Spacing(8);
            addFace.Children().Append(referenceIcons.make(L"AddFolderGlyph", 16));
            addFace.Children().Append(text(L"Add folder", 14));
            add.Content(addFace);
            add.Click(action([audio](Ui& ui) { ui.addFolder(audio); }));
            expandable(audio ? L"Music library locations" : L"Video library locations", L"FolderGlyph", add, locations);
            settingsRows.back().content.Padding({0});
        }
        controls::StackPanel refreshBody;
        auto refreshDescription = text(L"Refresh the media files in your selected library folders. Only files directly in each folder are scanned.", 14);
        refreshDescription.TextWrapping(xaml::TextWrapping::Wrap);
        refreshBody.Children().Append(refreshDescription);
        auto refreshLibraries = button(L"Refresh");
        refreshLibraries.Click(action([](Ui& ui) { ui.requestLibraryScan(true); }));
        expandable(L"Refresh libraries", L"RepairGlyph", refreshLibraries, refreshBody);
        category(L"Personalization");
        controls::StackPanel themeBody;
        themeBody.Margin({0});
        themeBody.Spacing(8);
        auto themeLabel = text(themeChoice == 0 ? L"Dark" : themeChoice == 1 ? L"Light" : L"Use system setting", 14);
        for (const int choice : {1, 0, 2}) {
            controls::RadioButton radio;
            radio.Content(winrt::box_value(choice == 0 ? L"Dark" : choice == 1 ? L"Light" : L"Use system setting"));
            radio.GroupName(L"AppTheme");
            radio.IsChecked(choice == themeChoice);
            radio.Checked([weak, choice, weakLabel = winrt::make_weak(themeLabel)](auto const&, auto const&) {
                if (auto self = weak.lock()) self->applyAppTheme(choice);
                if (auto label = weakLabel.get()) label.Text(choice == 0 ? L"Dark" : choice == 1 ? L"Light" : L"Use system setting");
            });
            themeOptions.at(choice) = radio;
            themeBody.Children().Append(radio);
        }
        expandable(L"App theme", L"BrushGlyph", themeLabel, themeBody);
        controls::StackPanel accentBody;
        accentBody.Margin({0});
        accentBody.Spacing(8);
        auto accentLabel = text(useSystemAccent ? L"Use system setting" : L"Zest", 14);
        for (const bool system : {false, true}) {
            controls::RadioButton radio;
            radio.Content(winrt::box_value(system ? L"Use system setting" : L"Zest"));
            radio.GroupName(L"AccentColor");
            radio.IsChecked(useSystemAccent == system);
            radio.Checked([weak, system, weakLabel = winrt::make_weak(accentLabel)](auto const&, auto const&) {
                if (auto self = weak.lock()) self->selectAccent(system);
                if (auto label = weakLabel.get()) label.Text(system ? L"Use system setting" : L"Zest");
            });
            accentBody.Children().Append(radio);
        }
        expandable(L"Accent color", L"ColorGlyph", accentLabel, accentBody);
        category(L"Media info");
        auto unavailable = text(L"Unavailable", 14);
        unavailable.Opacity(.6);
        staticCard(L"Look up missing album art and artist art online", L"OpenURLCommandGlyph", unavailable,
                   L"Online artwork lookup is not available in this preview.");
        category(L"Privacy");
        controls::ToggleSwitch remember;
        xaml::Automation::AutomationProperties::SetName(remember, L"Remember recent media");
        remember.OnContent(winrt::box_value(L"Enabled"));
        remember.OffContent(winrt::box_value(L"Disabled"));
        remember.IsOn(store.rememberRecent);
        remember.Toggled([weak](auto const& sender, auto const&) {
            if (auto self = weak.lock()) {
                const bool enabled = sender.template as<controls::ToggleSwitch>().IsOn();
                if (self->store.setRememberRecent(enabled)) {
                    self->notify(L"");
                } else {
                    self->notify(enabled
                        ? L"Recent media is enabled for this session. The preference could not be saved."
                        : L"Recent media is disabled for this session. Previous history could not be cleared from disk.");
                }
            }
        });
        staticCard(L"Remember recent media", L"HomeGlyph", remember,
                   L"When enabled, Media Player will store a list of recently opened media items.");
        category(L"About");
        auto aboutBody = text(L"Independent C++ preview. Playback engines: VLC and MPC-HC. See the project feature ledger for supported commands.", 14);
        aboutBody.TextWrapping(xaml::TextWrapping::Wrap);
        expandable(L"Media Player Project", L"MTCViewFileInfoGlyph", text(L"Preview", 14), aboutBody);
        category(L"Advanced playback");
        controls::ComboBox engine;
        xaml::Automation::AutomationProperties::SetName(engine, L"Playback engine");
        engine.Width(160);
        engine.Items().Append(winrt::box_value(L"VLC"));
        engine.Items().Append(winrt::box_value(L"MPC-HC"));
        engine.SelectedIndex(store.backend == L"mpc" ? 1 : 0);
        engine.SelectionChanged([weak](auto const& sender, auto const&) {
            if (auto self = weak.lock()) self->selectPlaybackBackend(sender.template as<controls::ComboBox>().SelectedIndex() == 1 ? L"mpc" : L"vlc");
        });
        staticCard(L"Playback engine", L"VideoSettingsGlyph", engine);
        scroll.Content(cards);
        panel.Children().Append(scroll);
        surfaceColours();
    }
    media::presentation::State presentationState() const noexcept {
        const double arrangedHeight=root ? root.ActualHeight() : 0.;
        return {page == L"now" ? media::presentation::Surface::nowPlaying
                               : media::presentation::Surface::library,
                compact ? media::presentation::WindowMode::compact
                : full  ? media::presentation::WindowMode::fullscreen
                        : media::presentation::WindowMode::normal,
                currentIsVideo && player.backend() && state.status != media::Status::error &&
                    state.status != media::Status::stopped,arrangedHeight>0 ? arrangedHeight : 800.,
                hwnd && (IsZoomed(hwnd) || (switchingPresenter && fullscreenReturnFrame && !fullscreenReturnFrame->frameChanged))};
    }
    double transportLayoutWidth() const {
        const double arranged=root ? root.ActualWidth() : 0.;
        return arranged>0 ? arranged : 1400.;
    }
    struct PlaybackViewport {
        RECT client;
        double scale;
        winrt::Windows::Foundation::Size dips() const noexcept {
            return {float(client.right / scale), float(client.bottom / scale)};
        }
    };
    std::optional<PlaybackViewport> nativePlaybackViewport() const noexcept {
        if (!hwnd || IsIconic(hwnd)) return {};
        RECT client{};
        const auto dpi=GetDpiForWindow(hwnd);
        if (!dpi || !GetClientRect(hwnd,&client) || IsRectEmpty(&client)) return {};
        return PlaybackViewport{client, dpi / 96.};
    }
    bool defersPlaybackPlacement(PlaybackViewport const& viewport) const noexcept {
        return presenterPlaybackClient &&
               (presenterPlaybackClient->cx != viewport.client.right ||
                presenterPlaybackClient->cy != viewport.client.bottom);
    }
    bool idleHome() const noexcept {
        return page == L"home" && !full && !compact && current.empty() && !player.backend();
    }
    bool eraseRootBackground(HDC dc) const noexcept {
        if (!dc || closing || closePending) return false;
        // The normal composed scene owns its paint. Fullscreen switches
        // temporarily change the native window frame and expose its backing.
        if (solidPlaybackBackdrop && pictureInXaml && !switchingPresenter && !full) return true;
        const bool library = page != L"now" && !full && !compact && libraryEraseColor.has_value();
        if (!solidPlaybackBackdrop && !library) return false;
        RECT clip{};
        const int region = GetClipBox(dc, &clip);
        if (region == ERROR) return false;
        if (region == NULLREGION) return true;
        const auto previous = SetDCBrushColor(dc, solidPlaybackBackdrop ? RGB(0,0,0) : *libraryEraseColor);
        if (previous == CLR_INVALID) return false;
        const bool filled = FillRect(dc, &clip, static_cast<HBRUSH>(GetStockObject(DC_BRUSH))) != 0;
        SetDCBrushColor(dc, previous);
        return filled;
    }
    void applyTransportGeometry(media::presentation::Layout const& rules) {
        const auto visible = [](bool show) {
            return show ? xaml::Visibility::Visible : xaml::Visibility::Collapsed;
        };
        const double sidePadding = rules.blackPresentation ? 0. : 5.;
        footer.Padding({sidePadding, 0, sidePadding, rules.footerBottomInset});
        footer.RowDefinitions().GetAt(0).Height(
            {rules.progressVisible ? 34. : 0., xaml::GridUnitType::Pixel});
        progressSurface.Margin({rules.timelineInset, 0, rules.timelineInset, 0});
        const bool preciseClock = state.status == media::Status::paused &&
                                  frameClockGeneration == player.generation();
        progressSurface.ColumnDefinitions().GetAt(0).Width(
            {preciseClock ? std::max(82., rules.clockColumnWidth) : rules.clockColumnWidth,
             xaml::GridUnitType::Pixel});
        progressSurface.ColumnDefinitions().GetAt(2).Width(
            {rules.clockColumnWidth, xaml::GridUnitType::Pixel});
        progressSurface.Visibility(visible(rules.progressVisible));
        nowButton.Visibility(visible(rules.informationVisible));
        nowButton.Margin({rules.titleInset, 0, 0, 0});
        nowArtwork.Visibility(visible(rules.artworkVisible));
        nowArtwork.Width(rules.artworkWidth);
        nowArtwork.Height(rules.artworkWidth * 72. / 128.);
        artworkHost.Visibility(visible(rules.artworkVisible));
        artworkHost.Width(rules.artworkWidth);
        artworkHost.Height(rules.artworkWidth * 72. / 128.);
        nowTitle.FontSize(rules.titleFontSize);
        const double informationWidth = std::max(0., rules.sideColumnWidth - rules.titleInset);
        nowButton.MaxWidth(informationWidth);
        nowTitle.MaxWidth(rules.artworkVisible ? std::max(0., std::min(185., informationWidth - rules.artworkWidth - 7.))
                                               : informationWidth);
        nowTitle.Visibility(visible(!rules.artworkVisible || informationWidth > rules.artworkWidth + 7.));
        shuffleButton.Visibility(visible(rules.shuffleRepeatVisible));
        repeatButton.Visibility(visible(rules.shuffleRepeatVisible));
        previousButton.Visibility(visible(rules.adjacentVisible));
        nextButton.Visibility(visible(rules.adjacentVisible));
        skipBackButton.Visibility(visible(rules.skipVisible));
        skipForwardButton.Visibility(visible(rules.skipVisible));
        playButton.Width(rules.playHitSize);
        playButton.Height(rules.playHitSize);

        rightControls.Visibility(visible(rules.rightCommandsVisible));
        fullscreenSlot.show(rules.windowButtonsVisible, moreButton);
        miniSlot.show(rules.windowButtonsVisible, moreButton);
        volumeSlot.show(rules.volumeVisible, moreButton);
        languageSlot.show(rules.volumeVisible && currentIsVideo, moreButton);
        transportLeft.Width({rules.sideColumnWidth, xaml::GridUnitType::Pixel});
        transportRight.Width({rules.sideColumnWidth, xaml::GridUnitType::Pixel});
    }
    void applyPresentation(bool sizeChange = false,
                           std::optional<winrt::Windows::Foundation::Size> acceptedClient = {}) {
        if (applyingPresentation || closing || closePending)
            return;
        if (videoPage && pictureInXaml) {
            if (auto viewport=nativePlaybackViewport()) {
                if (defersPlaybackPlacement(*viewport)) return;
                acceptedClient=viewport->dips();
            }
        }
        // Window remains a valid projected object after Close, but AppWindow
        // can already be null while queued SizeChanged callbacks are draining.
        auto appWindow = window ? window.AppWindow() : nullptr;
        if (!appWindow)
            return;
        auto presentation = presentationState();
        if (acceptedClient) presentation.clientHeight = acceptedClient->Height;
        const auto width = acceptedClient ? acceptedClient->Width : transportLayoutWidth();
        const auto rules = media::presentation::layout(presentation,width);
        const bool home = idleHome();
        const bool composedPlayback = videoPage && pictureInXaml;
        const bool keepChrome = sizeChange && pictureInXaml && transportAnimation.attached();
        const bool resizeOnly = sizeChange && (home || (composedPlayback && keepChrome)) &&
            appliedResizeLayout && appliedResizeLayout->blackPresentation == rules.blackPresentation;
        const bool sameLayout = resizeOnly && *appliedResizeLayout == rules;
        if (!sameLayout && !keepChrome) resetTransportAnimation();
        applyingPresentation = true;
        struct ResetApplying {
            bool &value;
            ~ResetApplying() {
                value = false;
            }
        } reset{applyingPresentation};
        if (sameLayout) {
            // The panel and footer follow their Grid. The title independently
            // accounts for caption insets and its own overflow threshold.
            updateTitleInsets();
            if (composedPlayback)
                fitTitleMenus(acceptedClient ? width : titlebarSurface.ActualWidth(), bool(acceptedClient));
            return;
        }
        appliedResizeLayout.reset();
        presentedVideoSource = presentation.videoSelected;
        const bool wantSolid = videoPage && presentation.videoSelected;
        if (solidPlaybackBackdrop != wantSolid) {
            captionPaletteKey = -1;
            if (wantSolid) {
                window.SystemBackdrop(nullptr);
                const auto type=DWMSBT_NONE;
                DwmSetWindowAttribute(hwnd,DWMWA_SYSTEMBACKDROP_TYPE,&type,sizeof(type));
            } else {
                const auto type=DWMSBT_AUTO;
                DwmSetWindowAttribute(hwnd,DWMWA_SYSTEMBACKDROP_TYPE,&type,sizeof(type));
                window.SystemBackdrop(mediaui::MicaBackdrop());
            }
            solidPlaybackBackdrop = wantSolid;
        }
        const auto wantedTarget = wantSolid && pictureInXaml && composed ? composed->surfaceHandle() : nullptr;
        if (desktopPlayback.handle() && desktopPlayback.handle()!=wantedTarget) {
            desktopPlayback.close();
            if (wantSolid) window.SystemBackdrop(nullptr);
        }
        if (!wantedTarget) desktopPlaybackAttempt.reset();
        if (wantedTarget && !desktopPlayback.handle() && desktopPlaybackAttempt!=player.generation()) {
            desktopPlaybackAttempt=player.generation();
            try {
                desktopPlayback.mount(hwnd, wantedTarget);
                window.SystemBackdrop(media::presentation::makeExperimentalTransparentBackdrop());
            } catch (winrt::hresult_error const& error) {
                desktopPlayback.close();
                window.SystemBackdrop(nullptr);
                startupLog(L"desktop presentation unavailable " + std::to_wstring(unsigned(error.code())));
            }
        }
        const bool bottomTarget = desktopPlayback.handle()!=nullptr;
        const auto visible = [](bool value) {
            return value ? xaml::Visibility::Visible : xaml::Visibility::Collapsed;
        };
        nav.Visibility(visible(rules.sidebarVisible));
        nowHost.Visibility(visible(page == L"now"));
        updateTitleInsets();
        fitTitleMenus(acceptedClient ? width : titlebarSurface.ActualWidth(), bool(acceptedClient));
        if (!keepChrome) titlebarSurface.Visibility(visible(rules.titlebarVisible));
        // Recorded library identity is centred in48DIP; playback identity uses32.
        // The title overlays the upper navigation area; the search/heading rows
        // keep their existing origins instead of being shifted down16DIP.
        const double identityHeight = page == L"now" ? 32. : 48.;
        titlebarSurface.Height(identityHeight);
        backButton.Height(std::min(40., identityHeight));
        titlebarSurface.RequestedTheme(rules.blackPresentation ? xaml::ElementTheme::Dark
                                                               : xaml::ElementTheme::Default);
        const bool composedTransport = pictureInXaml && videoPage;
        const bool wantOverlay = !compact && page == L"now" && !fullscreenOverlayFailed &&
            (composedTransport || (options.experimentalFullscreenOverlay && full));
        if (wantOverlay && !fullscreenOverlay.active()) {
            try {
                const media::presentation::OverlayStageTrace trace = options.framingDiagnostics.empty()
                    ? nullptr : +[](wchar_t const* marker) { startupLog(marker); };
                fullscreenOverlay.open(appWindow.Id(), root, footer,
                                       composedTransport || options.experimentalFullscreenAlpha, trace);
            } catch (winrt::hresult_error const &error) {
                fullscreenOverlayFailed = true;
                startupLog(L"experimental-fullscreen-overlay-unavailable " +
                           std::to_wstring(unsigned(error.code())));
            }
        } else if (!wantOverlay && fullscreenOverlay.active())
            fullscreenOverlay.close();
        // Unsupported renderers stay between the root's title and footer rows.
        // A ready composition surface can extend behind both rows.
        const bool fullPicture = pictureInXaml && videoPage;
        controls::Grid::SetRow(nowHost, fullPicture ? 0 : 1);
        controls::Grid::SetRowSpan(nowHost, fullPicture ? 3 : 1);
        root.RowDefinitions().GetAt(0).Height({rules.titlebarVisible ? 32. : 0., xaml::GridUnitType::Pixel});
        root.RowDefinitions().GetAt(2).Height(
            {fullscreenOverlay.active() ? 0. : rules.footerHeight, xaml::GridUnitType::Pixel});
        footer.RequestedTheme(rules.blackPresentation ? xaml::ElementTheme::Dark
                                                      : xaml::ElementTheme::Default);
        applyTransportGeometry(rules);
        const bool inlineVideo = !videoPage && rules.artworkVisible && presentation.videoSelected;
        if (composed) composed->place(fullPicture && !bottomTarget ? nowHost :
                                      pictureInXaml && inlineVideo ? artworkHost : nullptr);
        const auto matte = bottomTarget ? nullptr : playbackMatte;
        if (nowHost.Background()!=matte) nowHost.Background(matte);
        nowArtwork.Opacity(pictureInXaml ? 0. : 1.);
        const auto slot = videoPage ? nowHost.as<xaml::FrameworkElement>()
                        : inlineVideo ? nowArtwork.as<xaml::FrameworkElement>() : nullptr;
        if (videoAnchor != slot) {
            if (videoAnchor && pendingVideoArrange.value)
                videoAnchor.LayoutUpdated(std::exchange(pendingVideoArrange,{}));
            videoAnchor = slot;
            lastPlacedAnchor=nullptr;
            positionedVideo = false;
            videoBounds = {};
            refreshVideoVisibility();
            if (slot) root.InvalidateArrange();
        }
        // The preview input window handles mouse clicks; the renderer only
        // draws here. Restore the renderer's native input in the large view.
        if (bool(IsWindowEnabled(video)) == inlineVideo)
            EnableWindow(video, !inlineVideo);
        updateFullscreenButton(full);
        if(transportMiniIcon!=compact) {
            miniButton.Content(referenceIcons.make(compact?media::ui::ReferenceIcon::exitMini:media::ui::ReferenceIcon::mini,16));
            xaml::Automation::AutomationProperties::SetName(miniButton,compact?L"Exit mini player":L"Mini player");
            transportMiniIcon=compact;
        }
        if (!resizeOnly) {
            root.Background(rules.blackPresentation && !bottomTarget ? brush(20, 20, 20) : nullptr);
            surfaceColours();
        }
        if (!sizeChange) positionedVideo = false;
        if (videoAnchor && currentIsVideo && player.backend() && (!positionedVideo || !videoPage))
            positionAfterVideoArrange();
        // The identity strip fades with the playback controls. Native caption
        // buttons belong to AppWindow and deliberately remain outside this
        // animation; hiding these visuals never reallocates the video rows.
        if(!keepChrome && page==L"now" && footer.XamlRoot()) attachTransportAnimation();
        syncDesktopTimeline();
        if (home || composedPlayback) appliedResizeLayout = rules;
    }
    void attachTransportAnimation() {
        transportAnimation.attach(footer, titlebarSurface);
    }
    void updateTitleInsets() {
        if (closing || closePending || !titlebarSurface || !root.XamlRoot()) return;
        auto app = window.AppWindow();
        const auto bar = app ? app.TitleBar() : nullptr;
        const double scale = root.XamlRoot().RasterizationScale();
        if (!bar || scale <= 0) return;
        const xaml::Thickness insets{full ? 0. : bar.LeftInset() / scale, 0,
                                     full ? 0. : bar.RightInset() / scale, 0};
        if (titlebarSurface.Padding()!=insets) titlebarSurface.Padding(insets);
    }
    void beginWindowGeometry(bool sizing) {
        const bool entered = !std::exchange(editingWindowGeometry,true);
        const bool startSizing = sizing && !std::exchange(sizingWindowGeometry,true);
        if (!entered && !startSizing) return;
        if (closing || closePending || !videoPage || !root.XamlRoot()) return;
        if (entered) {
            // A flyout can own a separate site even when the footer itself is
            // inside the playback root. Close it before the system moves its anchor.
            dismissTitleMenus();
            dismissPlaybackTooltips();
            for (const auto& button : {moreButton, muteButton, languageButton}) {
                if (auto flyout=button ? button.Flyout() : nullptr; flyout && flyout.IsOpen()) flyout.Hide();
            }
        }
        if (entered) applyTransportTransition(transportVisibility.reset(GetTickCount64()),false);
    }
    void finishWindowGeometry() {
        if (!std::exchange(editingWindowGeometry,false)) return;
        sizingWindowGeometry=false;
        if (closing || closePending) return;
        positionVideo(true);
        if (pictureInXaml) transportActivity();
    }
    void watchTransportPopup(controls::Primitives::FlyoutBase const& popup) {
        popup.ShouldConstrainToRootBounds(false);
        const auto id=++nextOverlayId;auto weak=weak_from_this();
        popup.Opening([weak,id](auto const&,auto const&){if(auto ui=weak.lock()){
            ui->transportOverlays.insert(id);ui->updateTransportAnimation();}});
        popup.Closed([weak,id](auto const&,auto const&){if(auto ui=weak.lock()){
            ui->transportOverlays.erase(id);
            ui->updateTransportAnimation();ui->transportActivity();}});
    }
    void resetTransportAnimation() noexcept {
        transportVisibility.reset(GetTickCount64()); transportAnimation.detach();
        if (auto timeline=desktopPlayback.timeline()) {
            try {timeline->show(true);} catch (winrt::hresult_error const&) {}
        }
        transportPointer=false; transportCaptured=false; lastPointerValid=false;
    }
    static void closePlaybackTooltip(controls::ToolTip const& tip, controls::Primitives::Popup const& popup) {
        tip.IsOpen(false);
        if (popup.IsOpen()) popup.IsOpen(false);
    }
    void dismissPlaybackTooltips() {
        if (auto xamlRoot=footer ? footer.XamlRoot() : nullptr)
            for (auto popup:mediaui::VisualTreeHelper::GetOpenPopupsForXamlRoot(xamlRoot))
                if (auto tip=popup.Child().try_as<controls::ToolTip>()) closePlaybackTooltip(tip,popup);
    }
    void applyTransportTransition(std::optional<media::presentation::VisibilityTransition> change, bool permitAnimation=true) noexcept {
      try {
        if(!change || !transportAnimation.attached())return;
        if(change->dismissTooltips) dismissPlaybackTooltips();
        auto weak=weak_from_this();
        const bool animate=permitAnimation && titleSettings && titleSettings.AnimationsEnabled();
        if (auto timeline=desktopPlayback.timeline())
            timeline->show(change->effect!=media::presentation::VisibilityEffect::hide,
                           animate ? change->durationMs : 0);
        if(!transportAnimation.apply(*change,[weak](std::uint64_t id){
            if (auto ui=weak.lock(); ui && !ui->closing)
                ui->transportVisibility.complete(id,GetTickCount64());
        },animate)) {
            startupLog(L"transport-animation-error stage="+std::wstring(transportAnimation.lastStage())+L" hr="+std::to_wstring(transportAnimation.lastError()));
            transportVisibility.reset(GetTickCount64()); transportAnimation.cancel();
        }
      } catch(...) {transportVisibility.reset(GetTickCount64());transportAnimation.cancel();}
    }
    void transportActivity() {
        if(transportTestOverride)return;
        if(transportAnimation.attached())applyTransportTransition(transportVisibility.activity(GetTickCount64()));
    }
    void updateTransportAnimation() noexcept {
      try {
        if(!transportAnimation.attached()||transportTestOverride)return;
        if(!window || !window.AppWindow() || !window.AppWindow().IsVisible()) {
            transportVisibility.reset(GetTickCount64()); transportAnimation.cancel(); return;
        }
        media::presentation::TransportVisibilityInputs inputs;
        inputs.enabled=page==L"now"&&!compact;
        inputs.hostEligible=inputs.enabled&&currentIsVideo&&window.AppWindow().IsVisible()&&
            state.status==media::Status::playing&&!closing&&!closePending;
        inputs.paused=state.status==media::Status::paused;
        inputs.pointerOverTransport=transportPointer;
        // The Slider handles pointer events itself and can be dragged outside the footer.
        inputs.pointerCaptured=transportCaptured || timelinePressed || editingWindowGeometry || switchingPresenter;
        inputs.modalOpen=modalDepth>0; inputs.overlayOpen=!transportOverlays.empty();
        if(footer.XamlRoot()) {
            auto focused=xaml::Input::FocusManager::GetFocusedElement(footer.XamlRoot()).try_as<xaml::DependencyObject>();
            auto control=focused.try_as<controls::Control>();
            // Opening a file gives Play programmatic focus for the space key.
            // Only real keyboard navigation pins the controls open.
            bool keyboard=control&&control.FocusState()==xaml::FocusState::Keyboard;
            for(auto current=focused;keyboard&&current;current=mediaui::VisualTreeHelper::GetParent(current))
                if(current==footer||current==titlebarSurface){inputs.keyboardFocusWithin=true;break;}
            for(auto popup:mediaui::VisualTreeHelper::GetOpenPopupsForXamlRoot(footer.XamlRoot())) {
                if(!popup.IsOpen()) continue;
                if(auto tip=popup.Child().try_as<controls::ToolTip>()) {
                    if(editingWindowGeometry || switchingPresenter) closePlaybackTooltip(tip,popup);
                    else inputs.tooltipsOpen=true;
                } else inputs.overlayOpen=true;
            }
        }
        const auto now=GetTickCount64();
        POINT pointer{};
        if(GetCursorPos(&pointer)) {
            auto target=WindowFromPoint(pointer);const bool own=target==hwnd||IsChild(hwnd,target);
            POINT clientPoint=pointer; RECT client{};
            if(own&&ScreenToClient(hwnd,&clientPoint)&&GetClientRect(hwnd,&client)) {
                const double scale=root.XamlRoot()?root.XamlRoot().RasterizationScale():1.;
                const auto height=media::presentation::layout(presentationState(),transportLayoutWidth()).footerHeight*scale;
                const double titleHeight=titlebarSurface.Visibility()==xaml::Visibility::Visible
                    ? titlebarSurface.ActualHeight()*scale:0.;
                inputs.pointerOverTransport=inputs.pointerOverTransport||clientPoint.y>=client.bottom-height||
                    (titleHeight>0&&clientPoint.y>=0&&clientPoint.y<titleHeight);
            }
            applyTransportTransition(transportVisibility.update(inputs,now));
            if(own&&lastPointerValid&&(pointer.x!=lastPointer.x||pointer.y!=lastPointer.y))transportActivity();
            lastPointer=pointer; lastPointerValid=true;
        } else { inputs.hostEligible=false; applyTransportTransition(transportVisibility.update(inputs,now)); }
        applyTransportTransition(transportVisibility.tick(now));
      } catch(...) {transportVisibility.reset(GetTickCount64());transportAnimation.cancel();}
    }
    void surfaceColours() {
        if (!root)
            return;
        bool light = root.ActualTheme() == xaml::ElementTheme::Light;
        namespace style = media::ui::reference_transport;
        const auto layer = style::detail::color(style::colors(light ? style::Theme::light : style::Theme::dark).librarySurface);
        auto appWindow = !closing && !closePending && window ? window.AppWindow() : nullptr;
        if (appWindow) {
            const bool contrast = accessibilitySettings.HighContrast();
            // Native erases precede XAML composition. Use the library surface over the
            // solid Mica fallback for the few pixels waiting for the real backdrop.
            const int base = light ? 243 : 32;
            const auto composite = [&](int channel) { return (channel * layer.A + base * (255 - layer.A) + 127) / 255; };
            libraryEraseColor = contrast ? GetSysColor(COLOR_WINDOW)
                : RGB(composite(layer.R), composite(layer.G), composite(layer.B));
            const bool lightInk = !light || media::presentation::layout(presentationState(),transportLayoutWidth()).blackPresentation;
            const int palette = contrast ? 2 : int(lightInk);
            if (palette != captionPaletteKey) {
                media::ui::reference_titlebar::applyButtonColors(appWindow.TitleBar(), lightInk, contrast);
                // Let DWM follow the system's dark policy if a native frame is needed.
                const BOOL nativeDark = lightInk && !contrast;
                DwmSetWindowAttribute(hwnd,DWMWA_USE_IMMERSIVE_DARK_MODE,&nativeDark,sizeof(nativeDark));
                captionPaletteKey = palette;
            }
        }
        if (body) body.Background(nullptr);
        if (bodyLayerBrush) bodyLayerBrush.Color(layer);
        if (headerBackdrop) {
            headerBackdrop.Background(bodyLayerBrush);
            headerBackdrop.Visibility(page == L"now" ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
        }
        updateTransportPalette();
        if (notice)
            notice.Foreground(media::presentation::layout(presentationState(),transportLayoutWidth()).blackPresentation
                                  ? brush(225, 225, 225)
                              : light ? brush(90, 90, 90)
                                      : brush(210, 210, 210));
        for (auto const &card : themeCards) {
            card.Background(light ? brush(255, 255, 255, 179) : brush(255, 255, 255, 13));
            card.BorderBrush(light ? brush(0, 0, 0, 15) : brush(0, 0, 0, 25));
            card.BorderThickness({1});
        }
        for (const auto& entry : settingsSeparators)
            entry.BorderBrush(light ? brush(0, 0, 0, 15) : brush(0, 0, 0, 25));
        for (const auto& row : settingsRows) {
            // Expanding a Settings row changes its chevron/content, not its
            // accent selection colour. Keep public ToggleButton focus/keys.
            auto resources = row.toggle.Resources();
            for (const auto* suffix : {L"", L"PointerOver", L"Pressed", L"Disabled", L"Checked", L"CheckedPointerOver", L"CheckedPressed", L"CheckedDisabled"}) {
                const std::wstring state(suffix);
                const bool hover = state.find(L"PointerOver") != std::wstring::npos;
                const bool pressed = state.find(L"Pressed") != std::wstring::npos;
                resources.Insert(winrt::box_value(L"ToggleButtonBackground" + state), light
                    ? brush(0, 0, 0, hover ? 9 : pressed ? 6 : 0)
                    : brush(255, 255, 255, hover ? 15 : pressed ? 10 : 0));
                resources.Insert(winrt::box_value(L"ToggleButtonForeground" + state), light ? brush(0, 0, 0, 228) : brush(255, 255, 255));
                resources.Insert(winrt::box_value(L"ToggleButtonBorderBrush" + state), brush(0, 0, 0, 0));
            }
        }
        try {
            fullscreenOverlay.refreshExperimentalAlphaBrush(desktopTimelineVisible);
        } catch (winrt::hresult_error const &error) {
            fullscreenOverlay.hide();
            fullscreenOverlayFailed = true;
            startupLog(L"experimental-fullscreen-alpha-refresh-failed " +
                       std::to_wstring(unsigned(error.code())));
            auto weak = weak_from_this();
            root.DispatcherQueue().TryEnqueue([weak] {
                if (auto self = weak.lock(); self && !self->closing && !self->closePending) {
                    self->applyPresentation();
                    self->positionVideo();
                }
            });
        }
    }
    template<typename Change>
    bool changePresenter(Change change) {
        namespace windowing=winrt::Microsoft::UI::Windowing;
        if (switchingPresenter || closing || closePending || !window) return false;
        const auto app=window.AppWindow();
        if (!app) return false;
        const auto previous=app.Presenter();
        if (!previous) return false;
        const bool hidden=!app.IsVisible(), oldFull=full, oldCompact=compact, oldMaximized=restoreMaximized;
        const RECT oldBounds=restoredBounds;
        {
            switchingPresenter=true;
            struct Reset {bool& flag; ~Reset(){flag=false;}} reset{switchingPresenter};
            try {
                // A tooltip popup can already be closing when its owner is clicked.
                try { dismissPlaybackTooltips(); } catch (winrt::hresult_error const&) {}
                change(app);
                if (hidden) app.Hide();
                return true;
            } catch (winrt::hresult_error const&) {
                full=oldFull; compact=oldCompact; restoreMaximized=oldMaximized; restoredBounds=oldBounds;
                if (closing || closePending || !IsWindow(hwnd)) return false;
                try {
                    if (app.Presenter()!=previous) app.SetPresenter(previous);
                    if (hidden) app.Hide();
                } catch (winrt::hresult_error const&) {
                    if (closing || closePending || !IsWindow(hwnd)) return false;
                    const auto current=window.AppWindow();
                    if (auto accepted=current ? current.Presenter() : nullptr) {
                        full=accepted.Kind()==windowing::AppWindowPresenterKind::FullScreen;
                        compact=accepted.Kind()==windowing::AppWindowPresenterKind::CompactOverlay;
                    }
                }
                try {
                    if (!full) restoreFloatingFrame(app);
                } catch (winrt::hresult_error const &error) {
                    startupLog(L"floating caption restoration failed " + std::to_wstring(unsigned(error.code())));
                }
            }
        }
        if (root && root.XamlRoot()) {applyPresentation(); positionVideo();}
        notify(L"The window mode could not be changed.");
        return false;
    }
    void setFullscreenCaption(winrt::Microsoft::UI::Windowing::AppWindow const& app, bool hide) {
        namespace windowing = winrt::Microsoft::UI::Windowing;
        try {
            if (!windowing::AppWindowTitleBar::IsCustomizationSupported()) return;
            const auto caption = app.TitleBar();
            if (!caption || !caption.ExtendsContentIntoTitleBar()) return;
            const auto height = hide ? windowing::TitleBarHeightOption::Collapsed
                                     : windowing::TitleBarHeightOption::Standard;
            if (caption.PreferredHeightOption()!=height) caption.PreferredHeightOption(height);
            if (options.chromeSmoke)
                startupLog(L"fullscreen native caption hide=" + std::to_wstring(hide) +
                           L" option=" + std::to_wstring(int(caption.PreferredHeightOption())) +
                           L" heightPx=" + std::to_wstring(caption.Height()));
        } catch (winrt::hresult_error const& error) {
            if (options.chromeSmoke)
                startupLog(L"fullscreen native caption request failed " + std::to_wstring(unsigned(error.code())));
        }
    }
    void restoreFloatingFrame(winrt::Microsoft::UI::Windowing::AppWindow const& app) {
        if (auto timeline=desktopPlayback.timeline()) timeline->finishFullscreen();
        if (fullscreenReturnFrame) {
            const auto& frame = *fullscreenReturnFrame;
            if (app.Presenter() == frame.presenter) frame.restore();
            fullscreenReturnFrame.reset();
        }
        if (!window.ExtendsContentIntoTitleBar()) window.ExtendsContentIntoTitleBar(true);
        setFullscreenCaption(app, false);
    }
    void updateFullscreenButton(bool entering) {
        if (transportFullIcon==entering || !fullscreenButton) return;
        fullscreenButton.Content(referenceIcons.make(entering ? media::ui::ReferenceIcon::exitFullscreen
                                                              : media::ui::ReferenceIcon::fullscreen,16));
        xaml::Automation::AutomationProperties::SetName(fullscreenButton,entering ? L"Exit fullscreen" : L"Fullscreen");
        transportFullIcon=entering;
    }
    void changeFullscreenWindow(winrt::Microsoft::UI::Windowing::AppWindow const& app, bool enter) {
        namespace windowing = winrt::Microsoft::UI::Windowing;
        updateFullscreenButton(enter);
        if (enter) {
            setFullscreenCaption(app, true);
            if (auto floating = app.Presenter().try_as<windowing::OverlappedPresenter>()) {
                const bool maximized = floating.State() == windowing::OverlappedPresenterState::Maximized;
                fullscreenReturnFrame = FloatingFrame{floating, floating.HasBorder(), floating.HasTitleBar(), floating.IsResizable(), !maximized};
                if (!maximized) {
                    // Remove the floating caption before it reaches the monitor.
                    if (fullscreenReturnFrame->resizable) floating.IsResizable(false);
                    if (fullscreenReturnFrame->border || fullscreenReturnFrame->title)
                        floating.SetBorderAndTitleBar(false, false);
                }
            }
            app.SetPresenter(windowing::AppWindowPresenterKind::FullScreen);
        } else {
            window.ExtendsContentIntoTitleBar(true);
            const auto floating = fullscreenReturnFrame ? fullscreenReturnFrame->presenter : nullptr;
            if (floating) {
                fullscreenReturnFrame->restore();
                app.SetPresenter(floating);
            } else app.SetPresenter(windowing::AppWindowPresenterKind::Default);
            restoreFloatingFrame(app);
        }
    }
    void setCompact(bool value) {
        namespace windowing=winrt::Microsoft::UI::Windowing;
        if (value==compact) return;
        if (!changePresenter([&](windowing::AppWindow const& app) {
            if (value) {
                if (full) {
                    changeFullscreenWindow(app, false);
                    full=false;
                }
                winrt::check_bool(GetWindowRect(hwnd,&restoredBounds));
                auto presenter=app.Presenter().try_as<windowing::OverlappedPresenter>();
                restoreMaximized=presenter && presenter.State()==windowing::OverlappedPresenterState::Maximized;
                app.SetPresenter(windowing::AppWindowPresenterKind::CompactOverlay);
            } else {
                app.SetPresenter(windowing::AppWindowPresenterKind::Default);
                restoreWindowPin();
                app.MoveAndResize({restoredBounds.left,restoredBounds.top,
                                   restoredBounds.right-restoredBounds.left,restoredBounds.bottom-restoredBounds.top});
                if (restoreMaximized)
                    if (auto presenter=app.Presenter().try_as<windowing::OverlappedPresenter>()) presenter.Maximize();
            }
            compact=value;
        })) return;
        showPage(L"now");
        positionVideo();
    }
    winrt::fire_and_forget changeAfterTitleCommit(bool entering) {
        const auto weak=weak_from_this();
        const auto request=++fullscreenIntent;
        std::weak_ptr<media::presentation::FullscreenTitleTransition> activeTitle;
        std::weak_ptr<media::presentation::FullscreenCommandsTransition> activeCommands;
        std::uint64_t generation{};
        std::uint64_t commandsGeneration{};
        winrt::Windows::Foundation::IAsyncAction commit{nullptr};
        try {
            RECT client{};
            MONITORINFO monitor{};
            monitor.cbSize=sizeof(monitor);
            if (desktopPlayback.handle() && GetClientRect(hwnd,&client) &&
                GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)) {
                if (entering) floatingPlaybackClient={client.right,client.bottom};
                SIZE screen{monitor.rcMonitor.right-monitor.rcMonitor.left,monitor.rcMonitor.bottom-monitor.rcMonitor.top};
                try {
                    auto title=desktopPlayback.fullscreenTitle(window.AppWindow().Id(),titlebarHost,titlebarSurface);
                    generation=title->begin(floatingPlaybackClient,screen,static_cast<float>(titlebarSurface.Height()),GetDpiForWindow(hwnd)/96.f);
                    activeTitle=title;
                    desktopPlayback.commitGeometry();
                } catch (winrt::hresult_error const&) {}
            }
            if (generation && !entering) titlebarSurface.Visibility(xaml::Visibility::Visible);
            else if (!generation && entering) titlebarSurface.Visibility(xaml::Visibility::Collapsed);
            updateFullscreenButton(entering);
            root.UpdateLayout();
            fullscreenButton.UpdateLayout();
            if (generation && desktopTimelineVisible && fullscreenOverlay.active() &&
                !accessibilitySettings.HighContrast() && transportBar) {
                const SIZE from{client.right,client.bottom};
                const SIZE to=entering ? SIZE{monitor.rcMonitor.right-monitor.rcMonitor.left,
                                             monitor.rcMonitor.bottom-monitor.rcMonitor.top} : floatingPlaybackClient;
                const float scale=GetDpiForWindow(hwnd)/96.f;
                if (scale>0.f && from.cx>=1000*scale && to.cx>=1000*scale) {
                    try {
                        auto current=presentationState();
                        current.clientHeight=from.cy/scale;
                        auto next=current;
                        next.window=entering ? media::presentation::WindowMode::fullscreen
                                             : media::presentation::WindowMode::normal;
                        next.clientHeight=to.cy/scale;
                        auto commands=desktopPlayback.fullscreenCommands(window.AppWindow().Id(),transportBar,
                            {nowButton,centerControls,rightControls});
                        commandsGeneration=commands->begin(footer,from,to,scale,
                            media::presentation::layout(current,from.cx/scale),
                            media::presentation::layout(next,to.cx/scale));
                        if (commandsGeneration) {
                            activeCommands=commands;
                            desktopPlayback.commitGeometry();
                        }
                    } catch (winrt::hresult_error const&) {
                        if (auto commands=activeCommands.lock()) commands->finish(commandsGeneration);
                    }
                }
            }
            commit=xaml::Hosting::ElementCompositionPreview::GetElementVisual(root).Compositor().RequestCommitAsync();
            pendingFullscreenChange=commit;
            co_await commit;
        } catch (winrt::hresult_error const&) {
            // The ordinary presenter path also works without an explicit commit.
        }
        auto self=weak.lock();
        if (!self || self->closing || self->closePending || self->fullscreenIntent!=request ||
            self->pendingFullscreenChange!=commit) co_return;
        self->pendingFullscreenChange=nullptr;
        if (self->compact || self->full==entering || !self->videoPage) {
            self->desktopPlayback.cancelFullscreenTransitions();
            self->applyPresentation();
            co_return;
        }
        self->toggleFullscreenPresenter();
        if (!activeTitle.expired() || !activeCommands.expired()) {
            try {
                auto compositor=xaml::Hosting::ElementCompositionPreview::GetElementVisual(self->root).Compositor();
                self.reset();
                co_await compositor.RequestCommitAsync();
                // Leave the native copy in place until XAML has submitted its
                // original menu again. The two surfaces commit independently.
                if (auto title=activeTitle.lock()) title->restoreOriginal(generation);
                if (auto commands=activeCommands.lock()) commands->restoreOriginal(commandsGeneration);
                co_await compositor.RequestCommitAsync();
            } catch (winrt::hresult_error const&) {}
            if (auto title=activeTitle.lock()) title->finish(generation);
            if (auto commands=activeCommands.lock()) commands->finish(commandsGeneration);
        }
    }
    void toggleFull() {
        if (pendingFullscreenChange) {
            ++fullscreenIntent;
            pendingFullscreenChange=nullptr;
            desktopPlayback.cancelFullscreenTransitions();
            applyPresentation();
            return;
        }
        if (!compact && videoPage && pictureInXaml && titlebarSurface &&
            window && window.AppWindow() && window.AppWindow().IsVisible()) {
            changeAfterTitleCommit(!full);
            return;
        }
        toggleFullscreenPresenter();
    }
    void toggleFullscreenPresenter() {
        namespace windowing=winrt::Microsoft::UI::Windowing;
        if (compact) setCompact(false);
        if (compact || !changePresenter([&](windowing::AppWindow const& app) {
            std::optional<SIZE> nextClient;
            if (auto viewport=nativePlaybackViewport(); viewport && pictureInXaml && videoPage) {
                const auto client=viewport->client;
                MONITORINFO monitor{};
                monitor.cbSize=sizeof(monitor);
                if (!full) {
                    floatingPlaybackClient={client.right,client.bottom};
                    if (GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)) {
                        nextClient=SIZE{monitor.rcMonitor.right-monitor.rcMonitor.left,
                                        monitor.rcMonitor.bottom-monitor.rcMonitor.top};
                        if (auto timeline=desktopPlayback.timeline();
                            timeline && desktopTimelineVisible && !IsZoomed(hwnd)) {
                            auto view=presentationState();
                            view.window=media::presentation::WindowMode::fullscreen;
                            timeline->prepareFullscreen(float(client.right),float(client.bottom),
                                float(nextClient->cx),float(nextClient->cy),media::presentation::layout(view));
                            syncDesktopTimeline(viewport);
                            desktopPlayback.commitGeometry();
                        }
                    }
                } else if (floatingPlaybackClient.cx>0 && floatingPlaybackClient.cy>0) {
                    nextClient=floatingPlaybackClient;
                }
            }
            // Caption and frame changes can synchronously resize the owner
            // before the presenter reaches its destination. Keep the last
            // valid footer through these intermediate sizes.
            presenterPlaybackClient=nextClient;
            struct ClearPresenterClient {
                std::optional<SIZE>& client;
                ~ClearPresenterClient() {client.reset();}
            } clearPresenterClient{presenterPlaybackClient};
            full = !full;
            if (transportAnimation.attached())
                applyTransportTransition(transportVisibility.reset(GetTickCount64()), false);
            changeFullscreenWindow(app, full);
            if (!full) restoreWindowPin();
            presenterPlaybackClient.reset();
            applyPresentation();
        })) return;
        positionVideo();
        if (auto backend=player.backend(); backend && !pictureInXaml && positionedVideo)
            backend->presentationGeometryChanged(true);
    }
    void styleAccent(controls::Control const& control,bool split) {
        if(!split) {
            try { control.Style(xaml::Application::Current().Resources().Lookup(winrt::box_value(L"AccentButtonStyle")).as<xaml::Style>()); }
            catch (...) {} // Local state resources still provide a usable action.
        }
        if(accentPalette) accentPalette->install(control,split);
        accentControls.push_back({control,split});
    }
    void applyAccent() {
        const bool light = root.ActualTheme()==xaml::ElementTheme::Light;
        liveAccent.select(useSystemAccent);
        accentPalette = std::make_unique<media::ui::reference_accent::Palette>(light,useSystemAccent);
        for(const auto& item:accentControls) accentPalette->install(item.control,item.split);
    }
    void selectAccent(bool system) {
        useSystemAccent = system;
        applyAccent();
        transportPaletteKey = -1;
        surfaceColours();
        std::error_code ec;
        fs::create_directories(store.root / L"userdata", ec);
        std::ofstream preference(store.root / L"userdata" / L"accent.txt");
        preference << (system ? 1 : 0);
    }
    void updateTransportPalette() {
        if (!playButton || !footer) return;
        namespace style = media::ui::reference_transport;
        const bool black = media::presentation::layout(presentationState(),transportLayoutWidth()).blackPresentation;
        const bool light = !black && root.ActualTheme() == xaml::ElementTheme::Light;
        const bool highContrast = accessibilitySettings.HighContrast();
        const int key = (light ? 1 : 0) | (useSystemAccent ? 2 : 0) | (compact ? 4 : 0) | (highContrast ? 8 : 0);
        if (key != transportPaletteKey) {
            if (highContrast) {
                for (auto control : {shuffleButton, previousButton, skipBackButton, playButton,
                                     skipForwardButton, nextButton, repeatButton, muteButton,
                                     fullscreenButton, miniButton, moreButton, languageButton})
                    if (control) style::Brushes::clearPalette(control);
                transportBrushes.reset();
            } else {
                transportBrushes = std::make_unique<style::Brushes>(light ? style::Theme::light : style::Theme::dark,
                    useSystemAccent ? style::Accent::system : style::Accent::zest);
                for (auto control : {shuffleButton, previousButton, skipBackButton, skipForwardButton,
                                     nextButton, repeatButton, muteButton, fullscreenButton, miniButton, moreButton, languageButton})
                    if (control) transportBrushes->install(control, style::ButtonRole::command);
                transportBrushes->install(playButton, compact ? style::ButtonRole::compactPlay : style::ButtonRole::play);
            }
            transportPaletteKey = key;
        }
        if (transportBrushes) {
            footer.Background(transportBrushes->surface(black));
            if (titlebarSurface) titlebarSurface.Background(videoPage && presentedVideoSource ? transportBrushes->surface(true) : nullptr);
            footer.BorderBrush(transportBrushes->surfaceBorder());
            footer.BorderThickness({0, 1, 0, 0});
        } else {
            footer.ClearValue(controls::Panel::BackgroundProperty());
            footer.ClearValue(controls::Grid::BorderBrushProperty());
            if (titlebarSurface) titlebarSurface.Background(videoPage && presentedVideoSource
                ? media::presentation::experimentalOverlayTransportBrush(footer) : nullptr);
        }
    }
#include "../probes/layout_smoke.inl"
    void addFolder(bool audio) {
        auto paths = withModalPicker([&] {return pickFiles(hwnd,true);});
        for (auto const &folder : paths) store.addFolder(audio, folder);
        if (!paths.empty() && scanBusy) scanAgain=true;
        store.save();
        if (page == L"settings") showPage(page);
        else refresh();
    }
    void chooseOpen() {
        auto paths = withModalPicker([&] {return pickFiles(hwnd);});
        openSelection(std::move(paths));
    }
    void cancelFolderOpen() {
        if (auto pending=std::exchange(folderOpenCancel,{})) pending->store(true);
    }
    void openSelection(std::vector<std::wstring> files) {
        if (files.empty()) return;
        cancelFolderOpen();
        auto first = files.front();
        startQueuedMedia(std::move(first), true, std::move(files), 0);
    }
    void open(std::wstring path) {
        cancelFolderOpen();
        startQueuedMedia(std::move(path), true, {}, std::nullopt);
    }
    void startQueuedMedia(std::wstring path, bool focusTransport, std::vector<std::wstring> replacement,
                          std::optional<size_t> slot) {
        if (closing || closePending) return;
        endTimeline(false);
        std::wstring error;
        const auto ext = media::lower(fs::path(path).extension().wstring());
        if (ext == L".m3u" || ext == L".m3u8") {
            replacement.clear();
            if (!media::readPlaylist(path, replacement, error)) {
                notify(error);
                return;
            }
            path = replacement.front();
            slot = 0;
        } else if (!slot) {
            auto entry = std::find(store.queue.begin(), store.queue.end(), path);
            if (entry == store.queue.end()) {
                replacement = {path};
                slot = 0;
            } else {
                slot = size_t(entry - store.queue.begin());
            }
        }
        if (!changeVideoTarget(store.backend, path, [&]{return player.open(path, video, hwnd, store.backend, error);})) {
            notify(error);
            return;
        }
        dismissTitleMenus();
        const bool replaced = !replacement.empty();
        if (path != current) bookmarks.clear();
        if (replaced) store.queue = std::move(replacement);
        queueIndex = *slot;
        clearAb();
        state.status = media::Status::opening;
        state.position = state.duration = 0;
        pendingSeekIntent.reset();
        SetTimer(hwnd, playbackTimer, 250, nullptr);
        current = path;
        ++openedSource;
        sourceInspected = false;
        currentIsVideo = !media::audioFile(path);
        if (store.rememberRecent) store.remember(path);
        else if (replaced) store.save();
        player.volume(store.volume);
        if (options.playbackSmoke)
            player.mute(true);
        nowTitle.Text(mediaCaption(path));
        nowArtwork.Tag(nullptr);
        nowArtwork.Source(nullptr);
        if (!currentIsVideo) queueThumbnail(path, nowArtwork);
        showPage(L"now");
        notify(L"Opening…");
        if (focusTransport) {
            auto focusWeak = weak_from_this();
            const auto focusGeneration = player.generation();
            root.DispatcherQueue().TryEnqueue([focusWeak, focusGeneration] {
                if (auto self = focusWeak.lock(); self && !self->closing && !self->closePending &&
                    self->player.generation() == focusGeneration && self->page == L"now" &&
                    !self->modalDepth &&
                    IsWindowVisible(self->hwnd) && !IsIconic(self->hwnd) &&
                    GetForegroundWindow() == self->hwnd)
                    startupLog(self->playButton.Focus(xaml::FocusState::Programmatic)
                                   ? L"accepted-open-focus-granted"
                                   : L"accepted-open-focus-not-granted");
            });
        }
    }
    void openAt(size_t index, bool focusTransport = true, bool automatic = false) {
        if (index >= store.queue.size()) return;
        if (!automatic) cancelFolderOpen();
        startQueuedMedia(store.queue[index], focusTransport, {}, index);
    }
    media::commands::Context commandContext() const noexcept {
        media::commands::Context context;
        context.blocked = closing || closePending;
        context.failed = state.status == media::Status::error;
        context.hasBackend = player.backend() != nullptr;
        context.restoring = player.restoring();
        context.steadyPlayback = state.status == media::Status::playing || state.status == media::Status::paused;
        context.queueSize = store.queue.size();
        context.generation = player.generation();
        context.position = pendingSeekIntent.intent(seekAckContext(GetTickCount64())).value_or(state.position);
        context.duration = state.duration;
        context.volume = store.volume;
        context.muted = pendingMuteIntent.intent(player.generation(), context.failed, GetTickCount64())
                            .value_or(state.muted);
        return context;
    }
    media::commands::Plan command(media::commands::Request const &request) {
        if(timelinePressed) endTimeline(true);
        return media::commands::dispatch(*this, request);
    }
    media::SeekAcknowledgementContext seekAckContext(ULONGLONG now) const noexcept {
        return player.seekContext(now, closing || closePending);
    }
    void cancelAbRestart() { if(abRestart.cancel()) abRepeat.clear(); }
    void clearAb() { abRestart.cancel(); abRepeat.clear(); }
    media::AbRestartContext abRestartContext(std::uint64_t now) const {
        return {player.generation(),now,player.backend()!=nullptr,abRepeat.active(),
            state.status==media::Status::error,closing||closePending,player.restoring(),
            state.status==media::Status::playing,state.status==media::Status::paused,
            state.status==media::Status::ended,state.status==media::Status::stopped,
            state.duration,std::nullopt}; // Native seekability is not exposed by this adapter.
    }
    void beginTimeline() {
        if (timelinePressed || closing || closePending || !player.backend() || state.duration<=0) return;
        timelinePressed=true;
        timelineGeneration=player.generation();
        lastPreviewAt=0;
        frameClockGeneration.reset();
        cancelAbRestart();
        updateTransportAnimation();
    }
    bool sendTimelineTarget(bool final=false) {
        KillTimer(hwnd,scrubTimer);
        if (!timelineTarget || !timelineDirty || timelineGeneration!=player.generation() ||
            closing || closePending || !player.backend()) return false;
        lastPreviewAt=GetTickCount64();
        timelineDirty=false;
        if (player.restoring()) {player.seek(*timelineTarget);return true;}
        return player.backend()->scrub(*timelineTarget,final);
    }
    void previewTimeline(double value) {
        if (!timelinePressed || !std::isfinite(value) || state.duration<=0) return;
        if (timelineGeneration!=player.generation()) { endTimeline(false); return; }
        timelineTarget=std::clamp(value,0.,state.duration);
        timelineDirty=true;
        elapsed.Text(clockText(*timelineTarget));
        remaining.Text(clockText(media::presentation::remainingSeconds(*timelineTarget,state.duration)));
        syncDesktopTimeline();
        const auto since=GetTickCount64()-lastPreviewAt;
        constexpr UINT previewInterval=60;
        if (since>=previewInterval) sendTimelineTarget();
        else SetTimer(hwnd,scrubTimer,UINT(previewInterval-since),nullptr);
    }
    void endTimeline(bool commit) {
        if (!timelinePressed) return;
        timelinePressed=false;
        KillTimer(hwnd,scrubTimer);
        if (commit && timelineTarget && timelineGeneration==player.generation() &&
            !closing && !closePending && player.backend() && state.duration>0) {
            timelineTarget=std::clamp(seekBar.Value(),0.,state.duration);
            lastSeek=GetTickCount64();
            timelineDirty=true;
            if(sendTimelineTarget(true))
                (void)pendingSeekIntent.request(*timelineTarget,state.duration,seekAckContext(lastSeek));
            else {
                pendingSeekIntent.reset();
                lastSeek=0;
                notify(L"The player could not accept this seek.");
            }
            SetTimer(hwnd,playbackTimer,250,nullptr);
            postPlaybackPoll();
        }
        timelineTarget.reset();
        timelineDirty=false;
        updateTransportAnimation();
    }
    void seek(double seconds,bool abInternal=false) {
        frameClockGeneration.reset();
        if(!abInternal)cancelAbRestart();
        if (closing || closePending || !player.backend() || state.status == media::Status::error ||
            !std::isfinite(seconds))
            return;
        lastSeek = GetTickCount64();
        // Ended/stopped seeks retain the existing backend path without a
        // convergence intent. Active unknown-duration seeks use the same watch.
        SetTimer(hwnd, playbackTimer, 250, nullptr);
        player.seek(seconds);
        postPlaybackPoll();
    }
    void volume(int value) {
        store.volume = std::clamp(value, 0, 100);
        pendingVolumeIntent.request(store.volume, player.generation(), GetTickCount64());
        player.volume(store.volume);
        SetTimer(hwnd, playbackTimer, 250, nullptr);
    }
    void mute(bool value) {
        pendingMuteIntent.request(value, player.generation(), GetTickCount64());
        player.mute(value);
        SetTimer(hwnd, playbackTimer, 250, nullptr);
    }
    void rate(double value) {
        player.rate(value);
    }
    void stop() { cancelFolderOpen(); clearAb(); pendingSeekIntent.reset(); player.stop(); }
    void togglePlay() {
        cancelAbRestart();
        if (!player.backend()) {
            if (!store.queue.empty())
                open(store.queue.front());
            else
                chooseOpen();
            return;
        }
        if (state.status == media::Status::playing)
            player.pause();
        else
            player.play();
    }
    void markAb(bool end,std::uint64_t generation) {
        if(generation!=player.generation()||!skipReady())return;
        cancelAbRestart();
        const auto position=pendingSeekIntent.intent(seekAckContext(GetTickCount64())).value_or(state.position);
        const bool accepted=end?abRepeat.setB(position,state.duration,generation):abRepeat.setA(position,state.duration,generation);
        notify(accepted?(end?L"A-B repeat on":L"A set. Choose B to repeat."):L"Choose B after A within this file.");
    }
    void toggleShuffle() {
        shuffle = !shuffle;
        shuffleButton.Content(referenceIcons.make(shuffle?L"MTCShuffleOnCommandGlyph":L"MTCShuffleOffCommandGlyph",16));
        if (shuffle)
            shuffleButton.Foreground(brush(255, 142, 56));
        else
            shuffleButton.ClearValue(controls::Control::ForegroundProperty());
        xaml::Automation::AutomationProperties::SetName(shuffleButton,
                                                        shuffle ? L"Shuffle on" : L"Shuffle off");
    }
    void cycleRepeat() {
        repeatMode = (repeatMode + 1) % 3;
        repeatButton.Content(referenceIcons.make(repeatMode==0?L"MTCRepeatOffGlyph":repeatMode==2?L"MTCRepeatOneGlyph":L"MTCRepeatAllGlyph",16));
        if (repeatMode)
            repeatButton.Foreground(brush(255, 142, 56));
        else
            repeatButton.ClearValue(controls::Control::ForegroundProperty());
        xaml::Automation::AutomationProperties::SetName(repeatButton, repeatMode == 0   ? L"Repeat off"
                                                                      : repeatMode == 1 ? L"Repeat all"
                                                                                        : L"Repeat one");
    }
    bool skipReady() const noexcept {
        return player.backend() && !player.restoring() && !closing && !closePending &&
               (state.status == media::Status::playing || state.status == media::Status::paused);
    }
    void skip(media::presentation::SkipCommand command) {
        this->command({command == media::presentation::SkipCommand::back10
                           ? CommandId::back10 : CommandId::forward30});
    }
    void adjacent(int delta) {
        const auto position = pendingSeekIntent.intent(seekAckContext(GetTickCount64())).value_or(state.position);
        if (delta < 0 && position > 3 && player.backend()) {
            seek(0);
            return;
        }
        advance(delta, false);
    }
    void advance(int delta, bool automatic) {
        if (store.queue.empty())
            return;
        const auto from = std::min(queueIndex, store.queue.size() - 1);
        if (automatic && repeatMode == 2) {
            openAt(from, false, true);
            return;
        }
        ptrdiff_t index = ptrdiff_t(from);
        if (shuffle && store.queue.size() > 1) {
            std::uniform_int_distribution<size_t> distribution(0, store.queue.size() - 2);
            auto selected = distribution(random);
            if (selected >= size_t(index))
                ++selected;
            index = ptrdiff_t(selected);
        } else {
            index += delta;
            if (index >= ptrdiff_t(store.queue.size())) {
                if (repeatMode == 1)
                    index = 0;
                else
                    return;
            }
            if (index < 0) {
                if (repeatMode == 1)
                    index = ptrdiff_t(store.queue.size()) - 1;
                else
                    index = 0;
            }
        }
        openAt(size_t(index), false, automatic);
    }
    void openUrl() {
        auto value = withModalPicker([&] {return media::chooseMediaUrl(hwnd,root.ActualTheme()==xaml::ElementTheme::Dark);});
        if (!value.empty()) openSelection({std::move(value)});
    }
    void openFolder() {
        auto folders = withModalPicker([&] {return pickFiles(hwnd,true);});
        openPickedFolders(std::move(folders));
    }
    void openPickedFolders(std::vector<std::wstring> folders) {
        if (folders.empty() || closing || closePending)
            return;
        if (folderOpenCancel) {
            notify(L"Please wait for the current folder scan to finish.");
            return;
        }
        auto weak = weak_from_this();
        auto dispatcher = root.DispatcherQueue();
        auto cancelled = std::make_shared<std::atomic_bool>(false);
        folderOpenCancel = cancelled;
        notify(L"Opening folder…");
        auto enumerate = [weak, dispatcher, cancelled, folders = std::move(folders)] {
            std::vector<std::wstring> files;
            try {
                for (auto const &folder : folders) {
                    if (cancelled->load() || files.size() >= 5000) break;
                    std::error_code ec;
                    for (auto it = fs::directory_iterator(folder,
                                                          fs::directory_options::skip_permission_denied, ec);
                         !ec && it != fs::directory_iterator(); it.increment(ec)) {
                        if (cancelled->load() || files.size() >= 5000) break;
                        if (it->is_regular_file(ec) && media::mediaFile(it->path()))
                            files.push_back(it->path().wstring());
                    }
                }
                if (!cancelled->load()) std::sort(files.begin(), files.end());
            } catch (...) {
                files.clear();
            }
            try {
                dispatcher.TryEnqueue([weak, cancelled, files = std::move(files)]() mutable {
                    auto s=weak.lock();
                    if (!s || s->folderOpenCancel!=cancelled) return;
                    s->folderOpenCancel.reset();
                    if (s->closing || s->closePending || cancelled->load()) return;
                    if (files.empty()) s->notify(L"This folder contains no supported media files.");
                    else s->openSelection(std::move(files));
                });
            } catch (winrt::hresult_error const&) {
                // The dispatcher can disconnect when the owning window closes.
            }
        };
        try {
            std::thread(std::move(enumerate)).detach();
        } catch (std::system_error const&) {
            folderOpenCancel.reset();
            notify(L"The folder scan could not start.");
        }
    }
    void snapshot() {
        if (!player.backend() || !player.backend()->capabilities().videoSnapshot ||
            state.status == media::Status::error)
            return;
        auto generation = player.generation();
        auto path = withModalPicker([&] {return saveSnapshotPath(hwnd);});
        if (path.empty() || closing || closePending || generation != player.generation())
            return;
        auto backend = player.backend();
        if (!backend || !backend->snapshot(path)) {
            notify(L"The snapshot could not be captured.");
            return;
        }
        pendingSnapshot = path;
        snapshotDeadline = GetTickCount64() + 5000;
        notify(L"Capturing snapshot…");
        SetTimer(hwnd, playbackTimer, 250, nullptr);
    }
    void launchTools(bool vlc) {
        cancelAbRestart();
        if (state.status == media::Status::playing)
            player.pause();
        auto exe = rootPath / L"runtimes" / (vlc ? L"vlc-x64" : L"mpc-hc-x64") /
                   (vlc ? L"vlc.exe" : L"mpc-hc64.exe");
        auto settings = store.root / L"userdata" / L"tools" / (vlc ? L"vlc" : L"mpc");
        std::error_code ec;
        fs::create_directories(settings / L"roaming", ec);
        fs::create_directories(settings / L"local", ec);
        auto environment = toolEnvironment(settings / L"roaming", settings / L"local");
        std::wstring command =
            L"\"" + exe.wstring() + L"\" " +
            (vlc ? L"--no-one-instance --no-qt-privacy-ask --no-qt-updates-notif --config \"" +
                       (settings / L"vlc.conf").wstring() + L"\""
                 : L"/new");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESHOWWINDOW;
        startup.wShowWindow = SW_SHOWNORMAL;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT,
                            environment.data(), exe.parent_path().c_str(), &startup, &process)) {
            notify(L"The original player tools could not be opened.");
            return;
        }
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
    bool stepFrame() {
        auto backend = player.backend();
        if (!backend || !backend->capabilities().frameStep || !currentIsVideo ||
            (state.status != media::Status::paused && state.status != media::Status::playing))
            return false;
        cancelAbRestart();
        pendingSeekIntent.reset();
        frameClockGeneration = player.generation();
        // Both backends submit frame advance asynchronously. A first, stale
        // paused snapshot must not disarm the only wakeup that can read the
        // newly displayed time. Each press renews this bounded observation.
        frameObservationUntil = GetTickCount64() + 2000;
        backend->nextFrame();
        SetTimer(hwnd, playbackTimer, 250, nullptr);
        postPlaybackPoll();
        return true;
    }
    bool key(unsigned value, xaml::XamlRoot focusRoot = nullptr, bool wasKeyDown = false) {
        if (closing || closePending || modalDepth)
            return false;
        if (titleMenuOpen()) return false;
        const bool control = GetKeyState(VK_CONTROL) < 0, alt = GetKeyState(VK_MENU) < 0;
        if (control && !alt && GetKeyState(VK_SHIFT)>=0 && (value=='G' || value=='T')) {
            auto focused=xaml::Input::FocusManager::GetFocusedElement(focusRoot?focusRoot:root.XamlRoot());
            for (auto element=focused.try_as<xaml::DependencyObject>();element;element=mediaui::VisualTreeHelper::GetParent(element))
                if (element.try_as<controls::TextBox>() || element.try_as<controls::RichEditBox>() ||
                    element.try_as<controls::PasswordBox>()) return false;
            return showGoToTime(player.generation());
        }
        if (control && value == 'O') {
            chooseOpen();
            return true;
        }
        if (control && value == 'L') {
            if (languageSlot.visible() && languageButton.IsEnabled())
                languageMenu.ShowAt(languageButton);
            return true;
        }
        if (control && value == 'U') {
            openUrl();
            return true;
        }
        if (control && value == VK_RETURN) {
            if (!wasKeyDown) setCompact(!compact);
            return true;
        }
        if (value == VK_F11) {
            if (!wasKeyDown) toggleFull();
            return true;
        }
        if (value == VK_ESCAPE && (full || pendingFullscreenChange)) {
            if (!wasKeyDown && !(full && pendingFullscreenChange)) toggleFull();
            return true;
        }
        if (value == VK_ESCAPE && compact) {
            setCompact(false);
            return true;
        }
        if (control || alt)
            return false;
        auto focus = xaml::Input::FocusManager::GetFocusedElement(focusRoot ? focusRoot : root.XamlRoot());
        if (focus && (focus.try_as<controls::TextBox>() || focus.try_as<controls::PasswordBox>() ||
                      focus.try_as<controls::RichEditBox>() || focus.try_as<controls::ComboBox>() ||
                      focus.try_as<controls::Slider>() || keyboardOnTitleMenu(focus)))
            return false;
        bool handled = true;
        if (value == VK_SPACE)
            handled = bool(command({CommandId::playPause}));
        else if (state.status == media::Status::error)
            return false;
        else if (value == 'M')
            handled = bool(command({CommandId::toggleMute}));
        else if (value == 'E' && videoPage)
            handled = stepFrame();
        else if (value == VK_LEFT && player.backend())
            seek(pendingSeekIntent.intent(seekAckContext(GetTickCount64())).value_or(state.position) - 5);
        else if (value == VK_RIGHT && player.backend())
            seek(pendingSeekIntent.intent(seekAckContext(GetTickCount64())).value_or(state.position) + 5);
        else
            handled = false;
        if (handled)
            postPlaybackPoll();
        return handled;
    }
#include "playlist_commands.inl"
    void refreshVideoVisibility() {
        if (!video || !IsWindow(video))
            return;
        const bool visible = !pictureInXaml && positionedVideo && !IsIconic(hwnd) && media::presentation::videoVisible(
            bool(videoAnchor), player.backend() != nullptr, !currentIsVideo,
            state.status == media::Status::error, closing || closePending);
        if (bool(GetWindowLongPtrW(video, GWL_STYLE) & WS_VISIBLE) != visible) {
            ShowWindow(video, visible ? SW_SHOWNA : SW_HIDE);
            // The independent DWM publication must follow a paused native host
            // immediately when a XAML modal opens or closes.
            if (auto b=player.backend();b && std::wstring_view(b->id())==L"mpc") {
                RECT bounds{};
                if (GetClientRect(video,&bounds)) b->resize(bounds.right,bounds.bottom);
            }
        }
        if (visible && !videoPage && !modalDepth && IsWindowEnabled(hwnd) && IsWindowVisible(hwnd))
            previewInput.place(video);
        else
            previewInput.hide();
    }
    void positionFullscreenOverlay(double scale, RECT client, bool videoMoved = false) noexcept {
        if (!fullscreenOverlay.active())
            return;
        if (modalDepth) {
            fullscreenOverlay.hide();
            return;
        }
        try {
            auto viewport = presentationState();
            viewport.clientHeight = client.bottom / scale;
            const auto layout = media::presentation::layout(viewport,client.right / scale);
            fullscreenOverlay.place(client.right, client.bottom, scale,
                                    layout.footerHeight,
                                    !closing && !closePending && !IsIconic(hwnd) && IsWindowVisible(hwnd),
                                    videoMoved, [&] { applyTransportGeometry(layout); });
        } catch (winrt::hresult_error const &error) {
            // Leave the prototype hidden and return to the working root
            // allocation on the next dispatcher turn, outside native sizing.
            fullscreenOverlay.hide();
            fullscreenOverlayFailed = true;
            startupLog(L"experimental-fullscreen-overlay-placement-failed " +
                       std::to_wstring(unsigned(error.code())));
            auto weak = weak_from_this();
            root.DispatcherQueue().TryEnqueue([weak] {
                if (auto self = weak.lock(); self && !self->closing && !self->closePending) {
                    self->applyPresentation();
                    self->positionVideo();
                }
            });
        }
    }
    std::optional<media::presentation::PixelRect> appliedVideoBounds() const noexcept {
        RECT actual{};
        if (!video || !IsWindow(video) || !GetWindowRect(video, &actual))
            return {};
        SetLastError(ERROR_SUCCESS);
        if (!MapWindowPoints(HWND_DESKTOP, hwnd, reinterpret_cast<POINT *>(&actual), 2) &&
            GetLastError() != ERROR_SUCCESS)
            return {};
        return media::presentation::PixelRect{actual.left, actual.top, actual.right, actual.bottom};
    }
    void recordVideoPlacement(media::presentation::DipRect anchor, double scale, RECT client,
                              media::presentation::VideoPlacement const &placement,
                              std::optional<media::presentation::PixelRect> actual,
                              char const *result, DWORD error = ERROR_SUCCESS) noexcept {
        // Opt-in and change-only; never collect media paths or enable this for
        // resource/performance acceptance. Limit each process to 512 records.
        if (options.framingDiagnostics.empty() || framingRecordCount >= 512)
            return;
        try {
            std::ostringstream data;
            auto number = [&](double value) {
                if (std::isfinite(value)) data << value;
                else data << "null";
            };
            auto rect = [&](std::optional<media::presentation::PixelRect> value) {
                if (!value) { data << "null"; return; }
                data << '[' << value->left << ',' << value->top << ',' << value->right << ','
                     << value->bottom << ']';
            };
            data << "\"scope\":\"native-host-not-renderer-destination\",\"generation\":"
                 << player.generation() << ",\"backend\":"
                 << std::quoted(media::utf8(player.backend() ? player.backend()->id() : L"none"))
                 << ",\"mode\":\"" << (compact ? "compact" : full ? "fullscreen" : "normal")
                 << "\",\"experimentalFullscreenOverlay\":"
                 << (fullscreenOverlay.active() ? "true" : "false")
                 << ",\"clientPx\":[" << client.left << ',' << client.top << ',' << client.right
                 << ',' << client.bottom << "],\"anchorDip\":[";
            number(anchor.x); data << ','; number(anchor.y); data << ',';
            number(anchor.width); data << ','; number(anchor.height);
            data << "],\"rasterScale\":"; number(scale);
            data << ",\"requestedPx\":"; rect(placement.requested);
            data << ",\"appliedPx\":"; rect(actual);
            data << ",\"mapping\":\"" << media::presentation::placementStatusName(placement.status)
                 << "\",\"result\":" << std::quoted(result) << ",\"win32Error\":" << error
                 << ",\"placementReady\":" << (positionedVideo ? "true" : "false")
                 << ",\"visible\":" << (IsWindowVisible(video) ? "true" : "false");
            const auto payload = data.str();
            if (payload == lastFramingRecord)
                return;
            std::error_code ec;
            if (!options.framingDiagnostics.parent_path().empty())
                fs::create_directories(options.framingDiagnostics.parent_path(), ec);
            std::ofstream log(options.framingDiagnostics, std::ios::app);
            if (!log)
                return;
            log << "{\"schemaVersion\":1,\"pid\":" << GetCurrentProcessId()
                << ",\"tickMs\":" << GetTickCount64() << ",\"sequence\":" << ++framingRecordCount
                << ',' << payload << ",\"recordLimit\":512}" << '\n';
            lastFramingRecord = payload;
        } catch (...) {
            // Diagnostics cannot change ordinary playback or teardown.
        }
    }
    bool retainResizeFrame(bool sizeChange) const {
        RECT client{},surface{};
        return (sizeChange || editingWindowGeometry) && !closing && !closePending &&
            !modalDepth && player.backend() && currentIsVideo && state.status!=media::Status::error &&
            state.status!=media::Status::stopped && videoAnchor && lastPlacedAnchor==videoAnchor &&
            lastPlacedGeneration==player.generation() && videoAnchor.Visibility()==xaml::Visibility::Visible &&
            IsWindowVisible(video) && !IsIconic(hwnd) && GetClientRect(hwnd,&client) && !IsRectEmpty(&client) &&
            GetClientRect(video,&surface) && !IsRectEmpty(&surface);
    }
    void syncDesktopTimeline(std::optional<PlaybackViewport> viewport = {}) {
        if (!seekBar || !progressSurface || !hwnd) return;
        auto timeline=desktopPlayback.timeline();
        if (!viewport) viewport=nativePlaybackViewport();
        if (viewport && defersPlaybackPlacement(*viewport)) return;
        bool visible=timeline && videoPage && !compact && fullscreenOverlay.active() && !closing && !closePending &&
            !modalDepth && seekBar.IsEnabled() &&
            transportBrushes && (!titleSettings || titleSettings.TextScaleFactor()==1) && viewport.has_value();
        if (visible) {
            auto view=presentationState();
            const auto dimensions=viewport->dips();
            view.clientHeight=dimensions.Height;
            const auto rules=media::presentation::layout(view,dimensions.Width);
            visible=rules.progressVisible && dimensions.Width>2*(rules.timelineInset+rules.clockColumnWidth)+80;
            if (visible) try {
                const float left=static_cast<float>(progressSurface.ColumnDefinitions().GetAt(0).Width().Value);
                timeline->layout(rules,float(viewport->scale),left);
                const double maximum=seekBar.Maximum();
                timeline->values(elapsed.Text(),remaining.Text(),maximum>0 ? seekBar.Value()/maximum : 0.);
                timeline->accent(liveAccent.primary(false).Color());
                timeline->hover(timelinePointerOver,timelinePressed);
                timeline->keyboardFocus(seekBar.FocusState()==xaml::FocusState::Keyboard);
            } catch (winrt::hresult_error const& failure) {
                startupLog(L"desktop-timeline-fallback "+std::to_wstring(unsigned(failure.code())));
                desktopPlayback.dropTimeline();
                timeline=nullptr;
                visible=false;
            }
        }
        if (timeline) timeline->enable(visible);
        if (visible!=desktopTimelineVisible) {
            desktopTimelineVisible=visible;
            progressSurface.Opacity(visible?0.:1.);
            fullscreenOverlay.refreshExperimentalAlphaBrush(visible);
        }
    }
    void positionVideo(bool sizeChange = false) {
        if (applyingPresentation) return;
        if (pictureInXaml) {
            const auto viewport=nativePlaybackViewport();
            if (viewport) {
                if (defersPlaybackPlacement(*viewport)) return;
                if (fullscreenOverlay.active()) positionFullscreenOverlay(viewport->scale,viewport->client);
            }
            syncDesktopTimeline(viewport);
            return;
        }
        placeVideoSurface(sizeChange);
    }
    void placeVideoSurface(bool sizeChange) {
        if (!video || !videoAnchor || !videoAnchor.XamlRoot() || videoAnchor.XamlRoot()!=root.XamlRoot() ||
            closing || closePending) {
            if (retainResizeFrame(sizeChange)) return;
            positionedVideo = false;
            fullscreenOverlay.hide();
            refreshVideoVisibility();
            return;
        }
        const double scale = root.XamlRoot().RasterizationScale();
        RECT client{};
        const BOOL clientRead = GetClientRect(hwnd, &client);
        const auto clientError = clientRead ? ERROR_SUCCESS : GetLastError();
        const auto point=videoAnchor.TransformToVisual(root).TransformPoint({0,0});
        const media::presentation::DipRect anchor{point.X,point.Y,videoAnchor.ActualWidth(),videoAnchor.ActualHeight()};
        const auto placement=media::presentation::videoPlacement(anchor,scale,client.right,client.bottom);
        if (!clientRead || !placement.ready()) {
            if (anchor.width>0 && anchor.height>0 && retainResizeFrame(sizeChange)) {
                recordVideoPlacement(anchor,scale,client,placement,appliedVideoBounds(),"live-resize-retained");
                return;
            }
            positionedVideo = false;
            videoBounds = {};
            refreshVideoVisibility();
            positionFullscreenOverlay(scale, client);
            recordVideoPlacement(anchor, scale, client, placement, appliedVideoBounds(),
                                 clientRead ? "invalid-layout-hidden" : "client-read-failed", clientError);
            return;
        }
        const auto requested = *placement.requested;
        const RECT bounds{requested.left, requested.top, requested.right, requested.bottom};
        auto actual = appliedVideoBounds();
        if (positionedVideo && EqualRect(&bounds, &videoBounds) &&
            media::presentation::appliedVideoPlacement(placement, actual)) {
            refreshVideoVisibility();
            positionFullscreenOverlay(scale, client);
            recordVideoPlacement(anchor, scale, client, placement, actual, "unchanged");
            return;
        }
        const bool canRetain=retainResizeFrame(sizeChange);
        const BOOL moved = SetWindowPos(video, HWND_TOP, bounds.left, bounds.top, requested.width(),
                                         requested.height(), SWP_NOACTIVATE);
        const auto moveError = moved ? ERROR_SUCCESS : GetLastError();
        actual = appliedVideoBounds();
        positionedVideo = moved && media::presentation::appliedVideoPlacement(placement, actual);
        if (!positionedVideo && canRetain) {
            positionedVideo=true;
            // A later successful readback still has to resize the backend.
            // Leave that validation to the next layout or scheduled bounds check.
            videoBounds={};
            recordVideoPlacement(anchor,scale,client,placement,actual,"live-resize-readback-retained",moveError);
            return;
        }
        videoBounds = positionedVideo ? bounds : RECT{};
        if (positionedVideo) {
            lastPlacedAnchor=videoAnchor;
            lastPlacedGeneration=player.generation();
            if (auto backend = player.backend())
                backend->resize(requested.width(), requested.height());
        }
        refreshVideoVisibility();
        positionFullscreenOverlay(scale, client, moved);
        recordVideoPlacement(anchor, scale, client, placement, actual,
                             !moved ? "native-move-failed" : positionedVideo ? "applied" : "readback-mismatch-hidden",
                             moveError);
    }
    void postPlaybackPoll() {
        // IPC replies and commands can arrive in batches. They update the backend
        // immediately; one posted UI refresh can consume the whole batch.
        if (hwnd && !playbackPollPosted && !closing)
            playbackPollPosted = PostMessageW(hwnd, requestPoll, 0, 0) != FALSE;
    }
    void tick() {
        if (closing) return;
        discardStaleNavigation();
        if (modalDepth) {transportVisibility.reset(GetTickCount64());transportAnimation.cancel();}
        // Input modality does not suspend the media clock, projected picture, or EOF processing.
        if (closePending) {
            state = player.poll();
            if (!player.backend()) {
                closePending = false;
                shutdown();
                window.Close();
            }
            return;
        }
        auto previous = state;
        media::SeekAcknowledgementObservation seekObservation{};
        state = player.poll(&seekObservation);
        applyNavigationReply();
        const bool composedReady = presentationState().videoSelected && composed && composed->update();
        const bool changedTarget = std::exchange(pictureInXaml, composedReady) != composedReady;
        if (changedTarget || presentedVideoSource != presentationState().videoSelected)
            applyPresentation();
        if (changedTarget) {
            positionVideo(true);
            refreshVideoVisibility();
            if (pictureInXaml) {
                auto host = videoPage ? nowHost : artworkHost;
                // The new panel can still measure 0 x 0 after insertion into a
                // loaded Grid. Finish this initial layout on the adoption turn.
                if (host && host.IsLoaded() && composed->panel().XamlRoot() == host.XamlRoot())
                    host.UpdateLayout();
                if (options.playbackSmoke && videoPage && !smokeFirstAdoptedPictureFit.has_value())
                    smokeFirstAdoptedPictureFit = composedPictureFits(host);
            }
            if (!options.framingDiagnostics.empty())
                startupLog(pictureInXaml ? L"renderer-presented-to-xaml" : L"renderer-returned-to-hwnd");
        }
        if (state.status == media::Status::playing && previous.status == media::Status::paused)
            frameClockGeneration.reset();
        updateTransportAnimation();
        const auto now = GetTickCount64();
        const bool failed = state.status == media::Status::error;
        pendingMuteIntent.observe(state.muted, player.generation(), failed, now);
        pendingVolumeIntent.observe(state.volume, player.generation(), failed, now);
        const auto seekContext = seekAckContext(now);
        const bool seekWaiting = pendingSeekIntent.waiting(seekContext);
        if(timelinePressed && (timelineGeneration!=player.generation() || failed || !player.backend())) endTimeline(false);
        const double displayPosition = timelineTarget.value_or(pendingSeekIntent.intent(seekContext).value_or(state.position));
        const bool wasRestartPending=abRestart.pending();
        const auto restartUpdate=abRestart.observe(abRestartContext(now),state.position,seekWaiting);
        if(restartUpdate.seekTarget)seek(*restartUpdate.seekTarget,true);
        bool restartFailedAtEnd=restartUpdate.observation==media::AbRestartObservation::expired &&
            state.status==media::Status::ended;
        if(restartUpdate.observation==media::AbRestartObservation::cancelled ||
            restartUpdate.observation==media::AbRestartObservation::expired) abRepeat.clear();
        const bool holdRestart=wasRestartPending||abRestart.pending();
        std::optional<double> loopTarget;
        if(!holdRestart && !timelinePressed)loopTarget=abRepeat.update(player.generation(),state.position,state.duration,
            state.status==media::Status::playing,state.status==media::Status::paused,state.status==media::Status::ended,
            failed||!player.backend()||player.restoring()||state.status==media::Status::stopped,seekWaiting,now);
        if(loopTarget) {
            if(state.status==media::Status::ended) {
                if(abRestart.request(*loopTarget,abRepeat.end(),abRestartContext(now))) {
                    player.play();SetTimer(hwnd,playbackTimer,250,nullptr);
                } else {abRepeat.clear();restartFailedAtEnd=true;}
            } else seek(*loopTarget,true);
        }
        refreshVideoVisibility();
        {
            const bool previousUpdating=std::exchange(updating,true);
            struct Restore {bool& flag;bool old;~Restore(){flag=old;}} restore{updating,previousUpdating};
            if (!timelinePressed && (seekWaiting || seekObservation == media::SeekAcknowledgementObservation::acknowledged ||
                seekObservation == media::SeekAcknowledgementObservation::expired ||
                seekObservation == media::SeekAcknowledgementObservation::cancelled || now - lastSeek > 700)) {
                const double duration = std::max(1., state.duration);
                if (seekBar.Maximum() != duration)
                    seekBar.Maximum(duration);
                seekBar.Value(std::clamp(displayPosition, 0., duration));
            }
            seekBar.IsEnabled(state.duration > 0 && !failed);
            const bool hasMedia = !current.empty() || !store.queue.empty();
            playButton.IsEnabled(hasMedia && bool(media::commands::resolve({CommandId::playPause}, commandContext())));
            shuffleButton.IsEnabled(hasMedia);
            fullscreenButton.IsEnabled(currentIsVideo);
            miniButton.IsEnabled(!current.empty());
            languageButton.IsEnabled(currentIsVideo && !failed);
            const auto currentLayout = media::presentation::layout(presentationState(), root.ActualWidth());
            const bool languageVisible = currentLayout.volumeVisible && currentIsVideo;
            languageSlot.show(languageVisible, moreButton);
            previousButton.IsEnabled(bool(media::commands::resolve({CommandId::previous}, commandContext())));
            nextButton.IsEnabled(bool(media::commands::resolve({CommandId::next}, commandContext())));
            const bool canSkip =
                media::presentation::skipTarget(state.position, state.duration,
                                                media::presentation::SkipCommand::back10, skipReady())
                    .has_value();
            skipBackButton.IsEnabled(canSkip);
            skipForwardButton.IsEnabled(canSkip);
            muteButton.IsEnabled(!failed);
            volumeBar.IsEnabled(!failed);
            auto positionText = clockText(displayPosition),
                 durationText = clockText(media::presentation::remainingSeconds(displayPosition, state.duration));
            const bool preciseClock = state.status == media::Status::paused && frameClockGeneration == player.generation();
            if (preciseClock)
                positionText = media::presentation::frameClockText(state.position);
            const auto clockWidth = currentLayout.clockColumnWidth;
            auto elapsedColumn = progressSurface.ColumnDefinitions().GetAt(0);
            const auto wantedWidth = preciseClock ? std::max(clockWidth, 82.) : clockWidth;
            if (elapsedColumn.Width().Value != wantedWidth) elapsedColumn.Width({wantedWidth, xaml::GridUnitType::Pixel});
            if (elapsed.Text() != positionText)
                elapsed.Text(positionText);
            if (remaining.Text() != durationText)
                remaining.Text(durationText);
            syncDesktopTimeline();
            const auto volumeFeedback = pendingVolumeIntent.intent(player.generation(), failed, now).value_or(state.volume);
            const auto muteFeedback = pendingMuteIntent.intent(player.generation(), failed, now).value_or(state.muted);
            volumeComponent->synchronize(volumeFeedback, muteFeedback, !failed);
            const auto muteIcon = muteFeedback ? L"\xE74F" : L"\xE767";
            if (muteGlyph.Glyph() != muteIcon)
                muteGlyph.Glyph(muteIcon);
            if ((state.status == media::Status::playing) != (previous.status == media::Status::playing)) {
                const bool playing = state.status == media::Status::playing;
                playSymbol.Visibility(playing ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
                pauseSymbol.Visibility(playing ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
                xaml::Automation::AutomationProperties::SetName(
                    playButton, state.status == media::Status::playing ? L"Pause" : L"Play");
            }
        }
        if (state.status == media::Status::error) {
            notify(state.error);
        } else if (state.status != lastStatus) {
            if (state.status == media::Status::playing)
                notify(L"");
            else if (state.status == media::Status::opening)
                notify(L"Opening…");
        }
        lastStatus = state.status;
        if (!timelinePressed && (!loopTarget || restartFailedAtEnd) && (!holdRestart || restartFailedAtEnd) &&
            !abRestart.pending() && !options.resourceReplay && state.status == media::Status::ended &&
            (previous.status != media::Status::ended || restartFailedAtEnd) &&
            !(options.featureSmoke && smokePhase == 25) && (!options.playbackSmoke || options.featureSmoke)) {
            advance(1, true);
            return;
        }
        if (!pendingSnapshot.empty()) {
            std::error_code ec;
            if (fs::is_regular_file(pendingSnapshot, ec) && fs::file_size(pendingSnapshot, ec) > 100) {
                notify(L"Saved snapshot.");
                pendingSnapshot.clear();
            } else if (now >= snapshotDeadline) {
                notify(L"The snapshot could not be saved.");
                pendingSnapshot.clear();
            }
        }
        const bool stepping = player.backend() && player.backend()->frameStepPending();
        if (options.resourceReplay || state.status == media::Status::playing || state.status == media::Status::opening ||
            player.restoring() || player.retiring() || (options.playbackSmoke && !smokeAckPolling && !smokeSeekPolicy) ||
            !pendingSnapshot.empty() || seekWaiting || abRestart.pending() ||
            (frameClockGeneration == player.generation() && (now < frameObservationUntil || stepping)) ||
            pendingMuteIntent.waiting(player.generation(), failed, now) ||
            pendingVolumeIntent.waiting(player.generation(), failed, now))
            SetTimer(hwnd, playbackTimer, stepping ? 16 : 250, nullptr);
        else
            KillTimer(hwnd, playbackTimer);
        if (!options.diagnostics.empty() && now - lastDiagnostic >= 1000) {
            lastDiagnostic = now;
            std::ofstream log(options.diagnostics, std::ios::app);
            log << now << '\t' << media::utf8(store.backend) << '\t' << int(state.status) << '\t'
                << state.position << '\t' << state.duration << '\t'
                << (player.backend() ? player.backend()->ownedProcessId() : 0) << '\n';
        }
        if (options.resourceReplay)
            resourceStep(now);
        else if ((options.chromeSmoke || options.frameClockSmoke || options.equalizerSmoke || options.queueSmoke) && options.playbackSmoke) {
            if (!smokePhase && state.status == media::Status::playing && state.position > .25) {
                smokePhase = 1;
                if (options.queueSmoke) queuePlaybackSmoke();
                else if (options.equalizerSmoke) equalizerSmoke();
                else if (options.frameClockSmoke) frameClockSmoke();
                else {
#ifdef MEDIA_TEST_TITLE_MENUS
                    titleMenuSmoke();
#else
                    chromeSmoke();
#endif
                }
            } else if (!smokePhase && (now - smokeStarted > 18000 || failed))
                finishSmoke(false, "video did not start: " + media::utf8(state.error));
        }
        else if (options.playbackSmoke)
            smokeStep(now);
    }
    template<class Start> bool changeVideoTarget(std::wstring const& backend, std::wstring const& path, Start start) {
        const auto previousGeneration = player.generation();
        if (composed) composed->withdraw();
        std::unique_ptr<media::presentation::ComposedVideo> next;
        if (!media::audioFile(path) && (backend == L"vlc" || backend == L"mpc"))
            next = media::presentation::ComposedVideo::create(video);
        const bool accepted = start();
        if (previousGeneration == player.generation()) {
            next.reset();
            if (composed) composed->publish();
        } else {
            const bool detached=std::exchange(pictureInXaml,false);
            if (desktopPlayback.handle()) {
                window.SystemBackdrop(nullptr);
                desktopPlayback.close();
            }
            composed = std::move(next);
            if (detached) {
                applyPresentation();
                positionVideo(true);
                refreshVideoVisibility();
            }
        }
        return accepted;
    }
    bool selectPlaybackBackend(std::wstring const& choice) {
        if (choice == store.backend) return true;
        endTimeline(false);
        std::wstring problem;
        if (player.backend()) {
            if (!changeVideoTarget(choice, current, [&]{return player.switchBackend(choice, problem);})) {
                notify(problem); return false;
            }
        }
        dismissTitleMenus();
        clearAb();
        store.backend = choice; store.save(); postPlaybackPoll(); return true;
    }
#include "../probes/resource_replay_ui.inl"
#include "../probes/playback_smoke.inl"
    void detachWindowCallbacks() noexcept {
        const auto callbackData=reinterpret_cast<DWORD_PTR>(&windowCallbackOwner);
        DWORD_PTR registered{};
        if (hwnd && GetWindowSubclass(hwnd,subclass,1,&registered) && registered==callbackData) {
            KillTimer(hwnd, scrubTimer);
            KillTimer(hwnd, playbackTimer);
            RemoveWindowSubclass(hwnd, subclass, 1);
        }
        if (video && GetWindowSubclass(video,videoSurfaceEvents,1,&registered) && registered==callbackData)
            RemoveWindowSubclass(video, videoSurfaceEvents, 1);
    }
    void shutdown() {
        cancelFolderOpen();
        if (libraryScanCancel) libraryScanCancel->store(true);
        clearAb();
        if (options.smoke)
            startupLog(L"diag shutdown-enter closing=" + std::to_wstring(closing));
        if (closing)
            return;
        dismissTitleMenus();
        resetTransportAnimation();
#ifdef MEDIA_RESOURCE_HANDLE_TRACE
        if(resourceHandleTrace)resourceHandleTrace->finish();
#endif
        endTimeline(false);
        pendingSeekIntent.reset();
        player.shutdown();
        if (player.backend()) {
            closePending = true;
            startupLog(L"shutdown-waits-for-backend");
            return;
        }
        closing = true;
        desktopPlayback.close();
        composed.reset();
        dismissTitleMenus();
        if (auto d=activePlaybackDialog.get()) d.Hide();
        previewInput.close();
        fullscreenOverlay.close();
        if (titleSettings) {
            titleSettings.TextScaleFactorChanged(titleScaleChanged);
            titleSettings=nullptr;
        }
        if (watchedRoot) {
            watchedRoot.Changed(xamlRootChanged);
            watchedRoot = nullptr;
        }
        detachWindowCallbacks();
        store.save();
        if (video && IsWindow(video))
            DestroyWindow(video);
        video = nullptr;
        if (options.smoke)
            startupLog(L"diag shutdown-complete");
    }
    static LRESULT CALLBACK subclass(HWND target, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
        auto self = reinterpret_cast<const std::weak_ptr<Ui> *>(data)->lock();
        std::optional<LRESULT> defaultResult;
        if (msg==WM_NCDESTROY) {
            KillTimer(target, scrubTimer);
            KillTimer(target, playbackTimer);
            RemoveWindowSubclass(target,subclass,id);
            if (self && self->hwnd==target) self->hwnd=nullptr;
            return DefSubclassProc(target,msg,w,l);
        }
        if (!self) return DefSubclassProc(target,msg,w,l);
        try {
            // The presenter can change frame styles while the proposed outer
            // rectangle still spans the monitor, on entry and on return. Keep
            // the whole monitor as client until Windows proposes floating bounds.
            if (msg == WM_NCCALCSIZE && l && target == self->hwnd &&
                (self->full || (self->switchingPresenter && self->fullscreenReturnFrame))) {
                auto& proposed = w ? reinterpret_cast<NCCALCSIZE_PARAMS*>(l)->rgrc[0]
                                   : *reinterpret_cast<RECT*>(l);
                const RECT outer = proposed;
                MONITORINFO monitor{};
                monitor.cbSize=sizeof(monitor);
                if (GetMonitorInfoW(MonitorFromRect(&outer, MONITOR_DEFAULTTONULL), &monitor) &&
                    EqualRect(&outer, &monitor.rcMonitor)) {
                    const RECT previous=w ? reinterpret_cast<NCCALCSIZE_PARAMS*>(l)->rgrc[2] : outer;
                    DefSubclassProc(target, msg, w, l);
                    proposed = outer;
                    const bool extentChanged=previous.right-previous.left!=outer.right-outer.left ||
                                             previous.bottom-previous.top!=outer.bottom-outer.top;
                    // A new monitor-sized client cannot reuse the former
                    // floating crop as its valid Win32 client pixels.
                    return w && self->pictureInXaml && self->switchingPresenter && extentChanged ? WVR_REDRAW : 0;
                }
            }
            if (compositionChanged && msg == compositionChanged) {
                self->postPlaybackPoll();
                return 0;
            }
            // After a presenter switch the native owner can hold focus
            // before either XAML tree receives keyboard input again.
            if (msg == WM_KEYDOWN && (w == VK_F11 || w == VK_ESCAPE) && target == self->hwnd &&
                GetFocus() == target &&
                self->key(static_cast<unsigned>(w), nullptr, (static_cast<ULONG_PTR>(l) & (ULONG_PTR{1} << 30)) != 0))
                return 0;
            if (msg == WM_ERASEBKGND && target == self->hwnd && self->eraseRootBackground(reinterpret_cast<HDC>(w)))
                return 1;
            if (msg == WM_COPYDATA && l) {
                bool handled =
                    self->player.copyData(reinterpret_cast<HWND>(w), *reinterpret_cast<COPYDATASTRUCT *>(l));
                if (handled)
                    self->postPlaybackPoll();
                return handled;
            }
            if ((msg==WM_SETTINGCHANGE || msg==WM_SYSCOLORCHANGE || msg==WM_DWMCOLORIZATIONCOLORCHANGED) &&
                self->footer && self->root && !self->closing && !self->closePending) {
                self->transportPaletteKey=-1;
                self->captionPaletteKey=-1;
                self->applyAccent();
                self->surfaceColours();
            }
            if (msg==WM_TIMER && w==scrubTimer) { self->sendTimelineTarget(); return 0; }
            if ((msg == WM_TIMER && w == playbackTimer) || msg == requestPoll) {
                if (msg == requestPoll)
                    self->playbackPollPosted = false;
                self->tick();
                return 0;
            }
            if (msg==WM_SYSCOMMAND && ((w&0xfff0)==SC_MOVE || (w&0xfff0)==SC_SIZE)) {
                const auto previous=std::exchange(self->systemGeometryCommand,UINT(w&0xfff0));
                defaultResult=DefSubclassProc(target,msg,w,l);
                self->systemGeometryCommand=previous;
                if (!previous && self->editingWindowGeometry) self->finishWindowGeometry();
                return *defaultResult;
            }
            if (msg==WM_ENTERSIZEMOVE) {
                ++self->systemMoveStarts;
                self->beginWindowGeometry(self->systemGeometryCommand==SC_SIZE);
            }
            if (msg==WM_MOVING || msg==WM_SIZING)
                self->beginWindowGeometry(msg==WM_SIZING);
            if (msg==WM_ACTIVATE || msg==WM_EXITSIZEMOVE || msg==WM_SIZE || msg==WM_MOVE || msg==WM_DPICHANGED) {
                defaultResult=DefSubclassProc(target,msg,w,l);
                if (self->closing || self->closePending || !IsWindow(target)) return *defaultResult;
            }
            if (msg==WM_EXITSIZEMOVE) {
                ++self->systemMoveEnds;
                self->finishWindowGeometry();
            }
            if (msg==WM_SIZE && w==SIZE_MINIMIZED) {
                self->videoBounds={};
                if (auto b=self->player.backend(); !self->pictureInXaml && b && std::wstring_view(b->id())==L"vlc") b->resize(0,0);
            } else if (msg==WM_SIZE || msg==WM_DPICHANGED)
                self->positionVideo(true);
            if (msg == WM_COMMAND && l && HIWORD(w) == BN_CLICKED &&
                reinterpret_cast<HWND>(l) == self->previewInput.window()) {
                if (!self->videoPage && !self->modalDepth && IsWindowVisible(self->previewInput.window()))
                    self->openNowPlaying();
                return 0;
            }
            if (msg == WM_MOVE && !self->videoPage && self->positionedVideo)
                self->refreshVideoVisibility();
            if ((msg==WM_SHOWWINDOW || msg==WM_ENABLE) && !w) self->previewInput.hide();
            if (msg == WM_DROPFILES) {
                HDROP drop = reinterpret_cast<HDROP>(w);
                struct FinishDrop { HDROP value; ~FinishDrop() { DragFinish(value); } } finishDrop{drop};
                std::vector<std::wstring> paths;
                for (UINT i = 0, n = DragQueryFileW(drop, 0xffffffff, nullptr, 0); i < n; ++i) {
                    auto len = DragQueryFileW(drop, i, nullptr, 0);
                    std::wstring p(len + 1, 0);
                    DragQueryFileW(drop, i, p.data(), len + 1);
                    p.resize(len);
                    paths.push_back(std::move(p));
                }
                if (!self->closePending) self->openSelection(std::move(paths));
                return 0;
            }
        } catch (...) {
            try {
                self->notify(L"A playback action failed.");
            } catch (...) {
            }
        }
        if (defaultResult) return *defaultResult;
        return DefSubclassProc(target, msg, w, l);
    }
};
struct App : xaml::ApplicationT<App, xaml::Markup::IXamlMetadataProvider> {
    std::shared_ptr<Ui> ui;
    xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider metadata{nullptr};
    xaml::Markup::IXamlType GetXamlType(winrt::Windows::UI::Xaml::Interop::TypeName const &type) {
        if (!metadata)
            metadata = xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider();
        return metadata.GetXamlType(type);
    }
    xaml::Markup::IXamlType GetXamlType(hstring const &name) {
        if (!metadata)
            metadata = xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider();
        return metadata.GetXamlType(name);
    }
    winrt::com_array<xaml::Markup::XmlnsDefinition> GetXmlnsDefinitions() {
        if (!metadata)
            metadata = xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider();
        return metadata.GetXmlnsDefinitions();
    }
    App() {
        UnhandledException([](IInspectable const &, xaml::UnhandledExceptionEventArgs const &error) {
            startupFailed = true;
            startupLog(L"UNHANDLED stage=" + startupStage + L" HRESULT=" +
                       std::to_wstring(unsigned(error.Exception())) + L" message=" +
                       std::wstring(error.Message()));
            error.Handled(true);
            xaml::Application::Current().Exit();
        });
        stage(L"framework-metadata-provider");
        metadata = xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider();
    }
    void OnLaunched(xaml::LaunchActivatedEventArgs const &) {
        stage(L"OnLaunched");
        stage(L"app-resource-initialization");
        stage(L"app-resource-dictionary-construction");
        auto dictionary = xaml::ResourceDictionary();
        stage(L"app-resource-dictionary-setter");
        Resources(dictionary);
        stage(L"xaml-controls-resource-construction");
        auto controlResources = controls::XamlControlsResources();
        stage(L"xaml-controls-resource-merge");
        Resources().MergedDictionaries().Append(controlResources);
        stage(L"app-resources-ready");
        ui = std::make_shared<Ui>(findRoot());
        ui->initialize();
    }
};
} // namespace
#include "app_startup.inl"

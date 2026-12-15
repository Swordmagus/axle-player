#include "vlc_backend.h"
#include "audio_reference.h"
#include "audio_endpoint.h"
#include "local_read_policy.h"
#include "vlc_video_policy.h"
#include <cstdarg>
#include <cstdio>
#include "backend_runtime.h"
#include "disc_input.h"
#include "utf_conversion.h"
#include <vlc/vlc.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

namespace media {
namespace {
std::wstring navigationLabel(const char* text,size_t limit) {
    if (!text || !*text) return {};
    const size_t byteLimit=4*limit;
    const size_t input=navigation::boundedLength(text,byteLimit+1);
    size_t end=std::min(input,byteLimit);
    const bool more=input>end;
    if (more) while(end && (static_cast<unsigned char>(text[end])&0xc0)==0x80) --end;
    wchar_t buffer[navigation::maxLabelUnits*4+1]{};
    if (!end || !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text,static_cast<int>(end),buffer,static_cast<int>(std::size(buffer)-1))) return {};
    return navigation::clippedLabel(buffer,limit,more);
}
std::wstring wide(const char* text) {
    if (!text || !*text) return {};
    int size = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (!size) return L"Unrecognized native error";
    std::wstring result(static_cast<size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, result.data(), size) != size)
        return L"Unrecognized native error";
    result.pop_back();
    return result;
}
bool isLocation(const std::wstring& path) {
    return disc::isPreview(path) || path.find(L"://") != std::wstring::npos || path.starts_with(L"dvd:") ||
        path.starts_with(L"bluray:") || path.starts_with(L"screen:") || path.starts_with(L"dshow:");
}

// VLC3.0.24's GCC emulated-TLS initialization owns a module-global semaphore.
// Repeated unloading of libvlccore recreates it without closing the old one.
// Keep one validated app-local core mapped; players, instances and outputs still
// have their ordinary per-backend lifetime. No plugins or other engines are pinned.
void retainProcessCore(HMODULE core) {
    static std::mutex mutex;
    static HMODULE resident = nullptr;
    std::lock_guard lock(mutex);
    if (resident && resident != core)
        throw std::runtime_error("Only one app-local VLC core may be used per process.");
    if (!resident) {
        HMODULE pinned = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                reinterpret_cast<LPCWSTR>(core), &pinned))
            throw std::runtime_error("Could not retain the app-local VLC core safely.");
        resident = pinned;
    }
}

// Function pointer types come directly from the official LibVLC 3.0.24 headers.
// No copied ABI structures, import libraries, codec wrappers or managed runtime.
struct VlcApi {
    HMODULE core = nullptr, library = nullptr;
    decltype(&::libvlc_dialog_set_callbacks) dialogs = nullptr;
    decltype(&::libvlc_log_set) observe = nullptr;
    decltype(&::libvlc_log_unset) unobserve = nullptr;
    decltype(&::libvlc_video_get_size) dimensions = nullptr;
#define VLC_FUNCTIONS(X) \
    X(libvlc_new) X(libvlc_release) X(libvlc_get_version) X(libvlc_errmsg) \
    X(libvlc_media_new_path) X(libvlc_media_new_location) X(libvlc_media_add_option) X(libvlc_media_release) \
    X(libvlc_media_player_new) X(libvlc_media_player_release) X(libvlc_media_player_set_media) \
    X(libvlc_media_player_set_hwnd) X(libvlc_video_set_key_input) X(libvlc_video_set_mouse_input) \
    X(libvlc_media_player_play) X(libvlc_media_player_can_pause) X(libvlc_media_player_set_pause) X(libvlc_media_player_stop) \
    X(libvlc_media_player_get_state) X(libvlc_media_player_get_time) X(libvlc_media_player_get_length) \
    X(libvlc_media_player_set_time) X(libvlc_media_player_is_seekable) \
    X(libvlc_media_player_get_rate) X(libvlc_media_player_set_rate) \
    X(libvlc_audio_get_volume) X(libvlc_audio_set_volume) X(libvlc_audio_get_mute) X(libvlc_audio_set_mute) \
    X(libvlc_audio_get_track) X(libvlc_audio_set_track) X(libvlc_audio_get_track_description) \
    X(libvlc_video_get_spu) X(libvlc_video_set_spu) X(libvlc_video_get_spu_description) \
    X(libvlc_track_description_list_release) X(libvlc_media_player_add_slave) \
    X(libvlc_video_take_snapshot) X(libvlc_media_player_next_frame) X(libvlc_media_player_navigate) \
    X(libvlc_media_player_next_chapter) X(libvlc_media_player_previous_chapter) \
    X(libvlc_video_get_track) X(libvlc_video_set_track) X(libvlc_video_get_track_description) \
    X(libvlc_media_player_get_title) X(libvlc_media_player_set_title) X(libvlc_media_player_get_title_count) \
    X(libvlc_media_player_get_full_title_descriptions) X(libvlc_title_descriptions_release) \
    X(libvlc_media_player_get_chapter) X(libvlc_media_player_set_chapter) X(libvlc_media_player_get_chapter_count) \
    X(libvlc_media_player_get_full_chapter_descriptions) X(libvlc_chapter_descriptions_release) \
    X(libvlc_audio_set_delay) X(libvlc_video_set_spu_delay)
#define VLC_EQUALIZER_FUNCTIONS(X) \
    X(libvlc_audio_equalizer_get_band_count) X(libvlc_audio_equalizer_get_band_frequency) \
    X(libvlc_audio_equalizer_new) X(libvlc_audio_equalizer_release) \
    X(libvlc_audio_equalizer_set_preamp) X(libvlc_audio_equalizer_set_amp_at_index) \
    X(libvlc_media_player_set_equalizer)
#define DECLARE_EXPORT(symbol) decltype(&::symbol) symbol = nullptr;
    VLC_FUNCTIONS(DECLARE_EXPORT)
    VLC_EQUALIZER_FUNCTIONS(DECLARE_EXPORT)
#undef DECLARE_EXPORT
    bool compatibleEqualizer{};
    bool hasCompatibleEqualizer() const {
#define CHECK_EQUALIZER_EXPORT(symbol) if (!symbol) return false;
        VLC_EQUALIZER_FUNCTIONS(CHECK_EQUALIZER_EXPORT)
#undef CHECK_EQUALIZER_EXPORT
        // Match the fixed UI labels in index order. These values are exact floats.
        constexpr float frequenciesHz[] = {
            31.25f, 62.5f, 125.0f, 250.0f, 500.0f,
            1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
        };
        static_assert(std::size(frequenciesHz) == EqualizerSettings{}.bandDb.size());
        const unsigned count = libvlc_audio_equalizer_get_band_count();
        if (count != std::size(frequenciesHz)) return false;
        for (unsigned band = 0; band < count; ++band) {
            if (libvlc_audio_equalizer_get_band_frequency(band) != frequenciesHz[band]) return false;
        }
        return true;
    }
    void unload() noexcept {
        compatibleEqualizer=false;
        dialogs=nullptr;
        observe=nullptr; unobserve=nullptr; dimensions=nullptr;
#define CLEAR_EXPORT(symbol) symbol = nullptr;
        VLC_FUNCTIONS(CLEAR_EXPORT)
        VLC_EQUALIZER_FUNCTIONS(CLEAR_EXPORT)
#undef CLEAR_EXPORT
        if (library) FreeLibrary(std::exchange(library, nullptr));
        if (core) FreeLibrary(std::exchange(core, nullptr));
    }
    void load(const std::filesystem::path& runtime) {
        if (library) return;
        try {
            core = backend_runtime::loadModule(runtime / L"libvlccore.dll");
            if (!core) throw std::runtime_error("Could not load the app-local VLC core.");
            library = backend_runtime::loadModule(runtime / L"libvlc.dll");
            if (!library) throw std::runtime_error("Could not load the app-local VLC runtime.");
#define LOAD_EXPORT(symbol) \
            symbol = reinterpret_cast<decltype(symbol)>(GetProcAddress(library, #symbol)); \
            if (!symbol) throw std::runtime_error("The official VLC runtime is missing " #symbol ".");
            VLC_FUNCTIONS(LOAD_EXPORT)
#undef LOAD_EXPORT
            retainProcessCore(core); // Validate every required export before retaining any module.
#define LOAD_OPTIONAL_EXPORT(symbol) \
            symbol = reinterpret_cast<decltype(symbol)>(GetProcAddress(library, #symbol));
            VLC_EQUALIZER_FUNCTIONS(LOAD_OPTIONAL_EXPORT)
#undef LOAD_OPTIONAL_EXPORT
            dialogs = reinterpret_cast<decltype(dialogs)>(GetProcAddress(library, "libvlc_dialog_set_callbacks"));
            observe = reinterpret_cast<decltype(observe)>(GetProcAddress(library, "libvlc_log_set"));
            unobserve = reinterpret_cast<decltype(unobserve)>(GetProcAddress(library, "libvlc_log_unset"));
            dimensions = reinterpret_cast<decltype(dimensions)>(GetProcAddress(library, "libvlc_video_get_size"));
            compatibleEqualizer=hasCompatibleEqualizer();
        } catch (...) {
            // A later Open must retry from a clean state, never call a partially resolved API.
            unload();
            throw;
        }
    }
    std::wstring error(const wchar_t* fallback) const {
        auto value = libvlc_errmsg ? wide(libvlc_errmsg()) : std::wstring{};
        return value.empty() ? fallback : value;
    }
    ~VlcApi() {
        // All players, decoder threads and instances have already been released.
        unload();
    }
#undef VLC_EQUALIZER_FUNCTIONS
#undef VLC_FUNCTIONS
};
}

struct VlcBackend::Impl {
    explicit Impl(std::filesystem::path path) : runtime(std::move(path)) {}
    const std::filesystem::path runtime;
    bool stopIssued=false;
    unsigned levelRetries=0;
    std::atomic<bool> openingNative{};
    std::unique_lock<std::mutex> discreteLock() { return std::unique_lock(nativeMutex,std::try_to_lock); }
    mutable std::mutex nativeMutex, snapshotMutex;
    VlcApi api;
    libvlc_instance_t* instance = nullptr;
    libvlc_media_player_t* player = nullptr;
    int interactiveMenu = -1;
    bool bluray = false;
    bool requestScaler = false, watching = false;
    HWND outputWindow = nullptr;
    vlc_video::Evidence evidence;
    std::atomic<unsigned> rendererFlags{};
    ULONGLONG nextOutputCheck = 0;
    // Callback threads may run during player teardown. Only touch the atomic
    // evidence object until log_unset synchronizes all outstanding calls.
    static void videoLog(void* cookie, int, const libvlc_log_t*, const char* format, va_list args) noexcept {
        if (!cookie || !format) return;
        const std::string_view pattern(format);
        if (pattern != "Using %s for hardware decoding" && pattern != "Using pixel format %s for chroma %4.4s" &&
            pattern != "Using %s scaler with %s output") {
            static_cast<vlc_video::Evidence*>(cookie)->observe(pattern);
            return;
        }
        char message[320]{};
        va_list copy;
        va_copy(copy, args);
        const int count = std::vsnprintf(message, sizeof(message), format, copy);
        va_end(copy);
        if (count > 0 && size_t(count) < sizeof(message))
            static_cast<vlc_video::Evidence*>(cookie)->observe({message,size_t(count)});
    }
    void refreshRenderer() {
        if (!watching || !player) return;
        const auto now = GetTickCount64();
        if (now < nextOutputCheck) return;
        unsigned width{}, height{};
        if (api.dimensions(player, 0, &width, &height) || !api.libvlc_media_player_is_seekable(player)) {
            rendererFlags.store(0);
            nextOutputCheck = now + 200;
            return;
        }
        const auto flags = evidence.status(requestScaler, vlc_video::display(outputWindow).superResolution, width, height);
        rendererFlags.store(flags);
        const bool settled = (flags & rtx::available) != 0 && (!requestScaler || (flags & rtx::rendererEnabled) != 0);
        nextOutputCheck = now + (settled ? 2000 : 150);
    }
    std::mutex discErrorMutex;
    std::wstring discError;
    // Keep libbluray's first specific failure (including a Java fallback
    // warning). Do not let the subsequent generic input error overwrite it.
    static void discDialog(void* context, const char*, const char* detail) noexcept {
        auto& self = *static_cast<Impl*>(context);
        try {
            auto message = navigationLabel(detail, navigation::maxLabelUnits);
            if (message.empty()) return;
            std::replace_if(message.begin(), message.end(), [](wchar_t c) { return c < L' '; }, L' ');
            std::lock_guard lock(self.discErrorMutex);
            if (self.discError.empty()) self.discError = std::move(message);
        } catch (...) {}
    }
    std::jthread worker;
    Snapshot cached;
    Backend::StateChangedCallback stateChanged;
    std::atomic<int> desiredVolume{70};
    std::atomic<bool> desiredMute{false}, desiredPaused{false}, stopRequested{false};
    std::atomic<double> desiredRate{1}, pendingSeek{std::numeric_limits<double>::quiet_NaN()};
    enum Control : unsigned { volumeControl = 1, muteControl = 2, rateControl = 4, pauseControl = 8, playControl = 16 };
    std::atomic<unsigned> pendingControls{0};
    std::wstring version;

    // Paused-dwell (>120s) reclamation state for local seekable audio-only media (BUG-047).
    std::wstring openedPath;
    HWND openedVideo = nullptr;
    DWORD openedVideoThread = 0, openedVideoProcess = 0;
    bool openedLocal = false;
    ULONGLONG pausedSinceMs = 0;
    bool dormantPaused = false;
    double dormantPosition = 0.0;
    int dormantAudioTrack = -1;
    std::atomic<int> pendingAudioTrack{-1};
    std::vector<Track> dormantAudioTracks;

    void notifyStateChanged() noexcept {
        Backend::StateChangedCallback callback;
        {
            std::lock_guard lock(snapshotMutex);
            callback = stateChanged;
        }
        if (!callback) return;
        try { callback(); } catch (...) {}
    }

    Snapshot cachedSnapshot() const { std::lock_guard lock(snapshotMutex); return cached; }
    void cache(Snapshot value) {
        bool changed = false;
        {
            std::lock_guard lock(snapshotMutex);
            changed = cached.status != value.status ||
                      std::fabs(cached.position - value.position) >= 0.05 ||
                      std::fabs(cached.duration - value.duration) >= 0.05 ||
                      cached.error != value.error;
            cached = std::move(value);
        }
        if (changed) notifyStateChanged();
    }
    void failure(const std::wstring& text) {
        auto state = cachedSnapshot(); state.status = Status::error; state.error = text; cache(std::move(state));
    }
    void clearDormantLocked() {
        pausedSinceMs = 0;
        dormantPaused = false;
        dormantPosition = 0.0;
        dormantAudioTrack = -1;
        dormantAudioTracks.clear();
    }
    bool hasVideoTrackLocked() const {
        if (!player) return false;
        unsigned width = 0, height = 0;
        if (api.dimensions && api.dimensions(player, 0, &width, &height) == 0 && width > 0 && height > 0)
            return true;
        auto* head = api.libvlc_video_get_track_description(player);
        std::unique_ptr<libvlc_track_description_t, decltype(api.libvlc_track_description_list_release)>
            releaseTracks(head, api.libvlc_track_description_list_release);
        for (auto node = head; node; node = node->p_next) {
            if (node->i_id >= 0) return true;
        }
        return false;
    }
    std::vector<Track> tracksLocked(bool subtitles) const {
        if (!player) return {};
        int selected = subtitles ? api.libvlc_video_get_spu(player) : api.libvlc_audio_get_track(player);
        auto* head = subtitles ? api.libvlc_video_get_spu_description(player) : api.libvlc_audio_get_track_description(player);
        std::unique_ptr<libvlc_track_description_t, decltype(api.libvlc_track_description_list_release)>
            releaseTracks(head, api.libvlc_track_description_list_release);
        std::vector<Track> result;
        for (auto node = head; node && result.size() < 1024; node = node->p_next) {
            auto label = wide(node->psz_name);
            if (label.empty()) label = node->i_id < 0 ? L"Off" : L"Track " + std::to_wstring(node->i_id);
            result.push_back({node->i_id, std::move(label), node->i_id == selected});
        }
        return result;
    }
    void releasePlayer() {
        interactiveMenu = -1;
        if (!player) return;
        auto old = std::exchange(player, nullptr);
        if (!stopIssued) api.libvlc_media_player_stop(old);
        stopIssued=false;
        api.libvlc_media_player_set_hwnd(old, nullptr);
        api.libvlc_media_player_release(old);
    }
    void releaseAll() {
        releasePlayer();
        if (watching && instance) api.unobserve(instance);
        watching = false;
        outputWindow = nullptr;
        rendererFlags.store(0);
        nextOutputCheck = 0;
        evidence.reset();
        if (bluray && instance && api.dialogs) api.dialogs(instance, nullptr, nullptr);
        if (instance) api.libvlc_release(std::exchange(instance, nullptr));
        bluray = false;
        std::lock_guard lock(discErrorMutex);
        discError.clear();
    }
    void ensureInstance(const vlc_video::MemoryPolicy& policy, bool camera, bool inspectRenderer) {
        if (instance) return;
        // VLC reads additional plugin roots from its process environment.
        // The normal isolated worker receives a clean copy. Do not mutate a
        // compatibility host's environment or import its extra plugin paths.
        if (GetEnvironmentVariableW(L"VLC_PLUGIN_PATH", nullptr, 0) > 1)
            throw std::runtime_error("In-process playback cannot use an external VLC plugin path.");
        api.load(runtime);
        // Instance-only settings; never read/save installed VLC preferences,
        // change the OS HDR toggle, copy video frames, or force an SDR conversion.
        std::vector<const char*> arguments;
        arguments.reserve(24);
        arguments.push_back("--ignore-config");
        arguments.push_back("--no-media-library");
        arguments.push_back("--no-video-title-show");
        arguments.push_back("--no-osd");
        arguments.push_back("--no-snapshot-preview");
        arguments.push_back("--no-metadata-network-access");
        arguments.push_back("--no-stats");
        arguments.push_back(policy.hwAccel ? policy.hwAccel : "--avcodec-hw=any");
        arguments.push_back("--vout=direct3d11");
        if (policy.fileCaching) arguments.push_back(policy.fileCaching);
        if (policy.networkCaching) arguments.push_back(policy.networkCaching);
        if (policy.dropLateFrames) arguments.push_back("--drop-late-frames");
        if (policy.skipFrames) arguments.push_back("--skip-frames");
#ifdef MEDIA_LOCKED_VLC_PLUGIN_INDEX
        // The source launcher hashes and holds this runtime's module index and DLLs.
        // File modification times may differ after materializing its private cache.
        arguments.push_back("--no-plugins-scan");
#endif
        // VLC 3 set_hwnd() later clears per-player hw/vout overrides (lib/media_player.c:1222).
        // These are instance defaults; actual embedded output is selected by VLC's module loader.
        // VLC 3 otherwise inserts its own binaural effect when mmdevice
        // detects headphones. Use the ordinary matrix on stereo headsets.
        if (audio_endpoint::stereoHeadphones()) arguments.push_back("--stereo-mode=1");
        if (camera) arguments.push_back("--dshow-adev=none");
        if (policy.avcodecThreads) arguments.push_back(policy.avcodecThreads);
        const bool observable = inspectRenderer && api.observe && api.unobserve && api.dimensions;
        if (requestScaler && observable) arguments.push_back("--d3d11-upscale-mode=super");
        instance = api.libvlc_new(static_cast<int>(arguments.size()), arguments.data());
        if (!instance) throw std::runtime_error(utf8(api.error(L"VLC initialization failed.")));
        version = wide(api.libvlc_get_version());
        if (observable) {
            api.observe(instance, videoLog, &evidence);
            watching = true;
        }
    }
    void applySeek() {
        if (!std::isfinite(pendingSeek.load()) || !player || !api.libvlc_media_player_is_seekable(player)) return;
        double seconds = pendingSeek.exchange(std::numeric_limits<double>::quiet_NaN());
        if (!std::isfinite(seconds)) return;
        const auto duration = api.libvlc_media_player_get_length(player);
        api.libvlc_media_player_set_time(player, vlc_detail::seekMilliseconds(seconds, duration));
    }
    void applyControls() {
        if (!player) return;
        // A control changed during asynchronous initialization is applied by the next poll.
        // exchange() leaves a concurrently posted update pending for the following poll.
        const unsigned controls = pendingControls.exchange(0);
        if (controls & volumeControl) levelRetries = 8;
        if (levelRetries) {
            // libVLC may not have created its output on the first asynchronous
            // play call. Retry only during startup or an explicit level change.
            const int level = audio_reference::vlc(desiredVolume.load());
            if (api.libvlc_audio_set_volume(player, level) == 0) levelRetries = 0;
            else --levelRetries;
        }
        if (controls & muteControl) api.libvlc_audio_set_mute(player, desiredMute.load() ? 1 : 0);
        if (controls & rateControl) api.libvlc_media_player_set_rate(player, static_cast<float>(desiredRate.load()));
        const int track = pendingAudioTrack.load();
        if (track >= 0) {
            const auto st = api.libvlc_media_player_get_state(player);
            if (st == libvlc_Playing || st == libvlc_Paused) {
                if (api.libvlc_audio_set_track(player, track) == 0)
                    pendingAudioTrack.store(-1);
            }
        }
        if ((controls & playControl) && !desiredPaused.load()) {
            stopIssued=false;
            if (api.libvlc_media_player_get_state(player)==libvlc_Ended) api.libvlc_media_player_stop(player);
            if (api.libvlc_media_player_play(player)!=0) failure(api.error(L"VLC could not resume playback."));
        } else if (desiredPaused.load() && api.libvlc_media_player_get_state(player)==libvlc_Playing &&
                   api.libvlc_media_player_can_pause(player)) {
            // LibVLC can enter Playing before it advertises pause capability.
            // Its set_pause implementation stops input when that capability is false.
            api.libvlc_media_player_set_pause(player,1);
        }
    }
    void begin(const std::wstring& path, HWND video, DWORD videoThread, DWORD videoProcess,
               std::stop_token cancellation) {
        std::lock_guard lock(nativeMutex);
        try {
            const bool camera = path == disc::previewLocation(1);
            const bool desktop = path == disc::previewLocation(2);
            const auto optical = disc::opticalAddress(path);
            bluray = path.starts_with(L"bluray:///");
            const bool isDiscOrCapture = bluray || camera || desktop || optical.has_value() ||
                                         path.starts_with(L"dvd:");
            const bool local = local_read::boundedPrefetch(path);
            const auto display = local ? vlc_video::display(video) : vlc_video::Display{};
            const auto policy = vlc_video::memoryPolicy(path, local, isDiscOrCapture, display);
            outputWindow = video;
            ensureInstance(policy, camera, display.superResolution);
            if (bluray && api.dialogs) {
                libvlc_dialog_cbs callbacks{};
                callbacks.pf_display_error = discDialog;
                api.dialogs(instance, &callbacks, this);
            }
            if (cancellation.stop_requested() || stopRequested.load()) { releaseAll(); return; }
            std::string mediaName = camera ? "dshow://" : desktop ? "screen://" : utf8(path);
            std::string trackOption;
            if (optical && optical->audioTrack) {
                // VLC's whole-disc CDDA access is a directory. Its player
                // demuxer requires a track rather than a playlist MRL.
                if (const auto query = mediaName.find('?'); query != std::string::npos)
                    mediaName.resize(query);
                trackOption = ":cdda-track=" + std::to_string(optical->audioTrack);
            }
            if (mediaName.empty()) throw std::runtime_error("Invalid Unicode media path.");
            auto media = isLocation(path) ? api.libvlc_media_new_location(instance, mediaName.c_str())
                : api.libvlc_media_new_path(instance, mediaName.c_str());
            if (!media) throw std::runtime_error(utf8(api.error(L"VLC could not open this media.")));
            // Per-item options cannot leak into a later disc or network open.
            if (bluray) api.libvlc_media_add_option(media, ":bluray-menu");
            if (!trackOption.empty()) api.libvlc_media_add_option(media, trackOption.c_str());
            if (camera) api.libvlc_media_add_option(media, ":dshow-adev=none");
            if (desktop) api.libvlc_media_add_option(media, ":screen-fps=15");
            if (local) {
                api.libvlc_media_add_option(media, local_read::bufferOption);
                api.libvlc_media_add_option(media, local_read::readOption);
            }
            player = api.libvlc_media_player_new(instance);
            if (!player) { api.libvlc_media_release(media); throw std::runtime_error("VLC could not create a player."); }
            api.libvlc_media_player_set_media(player, media);
            api.libvlc_media_release(media);
            if (cancellation.stop_requested() || stopRequested.load()) { releaseAll(); return; }
            DWORD actualProcess{};
            if (GetWindowThreadProcessId(video, &actualProcess) != videoThread || actualProcess != videoProcess)
                throw std::runtime_error("The native video window was closed during VLC startup.");
            api.libvlc_media_player_set_hwnd(player, video);
            api.libvlc_video_set_key_input(player, 0);
            api.libvlc_video_set_mouse_input(player, 0);
            if (api.libvlc_media_player_play(player) != 0)
                throw std::runtime_error(utf8(api.error(L"VLC could not start playback.")));
            pendingControls.fetch_or(volumeControl | muteControl | rateControl | pauseControl);
            applyControls();
            applySeek();
            if (cancellation.stop_requested() || stopRequested.load()) releaseAll();
        } catch (const std::exception& exception) {
            releaseAll();
            failure(wide(exception.what()));
        } catch (...) {
            releaseAll(); failure(L"Unexpected VLC initialization failure.");
        }
    }
    bool canApplyEqualizerLocked() const {
        return player && !stopRequested.load() && api.compatibleEqualizer;
    }
    SubmissionResult applyEqualizer(const EqualizerSettings& config) {
        if (!config.valid()) return SubmissionResult::rejected;
        std::unique_lock lock(nativeMutex, std::try_to_lock);
        if (!lock || !canApplyEqualizerLocked()) return SubmissionResult::rejected;

        const auto submit = [this](libvlc_equalizer_t* equalizer) {
            return api.libvlc_media_player_set_equalizer(player, equalizer) == 0
                ? SubmissionResult::submitted : SubmissionResult::rejected;
        };
        if (!config.enabled) return submit(nullptr);

        std::unique_ptr<libvlc_equalizer_t, decltype(api.libvlc_audio_equalizer_release)> equalizer(
            api.libvlc_audio_equalizer_new(), api.libvlc_audio_equalizer_release);
        if (!equalizer) return SubmissionResult::rejected;
        const float preamp = static_cast<float>(config.preampDb);
        if (api.libvlc_audio_equalizer_set_preamp(equalizer.get(), preamp) != 0)
            return SubmissionResult::rejected;
        for (unsigned band = 0; band < config.bandDb.size(); ++band) {
            const float gain = static_cast<float>(config.bandDb[band]);
            if (api.libvlc_audio_equalizer_set_amp_at_index(equalizer.get(), gain, band) != 0)
                return SubmissionResult::rejected;
        }

        // LibVLC does not retain the handle after the setter returns.
        return submit(equalizer.get());
    }
    bool wakeDormant(bool startPlaying, std::optional<double> overrideSeek = {}) {
        std::wstring source;
        HWND video = nullptr;
        DWORD videoThread = 0, videoProcess = 0;
        double resumePos = 0.0;
        int restoreTrack = -1;
        {
            std::lock_guard lock(nativeMutex);
            if (!dormantPaused || openedPath.empty() || !openedVideo) return false;
            source = openedPath;
            video = openedVideo;
            videoThread = openedVideoThread;
            videoProcess = openedVideoProcess;
            resumePos = overrideSeek.value_or(dormantPosition);
            restoreTrack = dormantAudioTrack;
            clearDormantLocked();
        }
        vlc_detail::joinOpeningWorker(worker);
        stopRequested.store(false);
        desiredPaused.store(!startPlaying);
        pendingSeek.store(std::max(0.0, resumePos));
        pendingAudioTrack.store(restoreTrack);
        pendingControls.fetch_or(volumeControl | muteControl | rateControl |
                                 (startPlaying ? playControl : pauseControl));
        try {
            openingNative.store(true);
            worker = std::jthread([this, source, video, videoThread, videoProcess](std::stop_token token) {
                begin(source, video, videoThread, videoProcess, token);
                openingNative.store(false);
            });
            return true;
        } catch (const std::exception& exception) {
            openingNative.store(false);
            failure(wide(exception.what()));
            return false;
        }
    }
    std::vector<Track> tracks(bool subtitles) {
        std::unique_lock lock(nativeMutex, std::try_to_lock);
        if (!lock) return {};
        if (!player) return (!subtitles && dormantPaused) ? dormantAudioTracks : std::vector<Track>{};
        return tracksLocked(subtitles);
    }
};

VlcBackend::VlcBackend(std::filesystem::path runtime) : impl_(std::make_unique<Impl>(std::move(runtime))) {}
VlcBackend::~VlcBackend() { shutdown(); }
void VlcBackend::setStateChangedCallback(StateChangedCallback callback) {
    Backend::setStateChangedCallback(callback);
    std::lock_guard lock(impl_->snapshotMutex);
    impl_->stateChanged = std::move(callback);
}
const wchar_t* VlcBackend::id() const { return L"vlc"; }
const wchar_t* VlcBackend::name() const { return L"VLC"; }
bool VlcBackend::prepareRtx(bool enable) {
    std::lock_guard lock(impl_->nativeMutex);
    if (impl_->instance || impl_->openingNative.load()) return false;
    impl_->requestScaler = enable;
    return true;
}
std::uint32_t VlcBackend::rtxStatus() const { return impl_->rendererFlags.load(); }
bool VlcBackend::open(const std::wstring& path, HWND video, HWND, std::wstring& error) {
    error.clear();
    openingOrigin_ = {};
    if (!backend_runtime::localPath(impl_->runtime)) {
        openingOrigin_ = MEDIA_ORIGIN(initialization);
        error = L"The VLC runtime requires an absolute local directory.";
        return false;
    }
    DWORD videoProcess{};
    const auto videoThread = GetWindowThreadProcessId(video, &videoProcess);
    if (!videoThread) { error = L"The native video window is not available."; return false; }
    if (!std::filesystem::exists(impl_->runtime / L"libvlc.dll") ||
        !std::filesystem::exists(impl_->runtime / L"libvlccore.dll") ||
        !std::filesystem::exists(impl_->runtime / L"plugins")) {
        openingOrigin_=MEDIA_ORIGIN(runtimeMissing); error = L"The app-local VLC runtime or its plugins are missing."; return false;
    }
    if (path.empty() || path.find(L'\0') != std::wstring::npos) {
        error = L"Choose a valid media file or network location.";
        return false;
    }
    std::wstring source = path;
    try {
        if (!isLocation(path)) {
            source = std::filesystem::absolute(path).wstring();
            if (!std::filesystem::exists(source)) { openingOrigin_=MEDIA_ORIGIN(sourceUnavailable); error = L"The selected media could not be found."; return false; }
        }
    } catch (const std::exception& exception) { error = wide(exception.what()); return false; }
    shutdown();
    {
        std::lock_guard lock(impl_->nativeMutex);
        impl_->clearDormantLocked();
        impl_->openedPath = source;
        impl_->openedVideo = video;
        impl_->openedVideoThread = videoThread;
        impl_->openedVideoProcess = videoProcess;
        impl_->openedLocal = !isLocation(source) && local_read::boundedPrefetch(source);
    }
    impl_->pendingAudioTrack.store(-1);
    impl_->stopRequested.store(false);
    impl_->desiredPaused.store(false);
    impl_->pendingSeek.store(std::numeric_limits<double>::quiet_NaN());
    Snapshot opening;
    opening.path = source;
    opening.title = std::filesystem::path(source).filename().wstring();
    if (opening.title.empty()) opening.title = source;
    opening.status = Status::opening;
    opening.volume = impl_->desiredVolume.load(); opening.muted = impl_->desiredMute.load();
    opening.rate = impl_->desiredRate.load(); impl_->cache(std::move(opening));
    try {
        impl_->openingNative.store(true);
        impl_->worker = std::jthread([state = impl_.get(), source, video, videoThread, videoProcess](std::stop_token token) {
            state->begin(source, video, videoThread, videoProcess, token);
            state->openingNative.store(false);
        });
    } catch (const std::exception& exception) {
        impl_->openingNative.store(false);
        error = wide(exception.what()); impl_->failure(error); return false;
    }
    return true; // Accepted; poll reports actual opening/playing/error state.
}
bool VlcBackend::openingNativePlayer() const noexcept { return impl_->openingNative.load(); }
Snapshot VlcBackend::poll() {
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    auto state = impl_->cachedSnapshot();
    if (!lock || !impl_->player) return state;
    if (impl_->stopRequested.load()) {
        if (!std::exchange(impl_->stopIssued,true)) impl_->api.libvlc_media_player_stop(impl_->player);
    } else {
        impl_->stopIssued=false;
        impl_->applyControls();
    }
    impl_->applySeek();
    const auto nativeState = impl_->api.libvlc_media_player_get_state(impl_->player);
    switch (nativeState) {
    case libvlc_Opening: case libvlc_Buffering: state.status = Status::opening; break;
    case libvlc_Playing: state.status = Status::playing; break;
    case libvlc_Paused: state.status = Status::paused; break;
    case libvlc_Ended: state.status = Status::ended; break;
    case libvlc_Error:
        state.status = Status::error;
        state.origin=MEDIA_ORIGIN(decoderOrOutput);
        diagnosticSink_.publish(state.origin);
        break;
    case libvlc_Stopped: state.status = Status::stopped; break;
    default: break;
    }
    state.position = std::max(0.0, static_cast<double>(impl_->api.libvlc_media_player_get_time(impl_->player)) / 1000.0);
    state.duration = std::max(0.0, static_cast<double>(impl_->api.libvlc_media_player_get_length(impl_->player)) / 1000.0);
    int currentVolume = impl_->api.libvlc_audio_get_volume(impl_->player);
    int currentMute = impl_->api.libvlc_audio_get_mute(impl_->player);
    float currentRate = impl_->api.libvlc_media_player_get_rate(impl_->player);
    if (currentVolume >= 0) state.volume = audio_reference::fromVlc(currentVolume, impl_->desiredVolume.load());
    if (currentMute >= 0) state.muted = currentMute != 0;
    if (currentRate > 0) state.rate = currentRate;
    if (state.status == Status::playing || state.status == Status::paused) impl_->refreshRenderer();
    // BUG-047: Retire local seekable audio-only libVLC pipelines after 120s of
    // continuous pause with exact-PTS seamless resume. Video streams stay live
    // so paused frame visibility and DirectComposition extent contracts remain intact.
    if (state.status == Status::paused && !impl_->stopRequested.load() &&
        impl_->openedLocal && !impl_->bluray && state.duration > 0.0 &&
        impl_->api.libvlc_media_player_is_seekable(impl_->player) &&
        !impl_->hasVideoTrackLocked()) {
        const auto now = GetTickCount64();
        if (!impl_->pausedSinceMs) {
            impl_->pausedSinceMs = now;
        } else if (now - impl_->pausedSinceMs >= vlc_detail::pausedDwellRetireMs) {
            impl_->dormantPosition = state.position;
            impl_->dormantAudioTrack = impl_->api.libvlc_audio_get_track(impl_->player);
            impl_->dormantAudioTracks = impl_->tracksLocked(false);
            impl_->releaseAll();
            impl_->dormantPaused = true;
            impl_->pausedSinceMs = 0;
        }
    } else {
        impl_->pausedSinceMs = 0;
    }
    if (impl_->bluray) {
        std::lock_guard detail(impl_->discErrorMutex);
        if (!impl_->discError.empty()) state.error = impl_->discError;
    }
    if (state.status == Status::error && state.error.empty()) {
        if (impl_->bluray) state.error = L"VLC could not start this Blu-ray. Check its disc structure, protection and menu runtime.";
        else if (disc::isPreview(state.path)) state.error = L"VLC could not open the preview. Check device availability and permissions.";
        else if (disc::opticalAddress(state.path)) state.error = L"VLC could not read the selected CD or track.";
        else state.error = L"VLC could not decode or present this media.";
    }
    impl_->cache(state); return state;
}
void VlcBackend::play() {
    if (impl_->wakeDormant(true)) return;
    impl_->stopRequested.store(false);
    impl_->desiredPaused.store(false);
    impl_->pendingControls.fetch_or(Impl::playControl);
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    if (lock) {
        impl_->pausedSinceMs = 0;
        impl_->applyControls();
    }
}
void VlcBackend::pause() {
    impl_->desiredPaused.store(true);
    impl_->pendingControls.fetch_or(Impl::pauseControl);
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    if (lock) impl_->applyControls();
}
void VlcBackend::stop() {
    impl_->stopRequested.store(true);
    if (impl_->worker.joinable()) impl_->worker.request_stop();
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    if (lock) {
        impl_->clearDormantLocked();
        if (impl_->player && !std::exchange(impl_->stopIssued,true)) impl_->api.libvlc_media_player_stop(impl_->player);
    }
    auto state = impl_->cachedSnapshot(); state.status = Status::stopped; state.position = 0;
    state.error.clear(); impl_->cache(std::move(state));
}
void VlcBackend::seek(double seconds) {
    if (!std::isfinite(seconds)) return;
    const double clamped = std::max(0.0, seconds);
    if (impl_->wakeDormant(false, clamped)) {
        auto state = impl_->cachedSnapshot();
        state.position = state.duration > 0 ? std::min(clamped, state.duration) : clamped;
        impl_->cache(std::move(state));
        return;
    }
    impl_->pendingSeek.store(clamped);
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    if (lock) {
        impl_->pausedSinceMs = 0;
        impl_->applySeek();
    }
}
void VlcBackend::volume(int value) {
    value = audio_reference::percent(value); impl_->desiredVolume.store(value);
    impl_->pendingControls.fetch_or(Impl::volumeControl);
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    if (lock) impl_->applyControls();
    auto state = impl_->cachedSnapshot(); state.volume = value; impl_->cache(std::move(state));
}
void VlcBackend::mute(bool value) {
    impl_->desiredMute.store(value);
    impl_->pendingControls.fetch_or(Impl::muteControl);
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    if (lock) impl_->applyControls();
    auto state = impl_->cachedSnapshot(); state.muted = value; impl_->cache(std::move(state));
}
void VlcBackend::rate(double value) {
    if (!std::isfinite(value) || value < 0.25 || value > 4) return;
    impl_->desiredRate.store(value);
    impl_->pendingControls.fetch_or(Impl::rateControl);
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    if (lock) impl_->applyControls();
    auto state = impl_->cachedSnapshot(); state.rate = value; impl_->cache(std::move(state));
}
std::vector<Track> VlcBackend::audioTracks() { return impl_->tracks(false); }
std::vector<Track> VlcBackend::subtitleTracks() { return impl_->tracks(true); }
NavigationChoices VlcBackend::navigationChoices() {
    NavigationChoices result;
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    if (!lock || !impl_->player) return result;
    auto player = impl_->player;
    auto& api = impl_->api;
    result.seekable = api.libvlc_media_player_is_seekable(player) != 0;
    const auto currentVideo = api.libvlc_video_get_track(player);
    auto video = api.libvlc_video_get_track_description(player);
    std::unique_ptr<libvlc_track_description_t, decltype(api.libvlc_track_description_list_release)>
        releaseVideo(video, api.libvlc_track_description_list_release);
    size_t videoCount=0;
    for (auto p=video;p && videoCount<navigation::maxEntries;p=p->p_next) ++videoCount;
    const auto videoLabelLimit=navigation::labelLimit(videoCount);
    for (auto p = video; p && result.videoTracks.size() < videoCount; p = p->p_next) {
        auto label = navigationLabel(p->psz_name,videoLabelLimit);
        if (label.empty()) label = p->i_id < 0 ? L"Off" : L"Track " + std::to_wstring(p->i_id);
        result.videoTracks.push_back({p->i_id, std::move(label), currentVideo == p->i_id});
    }
    result.title = api.libvlc_media_player_get_title(player);
    const int chapter = api.libvlc_media_player_get_chapter(player);
    auto descriptions = [](auto** table, int count, auto release, int selected,
                           const wchar_t* prefix, std::vector<Track>& into) {
        if (!table || count <= 0) return;
        auto cleanup = [count, release](auto** p) { release(p, static_cast<unsigned>(count)); };
        using Element = std::remove_pointer_t<decltype(table)>;
        std::unique_ptr<Element, decltype(cleanup)> owner(table, cleanup);
        const int available=std::min(count,static_cast<int>(navigation::maxEntries));
        const size_t limit=navigation::labelLimit(available);
        for (int i = 0; i < available; ++i) {
            if (!table[i]) continue;
            auto label = navigationLabel(table[i]->psz_name,limit);
            if (label.empty()) label = std::wstring(prefix) + std::to_wstring(i + 1);
            into.push_back({i, std::move(label), i == selected});
        }
    };
    libvlc_title_description_t** titles = nullptr;
    const auto titleCount = api.libvlc_media_player_get_full_title_descriptions(player, &titles);
    constexpr unsigned menuFlags = libvlc_title_menu | libvlc_title_interactive;
    for (int i = 0; titles && i < std::min(titleCount, 4096); ++i) {
        if (titles[i] && (titles[i]->i_flags & menuFlags) == menuFlags) {
            result.interactiveMenu = i;
            break;
        }
    }
    impl_->interactiveMenu = result.interactiveMenu;
    descriptions(titles, titleCount, api.libvlc_title_descriptions_release, result.title, L"Title ", result.titles);
    libvlc_chapter_description_t** chapters = nullptr;
    const auto chapterCount = api.libvlc_media_player_get_full_chapter_descriptions(player, -1, &chapters);
    descriptions(chapters, chapterCount, api.libvlc_chapter_descriptions_release, chapter, L"Chapter ", result.chapters);
    return result;
}
std::shared_future<NavigationChoices> VlcBackend::requestNavigation() {
    std::promise<NavigationChoices> result;
    result.set_value(navigationChoices());
    return result.get_future().share();
}
bool VlcBackend::selectNavigation(NavigationKind kind, int id, int title) {
    auto lock=impl_->discreteLock();
    if (!lock || !impl_->player) return false;
    auto& api = impl_->api;
    auto player = impl_->player;
    switch (kind) {
    case NavigationKind::videoTrack: return api.libvlc_video_set_track(player, id) == 0;
    case NavigationKind::title:
        if (id < 0 || id >= api.libvlc_media_player_get_title_count(player)) return false;
        api.libvlc_media_player_set_title(player, id);
        return true;
    case NavigationKind::chapter:
        if (title != api.libvlc_media_player_get_title(player) ||
            id < 0 || id >= api.libvlc_media_player_get_chapter_count(player)) return false;
        api.libvlc_media_player_set_chapter(player, id);
        return true;
    case NavigationKind::discMenu: {
        static constexpr unsigned actions[] = {libvlc_navigate_activate, libvlc_navigate_up,
            libvlc_navigate_down, libvlc_navigate_left, libvlc_navigate_right};
        if (!navigation::discActionAllowed(id, title, impl_->interactiveMenu, impl_->bluray)) return false;
        const auto state = api.libvlc_media_player_get_state(player);
        if (state != libvlc_Playing && state != libvlc_Paused) return false;
        if (id == static_cast<int>(DiscAction::open)) {
            // DVDnav and libbluray implement the root / top menu as a
            // flagged title. The BD popup is a separate navigation action.
            if (impl_->interactiveMenu >= api.libvlc_media_player_get_title_count(player)) return false;
            api.libvlc_media_player_set_title(player, impl_->interactiveMenu);
            return true;
        }
        if (api.libvlc_media_player_get_title(player) != title) return false;
        // These LibVLC setters are void. This confirms dispatch only.
        if (id == static_cast<int>(DiscAction::popup))
            api.libvlc_media_player_navigate(player, libvlc_navigate_popup);
        else {
            if (static_cast<size_t>(id) >= std::size(actions)) return false;
            api.libvlc_media_player_navigate(player, actions[id]);
        }
        return true;
    }
    }
    return false;
}
void VlcBackend::audioTrack(int id) {
    {
        std::lock_guard lock(impl_->nativeMutex);
        if (impl_->dormantPaused) {
            impl_->dormantAudioTrack = id;
            for (auto& tr : impl_->dormantAudioTracks) tr.selected = (tr.id == id);
            return;
        }
    }
    auto lock=impl_->discreteLock();
    if (lock && impl_->player) impl_->api.libvlc_audio_set_track(impl_->player, id);
}
void VlcBackend::subtitleTrack(int id) {
    auto lock=impl_->discreteLock();
    if (lock && impl_->player) impl_->api.libvlc_video_set_spu(impl_->player, id);
}
void VlcBackend::resize(int, int) { /* Native renderer follows the host HWND. */ }
void VlcBackend::settings(HWND owner) {
    auto text = L"VLC " + nativeVersion() + L"\n\nAutomatic hardware decoding\nAutomatic native Windows video output\nInstalled VLC preferences are ignored.\n\n"
        L"HDR presentation depends on the media, Windows display mode and display capabilities. "
        L"A Dolby Vision source does not establish native Dolby Vision output.\n\n"
        L"Audio, subtitles, speed, snapshots and timing controls are available in this player's menus.";
    MessageBoxW(owner, text.c_str(), L"VLC playback", MB_OK | MB_ICONINFORMATION);
}
void VlcBackend::shutdown() {
    impl_->stopRequested.store(true);
    vlc_detail::joinOpeningWorker(impl_->worker);
    std::lock_guard lock(impl_->nativeMutex);
    impl_->clearDormantLocked();
    impl_->openedPath.clear();
    impl_->openedVideo = nullptr;
    impl_->openedLocal = false;
    impl_->releaseAll();
    auto state = impl_->cachedSnapshot(); state.status = Status::stopped;
    state.position = 0; state.error.clear(); impl_->cache(std::move(state));
}
bool VlcBackend::addSubtitle(const std::wstring& path) {
    if (path.empty() || path.find(L'\0') != std::wstring::npos) return false;
    std::error_code error;
    if (!std::filesystem::exists(path, error) || error) return false;
    // LibVLC accepts a correctly escaped file URI for an external subtitle slave.
    std::wstring file = std::filesystem::absolute(path, error).wstring();
    if (error || file.empty()) return false;
    std::replace(file.begin(), file.end(), L'\\', L'/');
    if (file.starts_with(L"//?/")) {
        file.erase(0,4);
        if (file.size()>=4 && CompareStringOrdinal(file.data(),4,L"UNC/",4,TRUE)==CSTR_EQUAL)
            file.replace(0,4,L"//");
        else if (file.size()<3 || file[1]!=L':' || file[2]!=L'/') return false;
    }
    const auto encoded = utf8(file);
    if (encoded.empty()) return false;
    std::string uri = file.starts_with(L"//") ? "file:" : "file:///";
    for (unsigned char ch : encoded) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            ch == '/' || ch == ':' || ch == '-' || ch == '_' || ch == '.' || ch == '~') uri += static_cast<char>(ch);
        else { constexpr char hex[] = "0123456789ABCDEF"; uri += '%'; uri += hex[ch >> 4]; uri += hex[ch & 15]; }
    }
    auto lock=impl_->discreteLock();
    if (!lock || !impl_->player) return false;
    return impl_->api.libvlc_media_player_add_slave(impl_->player, libvlc_media_slave_type_subtitle, uri.c_str(), true) == 0;
}
bool VlcBackend::snapshot(const std::wstring& path) {
    if (path.empty() || path.find(L'\0') != std::wstring::npos) return false;
    std::error_code error;
    const auto absolute = std::filesystem::absolute(path, error);
    if (error) return false;
    const auto file = utf8(absolute.wstring());
    if (file.empty()) return false;
    auto lock=impl_->discreteLock();
    if (!lock || !impl_->player) return false;
    // The dedicated measurement worker reduces PNG encoding overhead when
    // comparing decoded landmarks with standalone VLC at the same sample size.
#ifdef MEDIA_TEST_TIMELINE_PICTURES
    constexpr unsigned width=320;
#else
    constexpr unsigned width=0;
#endif
    return impl_->api.libvlc_video_take_snapshot(impl_->player, 0, file.c_str(), width, 0) == 0;
}
bool VlcBackend::equalizerSupported() const {
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    return lock && impl_->canApplyEqualizerLocked();
}
std::shared_future<SubmissionResult> VlcBackend::applyEqualizer(const EqualizerSettings& config) {
    std::promise<SubmissionResult> completed;
    auto result = completed.get_future().share();
    completed.set_value(impl_->applyEqualizer(config));
    return result;
}
void VlcBackend::nextFrame() {
    auto lock=impl_->discreteLock();
    if (lock && impl_->player) impl_->api.libvlc_media_player_next_frame(impl_->player);
}
void VlcBackend::chapter(int direction) {
    auto lock=impl_->discreteLock();
    if (!lock || !impl_->player) return;
    if (direction < 0) impl_->api.libvlc_media_player_previous_chapter(impl_->player);
    else impl_->api.libvlc_media_player_next_chapter(impl_->player);
}
void VlcBackend::audioDelay(long long microseconds) {
    setTimingDelay(timing::Target::audio,microseconds);
}
void VlcBackend::subtitleDelay(long long microseconds) {
    setTimingDelay(timing::Target::subtitles,microseconds);
}
timing::Outcome VlcBackend::setTimingDelay(timing::Target target, std::int64_t microseconds) {
    if (!timing::validTarget(target)) return timing::Outcome::unknownCommand;
    if (!timing::validMicroseconds(microseconds)) return timing::Outcome::invalidArgument;
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    if (!lock) return timing::Outcome::busy;
    if (!impl_->player || impl_->stopRequested.load()) return timing::Outcome::unavailable;
    const auto state = impl_->api.libvlc_media_player_get_state(impl_->player);
    if (state != libvlc_Playing && state != libvlc_Paused) return timing::Outcome::unavailable;
    const int result = target == timing::Target::audio
        ? impl_->api.libvlc_audio_set_delay(impl_->player, microseconds)
        : impl_->api.libvlc_video_set_spu_delay(impl_->player, microseconds);
    // Do not mark the whole playback session failed for an optional setter.
    return result == 0 ? timing::Outcome::accepted : timing::Outcome::failed;
}
bool VlcBackend::hasNativePlayer() const {
    std::lock_guard lock(impl_->nativeMutex); return impl_->player != nullptr;
}
bool VlcBackend::hasNativeInstance() const {
    std::lock_guard lock(impl_->nativeMutex); return impl_->instance != nullptr;
}
std::wstring VlcBackend::nativeVersion() const {
    std::unique_lock lock(impl_->nativeMutex, std::try_to_lock);
    return lock && !impl_->version.empty() ? impl_->version : L"3.0.24 (not initialized)";
}
std::unique_ptr<Backend> makeVlc(const std::filesystem::path& runtime) {
    return std::make_unique<VlcBackend>(runtime);
}
Capabilities VlcBackend::capabilities() const {
    // Availability of adapter commands, not a promise every source supports each operation.
    // In particular snapshots/frame stepping need video, and chapters need a chaptered input.
    return {true, true, true, true, true, false};
}
}

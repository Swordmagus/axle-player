// SPDX-License-Identifier: GPL-3.0-or-later
#include "mpv_backend.h"
#include "backend_runtime.h"
#include "ffi_guard.h"
#include "rtx_adapter.h"
#include "utf_conversion.h"
#include "vlc_composition_contract.h"
#include "win32_handle.h"

#include <algorithm>
#include <atomic>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if __has_include(<mpv/client.h>)
#include <mpv/client.h>
#else
extern "C" {
typedef struct mpv_handle mpv_handle;
typedef enum mpv_error {
    MPV_ERROR_SUCCESS = 0,
    MPV_ERROR_EVENT_QUEUE_FULL = -1,
    MPV_ERROR_NOMEM = -2,
    MPV_ERROR_UNINITIALIZED = -3,
    MPV_ERROR_INVALID_PARAMETER = -4,
    MPV_ERROR_OPTION_NOT_FOUND = -5,
    MPV_ERROR_OPTION_FORMAT = -6,
    MPV_ERROR_OPTION_ERROR = -7,
    MPV_ERROR_PROPERTY_NOT_FOUND = -8,
    MPV_ERROR_PROPERTY_FORMAT = -9,
    MPV_ERROR_PROPERTY_UNAVAILABLE = -10,
    MPV_ERROR_PROPERTY_ERROR = -11,
    MPV_ERROR_COMMAND = -12,
    MPV_ERROR_LOADING_FAILED = -13,
    MPV_ERROR_AO_INIT_FAILED = -14,
    MPV_ERROR_VO_INIT_FAILED = -15,
    MPV_ERROR_NOTHING_TO_PLAY = -16,
    MPV_ERROR_UNKNOWN_FORMAT = -17,
    MPV_ERROR_UNSUPPORTED = -18,
    MPV_ERROR_NOT_IMPLEMENTED = -19,
    MPV_ERROR_GENERIC = -20
} mpv_error;

typedef enum mpv_format {
    MPV_FORMAT_NONE = 0,
    MPV_FORMAT_STRING = 1,
    MPV_FORMAT_OSD_STRING = 2,
    MPV_FORMAT_FLAG = 3,
    MPV_FORMAT_INT64 = 4,
    MPV_FORMAT_DOUBLE = 5,
    MPV_FORMAT_NODE = 6,
    MPV_FORMAT_NODE_ARRAY = 7,
    MPV_FORMAT_NODE_MAP = 8,
    MPV_FORMAT_BYTE_ARRAY = 9
} mpv_format;

typedef struct mpv_node_list mpv_node_list;
typedef struct mpv_byte_array mpv_byte_array;

typedef struct mpv_node {
    union {
        char* string;
        int flag;
        std::int64_t int64;
        double double_;
        mpv_node_list* list;
        mpv_byte_array* ba;
    } u;
    mpv_format format;
} mpv_node;

struct mpv_node_list {
    int num;
    mpv_node* values;
    char** keys;
};

struct mpv_byte_array {
    void* data;
    std::size_t size;
};

typedef enum mpv_event_id {
    MPV_EVENT_NONE = 0,
    MPV_EVENT_SHUTDOWN = 1,
    MPV_EVENT_LOG_MESSAGE = 2,
    MPV_EVENT_GET_PROPERTY_REPLY = 3,
    MPV_EVENT_SET_PROPERTY_REPLY = 4,
    MPV_EVENT_COMMAND_REPLY = 5,
    MPV_EVENT_START_FILE = 6,
    MPV_EVENT_END_FILE = 7,
    MPV_EVENT_FILE_LOADED = 8,
    MPV_EVENT_VIDEO_RECONFIG = 17,
    MPV_EVENT_AUDIO_RECONFIG = 18,
    MPV_EVENT_SEEK = 20,
    MPV_EVENT_PLAYBACK_RESTART = 21,
    MPV_EVENT_PROPERTY_CHANGE = 22,
    MPV_EVENT_QUEUE_OVERFLOW = 24
} mpv_event_id;

typedef enum mpv_end_file_reason {
    MPV_END_FILE_REASON_EOF = 0,
    MPV_END_FILE_REASON_STOP = 2,
    MPV_END_FILE_REASON_QUIT = 3,
    MPV_END_FILE_REASON_ERROR = 4,
    MPV_END_FILE_REASON_REDIRECT = 5
} mpv_end_file_reason;

typedef struct mpv_event_property {
    const char* name;
    mpv_format format;
    void* data;
} mpv_event_property;

typedef struct mpv_event_end_file {
    mpv_end_file_reason reason;
    int error;
    std::int64_t playlist_entry_id;
    std::int64_t playlist_insert_id;
    int playlist_insert_num_entries;
} mpv_event_end_file;

typedef struct mpv_event {
    mpv_event_id event_id;
    int error;
    std::uint64_t reply_userdata;
    void* data;
} mpv_event;
}
#endif

namespace media {
namespace {

constexpr diagnostic::File kMpvDiagnosticFile = static_cast<diagnostic::File>(7);

inline diagnostic::Origin mpvOrigin(diagnostic::Cause cause, std::uint32_t line, const char* fn) noexcept {
    return diagnostic::Origin{cause, kMpvDiagnosticFile, line, fn};
}

#define MPV_ORIGIN(cause) mpvOrigin(::media::diagnostic::Cause::cause, __LINE__, __func__)

struct MpvApi {
    using ClientApiVersionFn = unsigned long (*)();
    using ErrorStringFn = const char* (*)(int);
    using FreeFn = void (*)(void*);
    using FreeNodeContentsFn = void (*)(mpv_node*);
    using CreateFn = mpv_handle* (*)();
    using InitializeFn = int (*)(mpv_handle*);
    using TerminateDestroyFn = void (*)(mpv_handle*);
    using SetOptionFn = int (*)(mpv_handle*, const char*, mpv_format, void*);
    using SetOptionStringFn = int (*)(mpv_handle*, const char*, const char*);
    using SetPropertyFn = int (*)(mpv_handle*, const char*, mpv_format, void*);
    using SetPropertyStringFn = int (*)(mpv_handle*, const char*, const char*);
    using GetPropertyFn = int (*)(mpv_handle*, const char*, mpv_format, void*);
    using GetPropertyStringFn = char* (*)(mpv_handle*, const char*);
    using CommandFn = int (*)(mpv_handle*, const char**);
    using CommandAsyncFn = int (*)(mpv_handle*, std::uint64_t, const char**);
    using ObservePropertyFn = int (*)(mpv_handle*, std::uint64_t, const char*, mpv_format);
    using WaitEventFn = mpv_event* (*)(mpv_handle*, double);
    using WakeupFn = void (*)(mpv_handle*);
    using SetWakeupCallbackFn = void (*)(mpv_handle*, void (*)(void*), void*);

    ClientApiVersionFn client_api_version{};
    ErrorStringFn error_string{};
    FreeFn free{};
    FreeNodeContentsFn free_node_contents{};
    CreateFn create{};
    InitializeFn initialize{};
    TerminateDestroyFn terminate_destroy{};
    SetOptionFn set_option{};
    SetOptionStringFn set_option_string{};
    SetPropertyFn set_property{};
    SetPropertyStringFn set_property_string{};
    GetPropertyFn get_property{};
    GetPropertyStringFn get_property_string{};
    CommandFn command{};
    CommandAsyncFn command_async{};
    ObservePropertyFn observe_property{};
    WaitEventFn wait_event{};
    WakeupFn wakeup{};
    SetWakeupCallbackFn set_wakeup_callback{};

    bool load(const win32::UniqueModule& module) noexcept {
        client_api_version = module.proc<ClientApiVersionFn>("mpv_client_api_version");
        error_string = module.proc<ErrorStringFn>("mpv_error_string");
        free = module.proc<FreeFn>("mpv_free");
        free_node_contents = module.proc<FreeNodeContentsFn>("mpv_free_node_contents");
        create = module.proc<CreateFn>("mpv_create");
        initialize = module.proc<InitializeFn>("mpv_initialize");
        terminate_destroy = module.proc<TerminateDestroyFn>("mpv_terminate_destroy");
        set_option = module.proc<SetOptionFn>("mpv_set_option");
        set_option_string = module.proc<SetOptionStringFn>("mpv_set_option_string");
        set_property = module.proc<SetPropertyFn>("mpv_set_property");
        set_property_string = module.proc<SetPropertyStringFn>("mpv_set_property_string");
        get_property = module.proc<GetPropertyFn>("mpv_get_property");
        get_property_string = module.proc<GetPropertyStringFn>("mpv_get_property_string");
        command = module.proc<CommandFn>("mpv_command");
        command_async = module.proc<CommandAsyncFn>("mpv_command_async");
        observe_property = module.proc<ObservePropertyFn>("mpv_observe_property");
        wait_event = module.proc<WaitEventFn>("mpv_wait_event");
        wakeup = module.proc<WakeupFn>("mpv_wakeup");
        set_wakeup_callback = module.proc<SetWakeupCallbackFn>("mpv_set_wakeup_callback");
        return client_api_version && error_string && free && free_node_contents &&
               create && initialize && terminate_destroy && set_option && set_option_string &&
               set_property && set_property_string && get_property && get_property_string &&
               command && command_async && observe_property && wait_event && wakeup &&
               set_wakeup_callback;
    }
};

struct UniqueMpvNode {
    const MpvApi* api{};
    mpv_node node{};
    ~UniqueMpvNode() noexcept {
        if (api && api->free_node_contents && node.format != MPV_FORMAT_NONE) {
            api->free_node_contents(&node);
        }
    }
};

enum PropertyTag : std::uint64_t {
    kPropPause = 1,
    kPropEofReached = 2,
    kPropCoreIdle = 3,
    kPropDuration = 4,
    kPropTimePos = 5,
    kPropSpeed = 6,
    kPropVolume = 7,
    kPropMute = 8,
    kPropVideoWidth = 9,
    kPropVideoHeight = 10,
    kPropVideoCodec = 11,
    kPropAudioCodec = 12,
    kPropAudioChannels = 13,
    kPropAudioRate = 14,
    kPropTrackList = 15,
    kPropChapterList = 16,
    kPropChapter = 17,
    kPropMediaTitle = 18,
};

// mpv 0.39+ NVIDIA RTX Video Super Resolution via Direct3D 11 Video Processor.
// Toggle-only: quality/strength remains exclusively controlled by the NVIDIA App.
constexpr const char* kRtxVsrFilterSpec = "d3d11vpp=scale=2:scaling-mode=nvidia";

void copyFixedString(char* dst, std::size_t capacity, const char* src) noexcept {
    if (!dst || capacity == 0) return;
    std::memset(dst, 0, capacity);
    if (!src) return;
    std::size_t n = 0;
    while (n + 1 < capacity && src[n]) {
        const unsigned char c = static_cast<unsigned char>(src[n]);
        dst[n] = (c >= 32 && c < 127) ? static_cast<char>(c) : '_';
        ++n;
    }
    dst[n] = '\0';
}

} // namespace

struct MpvBackend::Impl {
    std::filesystem::path runtimeDir;
    win32::UniqueModule module;
    MpvApi api{};
    mpv_handle* handle{};
    unsigned long apiVersion{};

    HWND videoHost{};
    HWND controllerHwnd{};
    HWND childHost{};

    win32::UniqueHandle wakeupEvent;
    win32::UniqueHandle stopEvent;
    std::jthread eventThread;

    mutable std::mutex mutex;
    Snapshot snapshot;
    std::vector<Track> audioTracks;
    std::vector<Track> subtitleTracks;
    std::vector<Track> videoTracks;
    std::vector<Track> chapters;
    directshow_detail::ActiveFormats formats{};
    long videoWidth{};
    long videoHeight{};
    int activeChapter{-1};
    bool fileLoaded{};
    bool pausedFlag{};
    bool eofFlag{};
    bool rtxRequested{};
    bool rtxRendererActive{};
    bool rtxAvailable{};
    int desiredVolume{70};
    bool desiredMuted{false};
    double desiredRate{1.0};

    std::atomic<bool> shuttingDown{false};
    rtx::Output rtxOutput;
    std::function<void()> notifyCallback;
    diagnostic::Sink diagnosticSink;

    static void wakeupCallback(void* context) noexcept {
        // Per libmpv client.h: NEVER call any mpv_* API inside the wakeup callback.
        if (!context) return;
        auto* self = static_cast<Impl*>(context);
        if (self->wakeupEvent) {
            SetEvent(self->wakeupEvent.get());
        }
    }

    void signalUi() const noexcept {
        std::function<void()> cb;
        {
            std::lock_guard lock(mutex);
            cb = notifyCallback;
        }
        if (cb) {
            ffi::guardVoid("MpvBackend::signalUi", [&] { cb(); });
        }
    }

    bool applyRtxFilterLocked(bool enable) noexcept {
        if (!handle) return false;
        if (enable) {
            const char* cmd[] = {"vf", "set", kRtxVsrFilterSpec, nullptr};
            const int rc = api.command(handle, cmd);
            rtxRequested = true;
            rtxRendererActive = (rc >= 0);
            return rtxRendererActive;
        }
        const char* cmd[] = {"vf", "remove", kRtxVsrFilterSpec, nullptr};
        (void)api.command(handle, cmd);
        rtxRequested = false;
        rtxRendererActive = false;
        return true;
    }

    void refreshRtxEligibility() noexcept {
        long w = 0;
        long h = 0;
        HWND host = nullptr;
        {
            std::lock_guard lock(mutex);
            w = videoWidth;
            h = videoHeight;
            host = controllerHwnd ? controllerHwnd : videoHost;
        }
        const bool eligible = host != nullptr && rtx::eligibleForWindow(host, w, h);
        bool needClearFilter = false;
        bool needEnableFilter = false;
        {
            std::lock_guard lock(mutex);
            rtxAvailable = eligible;
            if (!eligible && rtxRendererActive) {
                needClearFilter = true;
            } else if (eligible && rtxRequested && !rtxRendererActive) {
                needEnableFilter = true;
            }
        }
        if (needClearFilter || needEnableFilter) {
            std::lock_guard lock(mutex);
            if (needClearFilter) {
                (void)applyRtxFilterLocked(false);
            } else if (needEnableFilter) {
                (void)applyRtxFilterLocked(true);
            }
        }
    }

    void parseTrackListNode(const mpv_node& node) {
        if (node.format != MPV_FORMAT_NODE_ARRAY || !node.u.list) return;
        std::vector<Track> audios;
        std::vector<Track> subs;
        std::vector<Track> videos;
        int selectedAudioId = (std::numeric_limits<int>::min)();

        for (int i = 0; i < node.u.list->num; ++i) {
            const mpv_node& item = node.u.list->values[i];
            if (item.format != MPV_FORMAT_NODE_MAP || !item.u.list) continue;
            std::string type;
            std::string title;
            std::string lang;
            std::string codec;
            std::int64_t id = -1;
            bool selected = false;

            for (int k = 0; k < item.u.list->num; ++k) {
                const char* key = item.u.list->keys ? item.u.list->keys[k] : nullptr;
                const mpv_node& val = item.u.list->values[k];
                if (!key) continue;
                if (std::strcmp(key, "type") == 0 && val.format == MPV_FORMAT_STRING && val.u.string) {
                    type = val.u.string;
                } else if (std::strcmp(key, "title") == 0 && val.format == MPV_FORMAT_STRING && val.u.string) {
                    title = val.u.string;
                } else if (std::strcmp(key, "lang") == 0 && val.format == MPV_FORMAT_STRING && val.u.string) {
                    lang = val.u.string;
                } else if (std::strcmp(key, "codec") == 0 && val.format == MPV_FORMAT_STRING && val.u.string) {
                    codec = val.u.string;
                } else if (std::strcmp(key, "id") == 0 && val.format == MPV_FORMAT_INT64) {
                    id = val.u.int64;
                } else if (std::strcmp(key, "selected") == 0 && val.format == MPV_FORMAT_FLAG) {
                    selected = (val.u.flag != 0);
                }
            }

            if (id < 0 || id > (std::numeric_limits<int>::max)()) continue;
            std::string label;
            if (!title.empty()) {
                label = title;
                if (!lang.empty()) label += " (" + lang + ")";
            } else if (!lang.empty()) {
                label = lang;
                if (!codec.empty()) label += " [" + codec + "]";
            } else if (!codec.empty()) {
                label = "Track " + std::to_string(id) + " [" + codec + "]";
            } else {
                label = "Track " + std::to_string(id);
            }
            std::wstring wideLabel = utf16(label);
            if (wideLabel.empty()) wideLabel = L"Track " + std::to_wstring(id);
            Track track{static_cast<int>(id), std::move(wideLabel), selected};

            if (type == "audio") {
                if (selected) selectedAudioId = track.id;
                audios.push_back(std::move(track));
            } else if (type == "sub") {
                subs.push_back(std::move(track));
            } else if (type == "video") {
                videos.push_back(std::move(track));
            }
        }

        // Prepend a synthetic "Off" subtitle entry if subtitles exist and none selected.
        const bool anySubSelected = std::any_of(subs.begin(), subs.end(),
                                                [](const Track& t) { return t.selected; });
        subs.insert(subs.begin(), Track{-1, L"Off", !anySubSelected});

        std::lock_guard lock(mutex);
        audioTracks = std::move(audios);
        subtitleTracks = std::move(subs);
        videoTracks = std::move(videos);
        (void)selectedAudioId;
    }

    void parseChapterListNode(const mpv_node& node) {
        if (node.format != MPV_FORMAT_NODE_ARRAY || !node.u.list) return;
        std::vector<Track> parsed;
        int current = -1;
        {
            std::lock_guard lock(mutex);
            current = activeChapter;
        }
        for (int i = 0; i < node.u.list->num; ++i) {
            const mpv_node& item = node.u.list->values[i];
            std::string title;
            if (item.format == MPV_FORMAT_NODE_MAP && item.u.list) {
                for (int k = 0; k < item.u.list->num; ++k) {
                    const char* key = item.u.list->keys ? item.u.list->keys[k] : nullptr;
                    const mpv_node& val = item.u.list->values[k];
                    if (key && std::strcmp(key, "title") == 0 &&
                        val.format == MPV_FORMAT_STRING && val.u.string) {
                        title = val.u.string;
                    }
                }
            }
            std::wstring label = title.empty()
                ? (L"Chapter " + std::to_wstring(i + 1))
                : utf16(title);
            parsed.push_back(Track{i, std::move(label), i == current});
        }
        std::lock_guard lock(mutex);
        chapters = std::move(parsed);
    }

    void handlePropertyChange(const mpv_event_property& prop, std::uint64_t tag, bool& dirty) {
        switch (tag) {
        case kPropPause:
            if (prop.format == MPV_FORMAT_FLAG && prop.data) {
                const bool paused = (*static_cast<const int*>(prop.data) != 0);
                std::lock_guard lock(mutex);
                pausedFlag = paused;
                if (fileLoaded && snapshot.status != Status::error &&
                    snapshot.status != Status::ended && snapshot.status != Status::stopped) {
                    snapshot.status = paused ? Status::paused : Status::playing;
                    dirty = true;
                }
            }
            break;
        case kPropEofReached:
            if (prop.format == MPV_FORMAT_FLAG && prop.data) {
                const bool reached = (*static_cast<const int*>(prop.data) != 0);
                std::lock_guard lock(mutex);
                eofFlag = reached;
                if (reached && snapshot.status != Status::error) {
                    snapshot.status = Status::ended;
                    dirty = true;
                }
            }
            break;
        case kPropDuration:
            if (prop.format == MPV_FORMAT_DOUBLE && prop.data) {
                const double dur = *static_cast<const double*>(prop.data);
                if (std::isfinite(dur) && dur >= 0.0) {
                    std::lock_guard lock(mutex);
                    snapshot.duration = dur;
                    dirty = true;
                }
            }
            break;
        case kPropTimePos:
            if (prop.format == MPV_FORMAT_DOUBLE && prop.data) {
                const double pos = *static_cast<const double*>(prop.data);
                if (std::isfinite(pos) && pos >= 0.0) {
                    std::lock_guard lock(mutex);
                    snapshot.position = pos;
                }
            }
            break;
        case kPropSpeed:
            if (prop.format == MPV_FORMAT_DOUBLE && prop.data) {
                const double spd = *static_cast<const double*>(prop.data);
                if (validPlaybackRate(spd)) {
                    std::lock_guard lock(mutex);
                    snapshot.rate = spd;
                    dirty = true;
                }
            }
            break;
        case kPropVolume:
            if (prop.format == MPV_FORMAT_DOUBLE && prop.data) {
                const double vol = *static_cast<const double*>(prop.data);
                if (std::isfinite(vol)) {
                    std::lock_guard lock(mutex);
                    snapshot.volume = std::clamp(static_cast<int>(std::lround(vol)), 0, 100);
                    dirty = true;
                }
            }
            break;
        case kPropMute:
            if (prop.format == MPV_FORMAT_FLAG && prop.data) {
                const bool muted = (*static_cast<const int*>(prop.data) != 0);
                std::lock_guard lock(mutex);
                snapshot.muted = muted;
                dirty = true;
            }
            break;
        case kPropVideoWidth:
            if (prop.format == MPV_FORMAT_INT64 && prop.data) {
                const auto w = *static_cast<const std::int64_t*>(prop.data);
                {
                    std::lock_guard lock(mutex);
                    videoWidth = (w > 0 && w <= 32768) ? static_cast<long>(w) : 0;
                }
                refreshRtxEligibility();
                dirty = true;
            }
            break;
        case kPropVideoHeight:
            if (prop.format == MPV_FORMAT_INT64 && prop.data) {
                const auto h = *static_cast<const std::int64_t*>(prop.data);
                {
                    std::lock_guard lock(mutex);
                    videoHeight = (h > 0 && h <= 32768) ? static_cast<long>(h) : 0;
                }
                refreshRtxEligibility();
                dirty = true;
            }
            break;
        case kPropVideoCodec:
            if (prop.format == MPV_FORMAT_STRING && prop.data) {
                const char* value = *static_cast<const char* const*>(prop.data);
                std::lock_guard lock(mutex);
                copyFixedString(formats.decoder, sizeof(formats.decoder),
                                (value && *value) ? "libmpv-d3d11va" : "libmpv");
            }
            break;
        case kPropAudioCodec:
            if (prop.format == MPV_FORMAT_STRING && prop.data) {
                const char* value = *static_cast<const char* const*>(prop.data);
                std::lock_guard lock(mutex);
                copyFixedString(formats.codec, sizeof(formats.codec), value);
            }
            break;
        case kPropAudioChannels:
            if (prop.format == MPV_FORMAT_INT64 && prop.data) {
                const auto ch = *static_cast<const std::int64_t*>(prop.data);
                std::lock_guard lock(mutex);
                if (ch > 0 && ch <= 32) {
                    formats.decodedChannels = static_cast<int>(ch);
                    formats.outputChannels = static_cast<int>(ch);
                    formats.stereoFold = (ch <= 2) ? 0 : -1;
                }
            }
            break;
        case kPropAudioRate:
            if (prop.format == MPV_FORMAT_INT64 && prop.data) {
                const auto rate = *static_cast<const std::int64_t*>(prop.data);
                std::lock_guard lock(mutex);
                if (rate > 0 && rate <= 768000) {
                    formats.sampleRate = static_cast<int>(rate);
                }
            }
            break;
        case kPropTrackList:
            if (prop.format == MPV_FORMAT_NODE && prop.data) {
                parseTrackListNode(*static_cast<const mpv_node*>(prop.data));
                dirty = true;
            }
            break;
        case kPropChapterList:
            if (prop.format == MPV_FORMAT_NODE && prop.data) {
                parseChapterListNode(*static_cast<const mpv_node*>(prop.data));
                dirty = true;
            }
            break;
        case kPropChapter:
            if (prop.format == MPV_FORMAT_INT64 && prop.data) {
                const auto ch = *static_cast<const std::int64_t*>(prop.data);
                std::lock_guard lock(mutex);
                activeChapter = static_cast<int>(ch);
                for (auto& entry : chapters) {
                    entry.selected = (entry.id == activeChapter);
                }
                dirty = true;
            }
            break;
        case kPropMediaTitle:
            if (prop.format == MPV_FORMAT_STRING && prop.data) {
                const char* value = *static_cast<const char* const*>(prop.data);
                if (value && *value) {
                    std::wstring w = utf16(value);
                    if (!w.empty()) {
                        std::lock_guard lock(mutex);
                        snapshot.title = std::move(w);
                        dirty = true;
                    }
                }
            }
            break;
        default:
            break;
        }
    }

    void drainEvents() noexcept {
        bool dirty = false;
        ffi::guardVoid("MpvBackend::drainEvents", [&] {
            while (!shuttingDown.load(std::memory_order_acquire) && handle) {
                mpv_event* ev = api.wait_event(handle, 0.0);
                if (!ev || ev->event_id == MPV_EVENT_NONE) break;
                switch (ev->event_id) {
                case MPV_EVENT_START_FILE: {
                    std::lock_guard lock(mutex);
                    fileLoaded = false;
                    eofFlag = false;
                    snapshot.status = Status::opening;
                    snapshot.error.clear();
                    dirty = true;
                    break;
                }
                case MPV_EVENT_FILE_LOADED: {
                    {
                        std::lock_guard lock(mutex);
                        fileLoaded = true;
                        snapshot.status = pausedFlag ? Status::paused : Status::playing;
                        dirty = true;
                    }
                    refreshRtxEligibility();
                    break;
                }
                case MPV_EVENT_VIDEO_RECONFIG: {
                    refreshRtxEligibility();
                    dirty = true;
                    break;
                }
                case MPV_EVENT_PLAYBACK_RESTART: {
                    std::lock_guard lock(mutex);
                    if (fileLoaded && snapshot.status != Status::error && snapshot.status != Status::ended) {
                        snapshot.status = pausedFlag ? Status::paused : Status::playing;
                        dirty = true;
                    }
                    break;
                }
                case MPV_EVENT_END_FILE: {
                    if (ev->data) {
                        const auto& end = *static_cast<const mpv_event_end_file*>(ev->data);
                        std::lock_guard lock(mutex);
                        if (end.reason == MPV_END_FILE_REASON_EOF) {
                            snapshot.status = Status::ended;
                            eofFlag = true;
                        } else if (end.reason == MPV_END_FILE_REASON_ERROR) {
                            snapshot.status = Status::error;
                            const char* text = api.error_string(end.error);
                            snapshot.error = (text && *text)
                                ? (L"libmpv playback failed: " + utf16(text))
                                : L"libmpv playback failed.";
                            auto origin = MPV_ORIGIN(decoderOrOutput)
                                .with(diagnostic::Code::win32, static_cast<std::uint32_t>(std::abs(end.error)));
                            snapshot.origin = origin;
                            diagnosticSink.publish(origin);
                        } else if (end.reason == MPV_END_FILE_REASON_STOP ||
                                   end.reason == MPV_END_FILE_REASON_QUIT) {
                            if (snapshot.status != Status::error) {
                                snapshot.status = Status::stopped;
                            }
                        }
                        dirty = true;
                    }
                    break;
                }
                case MPV_EVENT_PROPERTY_CHANGE: {
                    if (ev->data) {
                        handlePropertyChange(
                            *static_cast<const mpv_event_property*>(ev->data),
                            ev->reply_userdata,
                            dirty);
                    }
                    break;
                }
                case MPV_EVENT_SHUTDOWN: {
                    shuttingDown.store(true, std::memory_order_release);
                    dirty = true;
                    break;
                }
                default:
                    break;
                }
            }
        });
        if (dirty) {
            signalUi();
        }
    }

    void eventLoop() noexcept {
        HANDLE handles[2] = {stopEvent.get(), wakeupEvent.get()};
        while (!shuttingDown.load(std::memory_order_acquire)) {
            // Drain any events queued prior to waiting so we never miss a signal.
            drainEvents();
            if (shuttingDown.load(std::memory_order_acquire)) break;
            const DWORD waited = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            if (waited == WAIT_OBJECT_0 || waited == WAIT_FAILED) {
                break;
            }
        }
    }

    void destroyChildHost() noexcept {
        if (childHost && IsWindow(childHost)) {
            DestroyWindow(childHost);
        }
        childHost = nullptr;
    }

    void teardown() noexcept {
        shuttingDown.store(true, std::memory_order_release);
        if (stopEvent) SetEvent(stopEvent.get());
        if (handle && api.wakeup) api.wakeup(handle);
        if (eventThread.joinable()) {
            eventThread.join();
        }
        if (handle) {
            if (api.set_wakeup_callback) {
                api.set_wakeup_callback(handle, nullptr, nullptr);
            }
            if (api.terminate_destroy) {
                api.terminate_destroy(handle);
            }
            handle = nullptr;
        }
        destroyChildHost();
        wakeupEvent.reset();
        stopEvent.reset();
        {
            std::lock_guard lock(mutex);
            snapshot.status = Status::stopped;
            snapshot.position = 0.0;
            snapshot.duration = 0.0;
            audioTracks.clear();
            subtitleTracks.clear();
            videoTracks.clear();
            chapters.clear();
            videoWidth = 0;
            videoHeight = 0;
            fileLoaded = false;
            pausedFlag = false;
            eofFlag = false;
            rtxAvailable = false;
            rtxRendererActive = false;
        }
        // Release libmpv-2.dll cleanly so non-mpv sessions keep zero mpv memory.
        api = {};
        apiVersion = 0;
        module.reset();
    }
};

MpvBackend::MpvBackend(std::filesystem::path runtime)
    : impl_(std::make_unique<Impl>()) {
    impl_->runtimeDir = std::move(runtime);
}

MpvBackend::~MpvBackend() {
    shutdown();
}

const wchar_t* MpvBackend::id() const { return L"mpv"; }
const wchar_t* MpvBackend::name() const { return L"libmpv (gpu-next)"; }

Capabilities MpvBackend::capabilities() const {
    return Capabilities{
        .externalSubtitles = true,
        .videoSnapshot = true,
        .frameStep = true,
        .chapters = true,
        .timingDelays = true,
        .nativeSettings = false,
    };
}

void MpvBackend::setStateChangedCallback(StateChangedCallback callback) {
    stateChangedCallback_ = callback;
    if (impl_) {
        std::lock_guard lock(impl_->mutex);
        impl_->notifyCallback = std::move(callback);
    }
}

bool MpvBackend::open(const std::wstring& path, HWND video, HWND controller, std::wstring& error) {
    error.clear();
    openingOrigin_ = {};
    shutdown();

    return ffi::guard("MpvBackend::open", [&]() -> bool {
        if (path.empty() || path.find(L'\0') != std::wstring::npos) {
            error = L"Choose a valid media file or stream.";
            openingOrigin_ = MPV_ORIGIN(sourceRejected);
            return false;
        }

        const auto dllPath = impl_->runtimeDir / L"libmpv-2.dll";
        impl_->module.reset(backend_runtime::loadModule(dllPath));
        if (!impl_->module) {
            const DWORD err = GetLastError();
            error = L"The libmpv runtime (libmpv-2.dll) could not be loaded.";
            openingOrigin_ = MPV_ORIGIN(runtimeMissing).with(diagnostic::Code::win32, err);
            return false;
        }
        if (!impl_->api.load(impl_->module)) {
            const DWORD err = GetLastError();
            impl_->module.reset();
            error = L"The libmpv runtime is missing required client API exports.";
            openingOrigin_ = MPV_ORIGIN(runtimeMissing).with(diagnostic::Code::win32, err);
            return false;
        }
        impl_->apiVersion = impl_->api.client_api_version();

        // Required by libmpv client.h prior to mpv_create().
        std::setlocale(LC_NUMERIC, "C");

        impl_->handle = impl_->api.create();
        if (!impl_->handle) {
            impl_->teardown();
            error = L"Could not create the libmpv playback context.";
            openingOrigin_ = MPV_ORIGIN(initialization);
            return false;
        }

        impl_->videoHost = video;
        impl_->controllerHwnd = controller;
        impl_->diagnosticSink = diagnosticSink_;
        {
            std::lock_guard lock(impl_->mutex);
            impl_->notifyCallback = stateChangedCallback_;
        }

        // Create a dedicated child HWND under the host when embedding.
        HWND embedTarget = video;
        if (video && IsWindow(video)) {
            RECT rect{};
            GetClientRect(controller && IsWindow(controller) ? controller : video, &rect);
            const int w = std::max<int>(1, rect.right - rect.left);
            const int h = std::max<int>(1, rect.bottom - rect.top);
            impl_->childHost = CreateWindowExW(
                0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                0, 0, w, h, video, nullptr, nullptr, nullptr);
            if (impl_->childHost) {
                embedTarget = impl_->childHost;
            }
        }

        auto setOpt = [&](const char* key, const char* val) {
            (void)impl_->api.set_option_string(impl_->handle, key, val);
        };

        if (embedTarget && IsWindow(embedTarget)) {
            std::int64_t wid = static_cast<std::int64_t>(reinterpret_cast<std::intptr_t>(embedTarget));
            (void)impl_->api.set_option(impl_->handle, "wid", MPV_FORMAT_INT64, &wid);
        }

        // Core HDR / Dolby Vision / libplacebo / D3D11VA hardware pipeline.
        setOpt("vo", "gpu-next");
        setOpt("gpu-api", "d3d11");
        setOpt("hwdec", "d3d11va");
        setOpt("hwdec-codecs", "all");
        setOpt("target-colorspace-hint", "yes");
        setOpt("tone-mapping", "auto");
        // Use exact static + dynamic ST.2094-40/Dolby Vision metadata without
        // allocating multi-frame 4K FP16 compute-peak SSBO/FBO staging pools.
        setOpt("hdr-compute-peak", "no");
        setOpt("d3d11-output-csp", "auto");
        // 10-bit RGB10A2 (4 B/px) halves swapchain/FBO memory vs 8 B/px RGBA16F
        // while preserving full 10-bit PQ HDR / Dolby Vision precision.
        setOpt("d3d11-output-format", "rgb10_a2");
        setOpt("video-sync", "audio");

        // Sub-100 MB single-process memory budget tuning.
        setOpt("hwdec-extra-frames", "2");
        setOpt("swapchain-depth", "2");
        setOpt("demuxer-max-bytes", "4MiB");
        setOpt("demuxer-max-back-bytes", "1MiB");
        setOpt("vd-lavc-threads", "1");
        setOpt("ad-lavc-threads", "1");
        setOpt("cache", "auto");
        setOpt("cache-secs", "1");
        setOpt("demuxer-readahead-secs", "1");
        setOpt("icc-cache", "no");
        setOpt("gpu-shader-cache", "no");

        // Audio & subtitle standards (Dolby TrueHD/Atmos/E-AC-3/DTS + ASS/PGS).
        setOpt("ao", "wasapi");
        setOpt("audio-channels", "auto-safe");
        setOpt("audio-normalize-downmix", "yes");
        setOpt("sub-auto", "fuzzy");
        setOpt("sub-visibility", "yes");

        // Embedded player isolation (no scripts, no OSC, no keyboard hijacking).
        setOpt("config", "no");
        setOpt("load-scripts", "no");
        setOpt("ytdl", "no");
        setOpt("osc", "no");
        setOpt("osd-level", "0");
        setOpt("input-default-bindings", "no");
        setOpt("input-vo-keyboard", "no");
        setOpt("idle", "yes");
        setOpt("keep-open", "no");

        // Seed pre-open audio controls cleanly.
        {
            std::lock_guard lock(impl_->mutex);
            double vol = static_cast<double>(std::clamp(impl_->desiredVolume, 0, 100));
            int muted = impl_->desiredMuted ? 1 : 0;
            double spd = validPlaybackRate(impl_->desiredRate) ? impl_->desiredRate : 1.0;
            (void)impl_->api.set_option(impl_->handle, "volume", MPV_FORMAT_DOUBLE, &vol);
            (void)impl_->api.set_option(impl_->handle, "mute", MPV_FORMAT_FLAG, &muted);
            (void)impl_->api.set_option(impl_->handle, "speed", MPV_FORMAT_DOUBLE, &spd);
        }

        const int initRc = impl_->api.initialize(impl_->handle);
        if (initRc < 0) {
            const char* msg = impl_->api.error_string(initRc);
            error = (msg && *msg)
                ? (L"Could not initialize libmpv: " + utf16(msg))
                : L"Could not initialize libmpv.";
            openingOrigin_ = MPV_ORIGIN(initialization)
                .with(diagnostic::Code::win32, static_cast<std::uint32_t>(std::abs(initRc)));
            impl_->teardown();
            return false;
        }

        // Observe properties for 100% event-driven state synchronization.
        auto obs = [&](std::uint64_t tag, const char* prop, mpv_format fmt) {
            (void)impl_->api.observe_property(impl_->handle, tag, prop, fmt);
        };
        obs(kPropPause, "pause", MPV_FORMAT_FLAG);
        obs(kPropEofReached, "eof-reached", MPV_FORMAT_FLAG);
        obs(kPropCoreIdle, "core-idle", MPV_FORMAT_FLAG);
        obs(kPropDuration, "duration", MPV_FORMAT_DOUBLE);
        obs(kPropTimePos, "time-pos", MPV_FORMAT_DOUBLE);
        obs(kPropSpeed, "speed", MPV_FORMAT_DOUBLE);
        obs(kPropVolume, "volume", MPV_FORMAT_DOUBLE);
        obs(kPropMute, "mute", MPV_FORMAT_FLAG);
        obs(kPropVideoWidth, "video-params/dw", MPV_FORMAT_INT64);
        obs(kPropVideoHeight, "video-params/dh", MPV_FORMAT_INT64);
        obs(kPropVideoCodec, "video-codec", MPV_FORMAT_STRING);
        obs(kPropAudioCodec, "audio-codec-name", MPV_FORMAT_STRING);
        obs(kPropAudioChannels, "audio-params/channel-count", MPV_FORMAT_INT64);
        obs(kPropAudioRate, "audio-params/samplerate", MPV_FORMAT_INT64);
        obs(kPropTrackList, "track-list", MPV_FORMAT_NODE);
        obs(kPropChapterList, "chapter-list", MPV_FORMAT_NODE);
        obs(kPropChapter, "chapter", MPV_FORMAT_INT64);
        obs(kPropMediaTitle, "media-title", MPV_FORMAT_STRING);

        impl_->wakeupEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        impl_->stopEvent.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!impl_->wakeupEvent || !impl_->stopEvent) {
            error = L"Could not allocate libmpv event synchronization handles.";
            openingOrigin_ = MPV_ORIGIN(initialization).with(diagnostic::Code::win32, GetLastError());
            impl_->teardown();
            return false;
        }

        {
            std::lock_guard lock(impl_->mutex);
            impl_->snapshot = {};
            impl_->snapshot.status = Status::opening;
            impl_->snapshot.path = path;
            impl_->snapshot.title = std::filesystem::path(path).filename().wstring();
            impl_->snapshot.volume = impl_->desiredVolume;
            impl_->snapshot.muted = impl_->desiredMuted;
            impl_->snapshot.rate = impl_->desiredRate;
            copyFixedString(impl_->formats.decoder, sizeof(impl_->formats.decoder), "libmpv");
        }

        impl_->shuttingDown.store(false, std::memory_order_release);
        impl_->api.set_wakeup_callback(impl_->handle, &Impl::wakeupCallback, impl_.get());
        impl_->eventThread = std::jthread([raw = impl_.get()] { raw->eventLoop(); });

        const std::string utf8Path = utf8(path);
        if (utf8Path.empty()) {
            error = L"The media path could not be encoded as UTF-8.";
            openingOrigin_ = MPV_ORIGIN(sourceRejected);
            impl_->teardown();
            return false;
        }
        const char* cmd[] = {"loadfile", utf8Path.c_str(), "replace", nullptr};
        const int loadRc = impl_->api.command_async(impl_->handle, 0, cmd);
        if (loadRc < 0) {
            const char* msg = impl_->api.error_string(loadRc);
            error = (msg && *msg)
                ? (L"libmpv rejected the media source: " + utf16(msg))
                : L"libmpv rejected the media source.";
            openingOrigin_ = MPV_ORIGIN(sourceRejected)
                .with(diagnostic::Code::win32, static_cast<std::uint32_t>(std::abs(loadRc)));
            impl_->teardown();
            return false;
        }

        return true;
    }, false);
}

Snapshot MpvBackend::poll() {
    std::lock_guard lock(impl_->mutex);
    return impl_->snapshot;
}

void MpvBackend::play() {
    (void)submitTransport(false);
}

void MpvBackend::pause() {
    (void)submitTransport(true);
}

void MpvBackend::stop() {
    (void)submitStop();
}

void MpvBackend::seek(double seconds) {
    (void)submitSeek(seconds);
}

bool MpvBackend::scrub(double seconds, bool final) {
    return bool(submitScrub(seconds, final));
}

void MpvBackend::volume(int value) {
    (void)submitVolume(value);
}

void MpvBackend::mute(bool value) {
    (void)submitMute(value);
}

void MpvBackend::rate(double value) {
    (void)submitRate(value);
}

std::vector<Track> MpvBackend::audioTracks() {
    std::lock_guard lock(impl_->mutex);
    return impl_->audioTracks;
}

std::vector<Track> MpvBackend::subtitleTracks() {
    std::lock_guard lock(impl_->mutex);
    return impl_->subtitleTracks;
}

void MpvBackend::audioTrack(int id) {
    (void)submitAudioTrack(id);
}

void MpvBackend::subtitleTrack(int id) {
    (void)submitSubtitleTrack(id);
}

void MpvBackend::resize(int width, int height) {
    if (width <= 0 || height <= 0) return;
    if (impl_->childHost && IsWindow(impl_->childHost)) {
        SetWindowPos(impl_->childHost, nullptr, 0, 0, width, height,
                     SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE);
    }
}

void MpvBackend::settings(HWND) {}

void MpvBackend::shutdown() {
    if (impl_) {
        impl_->teardown();
    }
}

bool MpvBackend::addSubtitle(const std::wstring& path) {
    if (!impl_->handle || path.empty()) return false;
    return ffi::guard("MpvBackend::addSubtitle", [&]() -> bool {
        const std::string encoded = utf8(path);
        if (encoded.empty()) return false;
        const char* cmd[] = {"sub-add", encoded.c_str(), "select", nullptr};
        return impl_->api.command_async(impl_->handle, 0, cmd) >= 0;
    }, false);
}

bool MpvBackend::snapshot(const std::wstring& path) {
    if (!impl_->handle || path.empty()) return false;
    return ffi::guard("MpvBackend::snapshot", [&]() -> bool {
        const std::string encoded = utf8(path);
        if (encoded.empty()) return false;
        const char* cmd[] = {"screenshot-to-file", encoded.c_str(), "subtitles", nullptr};
        return impl_->api.command(impl_->handle, cmd) >= 0;
    }, false);
}

void MpvBackend::nextFrame() {
    if (!impl_->handle) return;
    const char* cmd[] = {"frame-step", nullptr};
    (void)impl_->api.command_async(impl_->handle, 0, cmd);
}

void MpvBackend::chapter(int direction) {
    if (!impl_->handle || direction == 0) return;
    const char* delta = direction > 0 ? "1" : "-1";
    const char* cmd[] = {"add", "chapter", delta, nullptr};
    (void)impl_->api.command_async(impl_->handle, 0, cmd);
}

std::shared_future<NavigationChoices> MpvBackend::requestNavigation() {
    std::promise<NavigationChoices> promise;
    NavigationChoices choices;
    {
        std::lock_guard lock(impl_->mutex);
        choices.videoTracks = impl_->videoTracks;
        choices.chapters = impl_->chapters;
        choices.received = (impl_->handle != nullptr);
    }
    promise.set_value(std::move(choices));
    return promise.get_future().share();
}

bool MpvBackend::selectNavigation(NavigationKind kind, int id, int) {
    if (!impl_->handle) return false;
    return ffi::guard("MpvBackend::selectNavigation", [&]() -> bool {
        if (kind == NavigationKind::videoTrack) {
            if (id < 0) return impl_->api.set_property_string(impl_->handle, "vid", "no") >= 0;
            const std::string s = std::to_string(id);
            return impl_->api.set_property_string(impl_->handle, "vid", s.c_str()) >= 0;
        }
        if (kind == NavigationKind::chapter && id >= 0) {
            std::int64_t ch = id;
            return impl_->api.set_property(impl_->handle, "chapter", MPV_FORMAT_INT64, &ch) >= 0;
        }
        return false;
    }, false);
}

void MpvBackend::audioDelay(long long microseconds) {
    (void)setTimingDelay(timing::Target::audio, microseconds);
}

void MpvBackend::subtitleDelay(long long microseconds) {
    (void)setTimingDelay(timing::Target::subtitles, microseconds);
}

timing::Outcome MpvBackend::setTimingDelay(timing::Target target, std::int64_t microseconds) {
    if (!impl_->handle) return timing::Outcome::unavailable;
    double seconds = static_cast<double>(microseconds) / 1'000'000.0;
    const char* prop = (target == timing::Target::audio) ? "audio-delay" : "sub-delay";
    return impl_->api.set_property(impl_->handle, prop, MPV_FORMAT_DOUBLE, &seconds) >= 0
        ? timing::Outcome::accepted
        : timing::Outcome::failed;
}

std::uint32_t MpvBackend::rtxStatus() const {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->rtxAvailable) return 0u;
    return rtx::available |
           (impl_->rtxRequested ? rtx::requested : 0u) |
           (impl_->rtxRendererActive ? rtx::rendererEnabled : 0u);
}

bool MpvBackend::prepareRtx(bool enable) {
    std::lock_guard lock(impl_->mutex);
    impl_->rtxRequested = enable;
    return true;
}

CommandAdmission MpvBackend::submitRtx(bool enable) {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->handle || !impl_->rtxAvailable) return {Admission::rejected};
    const bool ok = impl_->applyRtxFilterLocked(enable);
    return {ok ? Admission::applied : Admission::rejected};
}

CommandAdmission MpvBackend::submitTransport(bool paused) {
    if (!impl_->handle) return {Admission::rejected};
    int flag = paused ? 1 : 0;
    const int rc = impl_->api.set_property(impl_->handle, "pause", MPV_FORMAT_FLAG, &flag);
    return {rc >= 0 ? Admission::submitted : Admission::rejected};
}

CommandAdmission MpvBackend::submitStop() {
    if (!impl_->handle) return {Admission::applied};
    const char* cmd[] = {"stop", nullptr};
    const int rc = impl_->api.command_async(impl_->handle, 0, cmd);
    return {rc >= 0 ? Admission::submitted : Admission::rejected};
}

CommandAdmission MpvBackend::submitSeek(double seconds) {
    return submitScrub(seconds, true);
}

CommandAdmission MpvBackend::submitScrub(double seconds, bool final) {
    if (!impl_->handle || !std::isfinite(seconds) || seconds < 0.0) return {Admission::rejected};
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "%.6f", seconds);
    const char* mode = final ? "absolute+exact" : "absolute+keyframes";
    const char* cmd[] = {"seek", buf, mode, nullptr};
    const int rc = impl_->api.command_async(impl_->handle, 0, cmd);
    return {rc >= 0 ? Admission::submitted : Admission::rejected};
}

CommandAdmission MpvBackend::submitVolume(int value) {
    const int clamped = std::clamp(value, 0, 100);
    {
        std::lock_guard lock(impl_->mutex);
        impl_->desiredVolume = clamped;
    }
    if (!impl_->handle) return {Admission::applied};
    double vol = static_cast<double>(clamped);
    const int rc = impl_->api.set_property(impl_->handle, "volume", MPV_FORMAT_DOUBLE, &vol);
    return {rc >= 0 ? Admission::applied : Admission::rejected};
}

CommandAdmission MpvBackend::submitMute(bool value) {
    {
        std::lock_guard lock(impl_->mutex);
        impl_->desiredMuted = value;
    }
    if (!impl_->handle) return {Admission::applied};
    int flag = value ? 1 : 0;
    const int rc = impl_->api.set_property(impl_->handle, "mute", MPV_FORMAT_FLAG, &flag);
    return {rc >= 0 ? Admission::applied : Admission::rejected};
}

CommandAdmission MpvBackend::submitRate(double value) {
    if (!validPlaybackRate(value)) return {Admission::rejected};
    {
        std::lock_guard lock(impl_->mutex);
        impl_->desiredRate = value;
    }
    if (!impl_->handle) return {Admission::applied};
    double spd = value;
    const int rc = impl_->api.set_property(impl_->handle, "speed", MPV_FORMAT_DOUBLE, &spd);
    return {rc >= 0 ? Admission::applied : Admission::rejected};
}

CommandAdmission MpvBackend::submitAudioTrack(int id) {
    if (!impl_->handle) return {Admission::rejected};
    const std::string val = (id < 0) ? "no" : std::to_string(id);
    const int rc = impl_->api.set_property_string(impl_->handle, "aid", val.c_str());
    return {rc >= 0 ? Admission::submitted : Admission::rejected};
}

CommandAdmission MpvBackend::submitSubtitleTrack(int id) {
    if (!impl_->handle) return {Admission::rejected};
    const std::string val = (id < 0) ? "no" : std::to_string(id);
    const int rc = impl_->api.set_property_string(impl_->handle, "sid", val.c_str());
    return {rc >= 0 ? Admission::submitted : Admission::rejected};
}

directshow_detail::ActiveFormats MpvBackend::activeFormats() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->formats;
}

bool MpvBackend::isLibraryLoaded() const noexcept {
    return impl_ && static_cast<bool>(impl_->module);
}

bool MpvBackend::hasNativeHandle() const noexcept {
    return impl_ && impl_->handle != nullptr;
}

unsigned long MpvBackend::clientApiVersion() const noexcept {
    return impl_ ? impl_->apiVersion : 0ul;
}

std::unique_ptr<Backend> makeMpv(const std::filesystem::path& runtime) {
    return std::make_unique<MpvBackend>(runtime);
}

directshow_detail::ActiveFormats mpvActiveFormats(const Backend& backend) {
    if (const auto* mpv = dynamic_cast<const MpvBackend*>(&backend)) {
        return mpv->activeFormats();
    }
    return {};
}

namespace {
struct MpvAutoRegistrar {
    MpvAutoRegistrar() noexcept { registerMpvFactory(&makeMpv); }
} gMpvAutoRegistrar;
} // namespace

} // namespace media

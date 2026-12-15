#pragma once

#include <cstddef>
#include <cstdint>

struct Playback;
struct PlaybackFormats {
    char decoder[40], codec[32];
    int selectedAudio, decodedChannels, outputChannels, sampleRate, stereoFold;
};
static_assert(sizeof(PlaybackFormats) == 92 && alignof(PlaybackFormats) == 4);
static_assert(offsetof(PlaybackFormats, codec) == 40);
static_assert(offsetof(PlaybackFormats, selectedAudio) == 72);
static_assert(offsetof(PlaybackFormats, stereoFold) == 88);

struct NativeDiagnosticRecord {
    std::uint64_t generation, sequence, missed, ageMs;
    std::uint32_t engine, cause, severity, file, line, domain, code;
    char function[64];
};
static_assert(sizeof(NativeDiagnosticRecord) == 128 && alignof(NativeDiagnosticRecord) == 8);
static_assert(offsetof(NativeDiagnosticRecord, engine) == 32);
static_assert(offsetof(NativeDiagnosticRecord, function) == 60);

// Sanitized, primary-source facts. selected is one-based; zero means ambiguous/absent.
struct SourceProbe {
    std::uint32_t available, limited, bytesRead, reads, videos, audios, subtitles, selected, depth, width, height;
    std::uint32_t pq, hlg, dolbyVision, encrypted;
    char container[32], codec[32], audioCodec[32], transfer[32], primaries[32];
    char hdrFormat[96], hdrProfile[96], hdrCompatibility[96];
};
static_assert(sizeof(SourceProbe) == 508 && alignof(SourceProbe) == 4);
static_assert(offsetof(SourceProbe, container) == 60);
static_assert(offsetof(SourceProbe, hdrFormat) == 220);
static_assert(offsetof(SourceProbe, hdrCompatibility) == 412);

struct PlaybackState {
    std::uint64_t generation;
    std::uint64_t surfaceGeneration;
    std::uintptr_t surface;
    double position, duration, rate;
    std::uint32_t extent, status, capabilities;
    std::int32_t volume, muted, retired;
    wchar_t error[512];
};
static_assert(sizeof(PlaybackState) == 1096 && alignof(PlaybackState) == 8);
static_assert(offsetof(PlaybackState, position) == 24);
static_assert(offsetof(PlaybackState, extent) == 48);
static_assert(offsetof(PlaybackState, volume) == 60);
static_assert(offsetof(PlaybackState, error) == 72);

enum class PlaybackAction : std::uint32_t {
    play, pause, stop, seek, back10, forward30, volume, mute, rate,
    audioTrack, subtitleTrack, subtitleFile, snapshot, nextFrame,
    previousChapter, nextChapter, rendererSettings, audioDelay, subtitleDelay, rtxSuperResolution
};
static_assert(sizeof(PlaybackAction) == 4);

using TrackVisitor = void (*)(void*, std::int32_t, const wchar_t*, std::size_t, bool);
using HistoryVisitor = void (*)(void*, const wchar_t*, std::size_t);
enum class LibraryList : std::uint32_t { musicFolders, videoFolders, music, video, queue, playlists };
static_assert(sizeof(LibraryList) == 4);
using NavigationVisitor = void (*)(void*, std::uint32_t, std::int32_t, const wchar_t*, std::size_t, bool);
using BitmapRegionVisitor = void (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                                     const std::uint8_t*, std::size_t);
using StateChangedCallback = void (*)(void*) noexcept;

struct SubtitlePicture {
    std::uint64_t serial;
    std::uint32_t width, height;
};
static_assert(sizeof(SubtitlePicture) == 16 && alignof(SubtitlePicture) == 8);
static_assert(offsetof(SubtitlePicture, width) == 8);

struct NavigationState {
    std::uint64_t generation;
    std::int32_t title, interactive;
};
static_assert(sizeof(NavigationState) == 16 && alignof(NavigationState) == 8);
static_assert(offsetof(NavigationState, title) == 8);

struct ChromeFrame {
    float opacity;
    std::uint32_t interactive, animating;
};
static_assert(sizeof(ChromeFrame) == 12 && alignof(ChromeFrame) == 4);
static_assert(offsetof(ChromeFrame, interactive) == 4);

struct LoopMarkers {
    double start, end;
    std::uint32_t hasStart, active;
};
static_assert(sizeof(LoopMarkers) == 24 && alignof(LoopMarkers) == 8);
static_assert(offsetof(LoopMarkers, hasStart) == 16);

struct EqualizerConfig {
    std::int32_t enabled, preamp;
    std::int32_t bands[10];
};
static_assert(sizeof(EqualizerConfig) == 48 && alignof(EqualizerConfig) == 4);
static_assert(offsetof(EqualizerConfig, bands) == 8);

struct TransportLayout {
    double footerHeight, bottomInset, timelineInset, clockWidth, titleInset, titleSize;
    double artworkWidth, playSize, sideWidth, centerWidth;
    std::uint32_t visible;
};
static_assert(sizeof(TransportLayout) == 88 && alignof(TransportLayout) == 8);
static_assert(offsetof(TransportLayout, visible) == 80);

struct RingPalette {
    std::uint32_t colors[7];
    float offsets[7];
    float startY, endY;
    std::uint32_t count, background;
};
static_assert(sizeof(RingPalette) == 72 && alignof(RingPalette) == 4);
static_assert(offsetof(RingPalette, offsets) == 28);
static_assert(offsetof(RingPalette, count) == 64);

// Compiled backend adapter capability flags returned by mp_compiled_adapters().
inline constexpr std::uint32_t MP_ADAPTER_DIRECTSHOW = 1u << 0;
inline constexpr std::uint32_t MP_ADAPTER_VLC        = 1u << 1;
inline constexpr std::uint32_t MP_ADAPTER_MPV        = 1u << 2;
inline constexpr std::uint32_t MP_ADAPTER_MPC_COMPAT = 1u << 3;

extern "C" {
__declspec(dllexport) std::uint32_t mp_compiled_adapters() noexcept;
__declspec(dllexport) Playback* mp_create(void* owner, const wchar_t* runtimeRoot, const wchar_t* worker) noexcept;
__declspec(dllexport) void mp_destroy(Playback*) noexcept;
__declspec(dllexport) bool mp_set_mpc_runtime(Playback*, const wchar_t* directory) noexcept;
__declspec(dllexport) bool mp_open(Playback*, const wchar_t* media, const wchar_t* engine) noexcept;
__declspec(dllexport) bool mp_open_disc(Playback*, const wchar_t* folder, const wchar_t* engine) noexcept;
// Explicit, user-initiated live preview only. 1 = video camera, 2 = desktop.
__declspec(dllexport) bool mp_preview_capture(Playback*, std::uint32_t kind) noexcept;
__declspec(dllexport) bool mp_switch(Playback*, const wchar_t* engine) noexcept;
__declspec(dllexport) bool mp_poll(Playback*, PlaybackState*) noexcept;
// Event-driven state-dirty wakeup hooks (BUG-016 / R07).
__declspec(dllexport) std::uint64_t mp_dirty_sequence(Playback*) noexcept;
__declspec(dllexport) std::uintptr_t mp_state_event(Playback*) noexcept;
__declspec(dllexport) bool mp_wait_dirty(Playback*, std::uint64_t seenSequence, std::uint32_t timeoutMs) noexcept;
__declspec(dllexport) void mp_set_state_callback(Playback*, StateChangedCallback callback, void* context) noexcept;
__declspec(dllexport) void mp_wake_waiters(Playback*) noexcept;
__declspec(dllexport) bool mp_native_diagnostic(Playback*, bool current, std::uint64_t after, NativeDiagnosticRecord*) noexcept;
__declspec(dllexport) bool mp_action(Playback*, PlaybackAction, double, const wchar_t*) noexcept;
__declspec(dllexport) int mp_finish_scrub(Playback*, std::uint64_t, double, bool) noexcept;
__declspec(dllexport) bool mp_host_startup_failed(Playback*, std::uint64_t) noexcept;
__declspec(dllexport) bool mp_scrub(Playback*, std::uint64_t generation, double seconds, bool final) noexcept;
__declspec(dllexport) bool mp_refine_scrub(Playback*, std::uint64_t generation, double seconds) noexcept;
__declspec(dllexport) bool mp_seek_pending(Playback*, std::uint64_t generation) noexcept;
__declspec(dllexport) bool mp_session_action(Playback*, std::uint64_t generation, PlaybackAction, double, const wchar_t*) noexcept;
__declspec(dllexport) bool mp_active_formats(Playback*, std::uint64_t, PlaybackFormats*) noexcept;
__declspec(dllexport) void mp_tracks(Playback*, bool audio, TrackVisitor, void*) noexcept;
__declspec(dllexport) bool mp_subtitle_update(Playback*, std::uint64_t* serial, wchar_t*, std::size_t, std::size_t*) noexcept;
__declspec(dllexport) std::size_t mp_subtitle(Playback*, wchar_t* text, std::size_t capacity) noexcept;
__declspec(dllexport) void mp_subtitle_picture(Playback*, std::uint64_t current, SubtitlePicture*,
                                              BitmapRegionVisitor, void*) noexcept;
__declspec(dllexport) bool mp_navigation(Playback*, NavigationState*, NavigationVisitor, void*) noexcept;
__declspec(dllexport) bool mp_navigate(Playback*, std::uint64_t generation, std::uint32_t kind,
                                      int id, int title) noexcept;
__declspec(dllexport) void mp_chrome(Playback*, bool eligible, bool protect, bool pointerOver,
                                    bool activity, ChromeFrame*) noexcept;
__declspec(dllexport) bool mp_set_window_pin(Playback*, bool pinned) noexcept;
__declspec(dllexport) bool mp_apply_equalizer(Playback*, std::uint64_t, const EqualizerConfig*) noexcept;
__declspec(dllexport) int mp_poll_equalizer(Playback*, std::uint64_t) noexcept;
__declspec(dllexport) bool mp_recent_media(const wchar_t* root, const wchar_t* opened,
                                          HistoryVisitor, void*) noexcept;
__declspec(dllexport) bool mp_thumbnail(const wchar_t* file, std::uint32_t size,
                                        BitmapRegionVisitor, void*) noexcept;
__declspec(dllexport) bool mp_parse_time(const wchar_t* text, double duration, double* seconds) noexcept;
__declspec(dllexport) bool mp_loop(Playback*, std::uint32_t action, LoopMarkers*) noexcept;
__declspec(dllexport) void mp_shutdown(Playback*) noexcept;
__declspec(dllexport) void mp_trace(Playback*, const wchar_t*) noexcept;
__declspec(dllexport) void mp_trace_f11(Playback*) noexcept;
__declspec(dllexport) void mp_ring_palette(std::uint32_t state, RingPalette*) noexcept;
__declspec(dllexport) void mp_layout(bool videoSurface, bool videoTrack, bool fullscreen, bool compact,
                                    bool maximized, double width, double height, TransportLayout*) noexcept;
using LibraryVisitor = void (*)(void*, std::uint32_t, const wchar_t*, std::size_t);
__declspec(dllexport) bool mp_library_snapshot(const wchar_t*, LibraryVisitor, void*, std::size_t*, bool*) noexcept;
// The final argument is the source file's last-write FILETIME in 100 ns ticks.
// Folders and playlist paths carry zero as they have no thumbnail revision.
using LibraryVisitorV2 = void (*)(void*, std::uint32_t, const wchar_t*, std::size_t, std::uint64_t);
__declspec(dllexport) bool mp_library_snapshot_v2(const wchar_t*, LibraryVisitorV2, void*, std::size_t*, bool*) noexcept;
__declspec(dllexport) bool mp_commit_playback(const wchar_t*, const wchar_t*, bool, const wchar_t* const*,
                                              std::size_t, bool*) noexcept;
__declspec(dllexport) bool mp_library_list(const wchar_t*, LibraryList, HistoryVisitor, void*) noexcept;
__declspec(dllexport) std::uint64_t mp_file_duration(const wchar_t*, const wchar_t*) noexcept;
__declspec(dllexport) void mp_probe_source(const wchar_t*, const wchar_t*, SourceProbe*) noexcept;
__declspec(dllexport) void mp_probe_open_source(const wchar_t*, const wchar_t*, void*, SourceProbe*) noexcept;
__declspec(dllexport) bool mp_library_folder(const wchar_t*, bool, bool, const wchar_t*) noexcept;
__declspec(dllexport) bool mp_write_queue(const wchar_t*, const wchar_t* const*, std::size_t) noexcept;
__declspec(dllexport) int mp_remember_recent(const wchar_t*, int) noexcept;
__declspec(dllexport) bool mp_read_playlist(const wchar_t*, HistoryVisitor, void*) noexcept;
__declspec(dllexport) bool mp_create_playlist(const wchar_t*, const wchar_t*, HistoryVisitor, void*) noexcept;
__declspec(dllexport) bool mp_edit_playlist(const wchar_t*, const wchar_t*, const wchar_t* const*, std::size_t,
                                           HistoryVisitor, void*) noexcept;
}

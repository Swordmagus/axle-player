#pragma once

#include <cstddef>
#include <cstdint>

struct Playback;

struct PlaybackState {
    std::uint64_t generation;
    std::uint64_t surfaceGeneration;
    std::uintptr_t surface;
    double position, duration, rate;
    std::uint32_t extent, status, capabilities;
    std::int32_t volume, muted, retired;
    wchar_t error[512];
};

enum class PlaybackAction : std::uint32_t {
    play, pause, stop, seek, back10, forward30, volume, mute, rate,
    audioTrack, subtitleTrack, subtitleFile, snapshot, nextFrame,
    previousChapter, nextChapter, rendererSettings, audioDelay, subtitleDelay
};

using TrackVisitor = void (*)(void*, std::int32_t, const wchar_t*, std::size_t, bool);
using HistoryVisitor = void (*)(void*, const wchar_t*, std::size_t);
enum class LibraryList : std::uint32_t { musicFolders, videoFolders, music, video, queue, playlists };
using NavigationVisitor = void (*)(void*, std::uint32_t, std::int32_t, const wchar_t*, std::size_t, bool);
using BitmapRegionVisitor = void (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                                     const std::uint8_t*, std::size_t);

struct SubtitlePicture {
    std::uint64_t serial;
    std::uint32_t width, height;
};

struct NavigationState {
    std::uint64_t generation;
    std::int32_t title, interactive;
};

struct ChromeFrame {
    float opacity;
    std::uint32_t interactive, animating;
};

struct LoopMarkers {
    double start, end;
    std::uint32_t hasStart, active;
};

struct EqualizerConfig {
    std::int32_t enabled, preamp;
    std::int32_t bands[10];
};

struct TransportLayout {
    double footerHeight, bottomInset, timelineInset, clockWidth, titleInset, titleSize;
    double artworkWidth, playSize, sideWidth, centerWidth;
    std::uint32_t visible;
};

struct RingPalette {
    std::uint32_t colors[7];
    float offsets[7];
    float startY, endY;
    std::uint32_t count, background;
};

extern "C" {
__declspec(dllexport) Playback* mp_create(void* owner, const wchar_t* runtimeRoot, const wchar_t* worker) noexcept;
__declspec(dllexport) void mp_destroy(Playback*) noexcept;
__declspec(dllexport) bool mp_set_mpc_runtime(Playback*, const wchar_t* directory) noexcept;
__declspec(dllexport) bool mp_open(Playback*, const wchar_t* media, const wchar_t* engine) noexcept;
__declspec(dllexport) bool mp_open_disc(Playback*, const wchar_t* folder, const wchar_t* engine) noexcept;
__declspec(dllexport) bool mp_switch(Playback*, const wchar_t* engine) noexcept;
__declspec(dllexport) bool mp_poll(Playback*, PlaybackState*) noexcept;
__declspec(dllexport) bool mp_action(Playback*, PlaybackAction, double, const wchar_t*) noexcept;
__declspec(dllexport) bool mp_scrub(Playback*, std::uint64_t generation, double seconds, bool final) noexcept;
__declspec(dllexport) bool mp_seek_pending(Playback*, std::uint64_t generation) noexcept;
__declspec(dllexport) bool mp_session_action(Playback*, std::uint64_t generation, PlaybackAction, double, const wchar_t*) noexcept;
__declspec(dllexport) void mp_tracks(Playback*, bool audio, TrackVisitor, void*) noexcept;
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
__declspec(dllexport) bool mp_library_list(const wchar_t*, LibraryList, HistoryVisitor, void*) noexcept;
__declspec(dllexport) std::uint64_t mp_file_duration(const wchar_t*, const wchar_t*) noexcept;
__declspec(dllexport) bool mp_library_folder(const wchar_t*, bool, bool, const wchar_t*) noexcept;
__declspec(dllexport) bool mp_write_queue(const wchar_t*, const wchar_t* const*, std::size_t) noexcept;
__declspec(dllexport) int mp_remember_recent(const wchar_t*, int) noexcept;
__declspec(dllexport) bool mp_read_playlist(const wchar_t*, HistoryVisitor, void*) noexcept;
__declspec(dllexport) bool mp_create_playlist(const wchar_t*, const wchar_t*, HistoryVisitor, void*) noexcept;
__declspec(dllexport) bool mp_edit_playlist(const wchar_t*, const wchar_t*, const wchar_t* const*, std::size_t,
                                           HistoryVisitor, void*) noexcept;
}

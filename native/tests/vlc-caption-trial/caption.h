#pragma once
#ifndef MEDIA_VLC_CAPTION_TRIAL
#error For the standalone private VLC worker experiment only.
#endif
#include <windows.h>
#include <vlc/vlc.h>
#include <string>

namespace media::caption_trial {
struct View {
    int width{}, height{};
    unsigned dpi{}, sw{}, sh{};
    bool screen{};
};

int clearance(View) noexcept;
bool matches(libvlc_media_track_t* const*, unsigned count, int video, int text, View) noexcept;
bool pinned(const wchar_t* path, const char* digest, unsigned size) noexcept;

// Owned by the worker's dispatch thread. No VLC object or raw media bytes
// outlive an update. The worker owns the transferred handles.
class Trial {
    HWND host_{}, root_{};
    DWORD pid_{};
    HANDLE surface_{}, log_{INVALID_HANDLE_VALUE};
    const LONG* extent_{};
    HMODULE library_{}, core_{}, renderer_{};
    bool checked_{}, disabled_{true};
    int written_{};
    char last_[256]{};
    unsigned lines_{};

    void record(const char* status, View view={}, int video=-1, int text=-1) noexcept;
public:
    Trial() = default;
    Trial(const Trial&) = delete;
    Trial& operator=(const Trial&) = delete;
    ~Trial();
    void bind(const std::wstring& path, HWND host, DWORD pid, HANDLE section) noexcept;
    void disable() noexcept { disabled_ = true; }
    bool pending() const noexcept { return !disabled_ || written_ != 0; }
    View view() const noexcept;
    void update(View, HMODULE library, HMODULE core, libvlc_media_player_t*, int video, int text) noexcept;
};
}

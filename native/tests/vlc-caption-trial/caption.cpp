#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include "caption.h"
#include "presentation_policy.h"
#include "vlc_composition_contract.h"

// The pristine VLC headers need these when included outside configure.
// No poll call or translated resource is used in this translation unit.
int poll(struct pollfd*, unsigned, int);
#define N_(s) s
#include <vlc_common.h>
#include <vlc_input.h>
#include <libvlc_internal.h>
#include <media_player_internal.h>
#undef poll
#undef snprintf

namespace media::caption_trial {

int clearance(View v) noexcept {
    if (!v.sw || !v.sh || v.sw > 16384 || v.sh > 16384 || v.dpi < 96 || v.dpi > 768)
        return 0;
    const double dpi = v.dpi / 96.;
    if (v.width < 420 * dpi || v.height < 320 * dpi) return 0;
    using namespace presentation;
    const auto rules = layout({Surface::nowPlaying, WindowMode::normal, true,
                               v.height / dpi, v.screen}, v.width / dpi);
    const double scale = std::min(double(v.width) / v.sw, double(v.height) / v.sh);
    const double letter = (v.height - v.sh * scale) / 2.;
    // Preserve the native gap if the transport fits completely outside the picture.
    if (letter >= rules.footerHeight * dpi) return 0;
    // GPUI adds 18 DIP. VLC 3.0.24 modules/codec/substext.h already
    // reserves floor(0.04 * destination_height) for ordinary bottom text.
    const double gap = std::ceil(((rules.footerHeight + 18.) * dpi - letter) / scale);
    const double more = std::max(0., gap - std::floor(0.04f * v.sh));
    // Refuse an implausible or very short viewport instead of moving a cue
    // to the top. The source, destination aspect and sample size never change.
    return more <= v.sh / 3. ? static_cast<int>(more) : 0;
}

bool matches(libvlc_media_track_t* const* tracks, unsigned count,
             int video, int text, View view) noexcept {
    if (!tracks || !view.sw || !view.sh || video < 0 || text < 0 || text == video || count > 64)
        return false;
    bool seenVideo = false, seenText = false;
    for (unsigned i = 0; i < count; ++i) {
        const auto* t = tracks[i];
        if (!t) return false;
        switch (t->i_type) {
        case libvlc_track_video: {
            const auto* v = t->video;
            if (seenVideo || t->i_id != video || !v || v->i_width != view.sw || v->i_height != view.sh ||
                v->i_orientation != libvlc_video_orient_top_left ||
                v->i_projection != libvlc_video_projection_rectangular ||
                v->i_sar_num != v->i_sar_den) return false;
            seenVideo = true;
            break;
        }
        case libvlc_track_text: {
            if (seenText || t->i_id != text || t->i_codec != VLC_CODEC_SUBT ||
                (t->i_original_fourcc && t->i_original_fourcc != VLC_CODEC_SUBT) ||
                !t->subtitle) return false;
            const char* encoding = t->subtitle->psz_encoding;
            if (!encoding || (std::strcmp(encoding, "UTF-8") && std::strcmp(encoding, "ASCII")))
                return false;
            seenText = true;
            break;
        }
        case libvlc_track_audio:
            if (t->i_id == video || t->i_id == text) return false;
            break;
        default: return false;
        }
    }
    return seenVideo && seenText;
}

bool pinned(const wchar_t* path, const char* digest, unsigned size) noexcept {
    if (std::strlen(digest) != 64) return false;
    const HANDLE source = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (source == INVALID_HANDLE_VALUE) return false;
    HCRYPTPROV provider{};
    HCRYPTHASH hash{};
    LARGE_INTEGER length{};
    bool ok = GetFileSizeEx(source, &length) && length.QuadPart == size &&
        CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
        CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash);
    BYTE buffer[32768], value[32];
    for (unsigned left = size; ok && left;) {
        DWORD read{};
        ok = ReadFile(source, buffer, std::min<unsigned>(left, sizeof(buffer)), &read, nullptr) &&
             read && CryptHashData(hash, buffer, read, 0);
        left -= read;
    }
    DWORD n = sizeof(value);
    ok = ok && CryptGetHashParam(hash, HP_HASHVAL, value, &n, 0) && n == sizeof(value);
    if (hash) CryptDestroyHash(hash);
    if (provider) CryptReleaseContext(provider, 0);
    CloseHandle(source);
    if (!ok) return false;
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned i = 0; i < n; ++i)
        if (hex[value[i] >> 4] != digest[i*2] || hex[value[i] & 15] != digest[i*2+1])
            return false;
    return true;
}

namespace {
bool pinnedModule(HMODULE m, const char* digest, unsigned size) noexcept {
    wchar_t path[32768];
    const DWORD n = m ? GetModuleFileNameW(m, path, std::size(path)) : 0;
    return n && n < std::size(path) && pinned(path, digest, size);
}

bool verified(HMODULE library, HMODULE core, HMODULE renderer) noexcept {
    return pinnedModule(library, "C0B1BEDBC8E11267B39111733920A6AF73D08791E333E4F8902EAFFE4DAF6DB9", 192448)
        && pinnedModule(core, "7BD778B2556539953033B59833419A5C265DB4F5F00DF0D2DA036B3ABC4BD5AA", 2827152)
        && pinnedModule(renderer, "9627309EB34C34EED42C5CF4FC2F13A186970C6FC625A65D27685B40754E6AAB", 1111707);
}

#define LOAD(module, symbol) reinterpret_cast<decltype(&::symbol)>(GetProcAddress(module, #symbol))

bool plainTrack(HMODULE library, libvlc_media_player_t* player, int video, int text, View v) noexcept {
    const auto get = LOAD(library, libvlc_media_player_get_media);
    const auto release = LOAD(library, libvlc_media_release);
    const auto describe = LOAD(library, libvlc_media_tracks_get);
    const auto freeTracks = LOAD(library, libvlc_media_tracks_release);
    const auto getTitles = LOAD(library, libvlc_media_player_get_full_title_descriptions);
    const auto freeTitles = LOAD(library, libvlc_title_descriptions_release);
    const auto countTitles = LOAD(library, libvlc_media_player_get_title_count);
    if (!get || !release || !describe || !freeTracks || !getTitles || !freeTitles || !countTitles)
        return false;
    const int titleCount = countTitles(player);
    if (titleCount < 0 || titleCount > 1) return false;
    if (titleCount) {
        libvlc_title_description_t** titles{};
        const int n = getTitles(player, &titles);
        const bool ok = n == 1 && titles && titles[0] && !titles[0]->i_flags;
        if (n > 0 && titles) freeTitles(titles, n);
        if (!ok) return false;
    }
    auto* media = get(player);
    if (!media) return false;
    libvlc_media_track_t** tracks{};
    const auto n = describe(media, &tracks);
    release(media);
    const bool ok = matches(tracks, n, video, text, v);
    if (tracks) freeTracks(tracks, n);
    return ok;
}

// Follow lib/video.c:GetVouts(), including its short-lived input/vout
// references. Both pinned VLC DLLs use msvcrt. Route the list deallocation
// through libvlc_free, never the worker's allocator. No private field reads.
const char* setMargin(HMODULE library, HMODULE core, libvlc_media_player_t* player,
                      int wanted, int& written) noexcept {
    const auto getInput = LOAD(library, libvlc_get_input_thread);
    const auto control = LOAD(core, input_Control);
    const auto release = LOAD(core, vlc_object_release);
    const auto freeList = LOAD(library, libvlc_free);
    const auto get = LOAD(core, var_GetChecked);
    const auto set = LOAD(core, var_SetChecked);
    if (!getInput || !control || !release || !freeList || !get || !set) return "missing-export";
    auto* input = getInput(player);
    if (!input) return "no-input";
    size_t count{};
    vout_thread_t** list{};
    const bool ok = control(input, INPUT_GET_VOUTS, &list, &count) == 0;
    release(VLC_OBJECT(input));
    if (!ok || !list) return "no-vout";

    const char* status = "vout-count";
    if (count == 1 && list[0]) {
        vlc_value_t current{}, next{};
        auto* vout = VLC_OBJECT(list[0]);
        constexpr auto name = "sub-margin";
        if (get(vout, name, VLC_VAR_INTEGER, &current)) status = "no-sub-margin";
        else if (current.i_int && current.i_int != written) status = "existing-margin";
        else if (current.i_int == wanted) {
            written = wanted;
            status = "unchanged";
        } else {
            next.i_int = wanted;
            if (set(vout, name, VLC_VAR_INTEGER, next)) status = "setter-rejected";
            else {
                written = wanted;
                status = wanted ? "submitted" : "cleared";
            }
        }
    }
    for (size_t i = 0; i < count; ++i)
        if (list[i]) release(VLC_OBJECT(list[i]));
    freeList(list);
    return status;
}
#undef LOAD
}

Trial::~Trial() {
    if (extent_) UnmapViewOfFile(extent_);
    if (log_ != INVALID_HANDLE_VALUE) CloseHandle(log_);
}

void Trial::record(const char* status, View view, int video, int text) noexcept {
    if (log_ == INVALID_HANDLE_VALUE || lines_ >= 2048) return;
    char sample[sizeof(last_)]{};
    std::snprintf(sample, sizeof(sample), "%s,%d,%d,%d,%d,%u,%d,%u,%u,%d", status,
                  video, text, view.width, view.height, view.dpi, int(view.screen), view.sw, view.sh, written_);
    if (std::strcmp(last_, sample) == 0) return;
    std::memcpy(last_, sample, sizeof(last_));
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    char row[512]{};
    const int n = std::snprintf(row, sizeof(row), "%s%lld,%s\n", lines_++ ? "" :
        "qpc,status,video,subtitle,width,height,dpi,screen,source_width,source_height,margin\n",
        now.QuadPart, sample);
    DWORD sent{};
    if (n > 0 && static_cast<size_t>(n) < sizeof(row))
        WriteFile(log_, row, static_cast<DWORD>(n), &sent, nullptr);
}

void Trial::bind(const std::wstring& path, HWND host, DWORD pid, HANDLE section) noexcept {
    // A single open is all this trial supports. A new source invalidates the
    // operator's confirmation even if a session reuses an HWND or track id.
    disabled_ = true;
    if (host_) return;
    host_ = host;
    wchar_t value[32768];
    DWORD n = GetEnvironmentVariableW(L"MEDIA_PLAYER_VLC_CAPTION_TRACE", value, std::size(value));
    if (n && n < std::size(value))
        log_ = CreateFileW(value, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    n = GetEnvironmentVariableW(L"MEDIA_PLAYER_VLC_PLAIN_CAPTION_FILE", value, std::size(value));
    if (!n || n >= std::size(value) || path != value || n <= 7 ||
        value[1] != L':' || value[2] != L'\\' || _wcsicmp(value+n-4, L".mkv")) {
        record("file-unconfirmed");
        return;
    }

    root_ = GetAncestor(host_, GA_ROOT);
    pid_ = pid;
    surface_ = GetPropW(host, vlc_composition::surfaceProperty);
    if (!section || !surface_ || !root_ || host == root_ || GetParent(host) != root_) {
        record("non-composed-host");
        return;
    }
    // The existing transfer gives the worker FILE_MAP_WRITE only. Read the
    // four-byte published extent atomically. Never write, close or signal it.
    extent_ = static_cast<const LONG*>(MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(LONG)));
    disabled_ = extent_ == nullptr;
    record(disabled_ ? "extent-unavailable" : "bound");
}

View Trial::view() const noexcept {
    if (disabled_ || !extent_) return {};
    // Check ownership and composition identity before every sample. No
    // SendMessage or cross-process query while holding the VLC backend lock.
    DWORD hostPid{}, rootPid{};
    RECT host{}, rect{};
    wchar_t name[32]{};
    const LONG_PTR style = GetWindowLongPtrW(host_, GWL_STYLE);
    if (!GetWindowThreadProcessId(host_, &hostPid) || hostPid != pid_ ||
        !GetWindowThreadProcessId(root_, &rootPid) || rootPid != pid_ ||
        GetAncestor(host_, GA_ROOT) != root_ || GetParent(host_) != root_ ||
        GetPropW(host_, vlc_composition::surfaceProperty) != surface_ ||
        (style & (WS_VISIBLE | WS_CHILD | WS_DISABLED)) != (WS_CHILD | WS_DISABLED) ||
        !GetClassNameW(host_, name, std::size(name)) || _wcsicmp(name, L"Static") ||
        !GetClientRect(host_, &host) || host.right != 1 || host.bottom != 1 ||
        !GetClientRect(root_, &rect) || IsIconic(root_)) return {};
    const auto extent = static_cast<unsigned>(__atomic_load_n(extent_, __ATOMIC_ACQUIRE));
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(root_, MONITOR_DEFAULTTONEAREST), &monitor)) return {};
    const auto bounds = monitor.rcMonitor;
    const bool screen = IsZoomed(root_) || (rect.right >= bounds.right - bounds.left &&
                                             rect.bottom >= bounds.bottom - bounds.top);
    return {int(rect.right), int(rect.bottom), GetDpiForWindow(root_),
            extent >> 16, extent & 0xffffu, screen};
}

void Trial::update(View view, HMODULE library, HMODULE core, libvlc_media_player_t* player,
                   int video, int text) noexcept {
    if (!player || !pending()) return;
    const auto renderer = GetModuleHandleW(L"libdirect3d11_plugin.dll");
    if (!checked_) {
        if (!view.sw || !view.sh || !renderer) { record("waiting-for-composition", view); return; }
        checked_ = true;
        if (!verified(library, core, renderer)) {
            record("unknown-runtime", view);
            disable();
            return;
        }
        library_ = library;
        core_ = core;
        renderer_ = renderer;
    }
    if (library != library_ || core != core_) return;
    const bool candidate = !disabled_ && view.sw && view.sh && video >= 0 && text >= 0 &&
        renderer == renderer_ && plainTrack(library, player, video, text, view);
    const int wanted = candidate ? clearance(view) : 0;
    if (!wanted && !written_) {
        record(candidate ? "no-clearance" : "unsupported", view, video, text);
        return;
    }
    const auto status = setMargin(library, core, player, wanted, written_);
    record(status, view, video, text);
}
}

#pragma once
#include "media_address.h"
#include <cstdint>
#include <optional>
#include <string_view>

namespace media::disc {
inline constexpr bool driveLetter(wchar_t value) noexcept {
    return (value >= L'A' && value <= L'Z') || (value >= L'a' && value <= L'z');
}

struct OpticalAddress {
    wchar_t drive;
    unsigned audioTrack; // Zero for (S)VCD. A CDDA player needs a single track.
};

// The separate disc entry point accepts a drive root, never an arbitrary
// device name or VLC option. Verify its actual drive type before admission.
inline constexpr std::optional<OpticalAddress> opticalAddress(std::wstring_view input) noexcept {
    const bool audio = input.starts_with(L"cdda:///");
    if (!audio && !input.starts_with(L"vcd:///") && !input.starts_with(L"svcd:///")) return {};
    input.remove_prefix(input.find(L':') + 4);
    if (input.size() < 3 || !driveLetter(input.front()) || input.substr(1, 2) != L":/") return {};
    const wchar_t drive = input.front();
    input.remove_prefix(3);
    if (input.empty()) return OpticalAddress{drive, audio ? 1u : 0u};
    if (!audio || !input.starts_with(L"?track=")) return {};
    input.remove_prefix(7);
    if (input.empty() || input.size() > 2 || input.front() == L'0') return {};
    unsigned track = 0;
    for (const auto digit : input) {
        if (digit < L'0' || digit > L'9') return {};
        track = track * 10 + static_cast<unsigned>(digit - L'0');
    }
    return OpticalAddress{drive, track};
}

inline constexpr const wchar_t* previewLocation(std::uint32_t kind) noexcept {
    // An older worker must never interpret this as a raw capture URI. Only
    // the matching adapter expands the token, with camera audio disabled.
    return kind == 1 ? L"axle-preview:camera" : kind == 2 ? L"axle-preview:desktop" : nullptr;
}
inline constexpr bool isPreview(std::wstring_view path) noexcept {
    return path == previewLocation(1) || path == previewLocation(2);
}
inline constexpr bool requiresWorker(std::wstring_view path) noexcept {
    return isPreview(path) || path.starts_with(L"bluray:///") || opticalAddress(path).has_value();
}

// Only the typed preview entry point may select capture. In particular,
// imported paths must not become libVLC access modules or access/demux pairs.
inline bool ordinarySource(std::wstring_view path) noexcept {
    if (path.empty() || path.find(L'\0') != path.npos) return false;
    if (isNetworkMediaUrl(path)) return true;
    if (path.starts_with(LR"(\\?\)")) path.remove_prefix(4);
    if (path.size() >= 2 && driveLetter(path[0]) && path[1] == L':') path.remove_prefix(2);
    return path.find(L':') == path.npos;
}
} // namespace media::disc

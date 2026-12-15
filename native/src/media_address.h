#pragma once
#include <initializer_list>
#include <string_view>

namespace media {
namespace detail {
inline constexpr bool asciiCaseInsensitiveEqual(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const wchar_t ch = a[i];
        const wchar_t lower = (ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch + (L'a' - L'A')) : ch;
        if (lower != b[i]) return false;
    }
    return true;
}

inline constexpr bool validUrlCharacters(std::wstring_view value) noexcept {
    for (wchar_t ch : value) {
        if (ch <= L' ' || ch == 127 || ch == L'\\') return false;
    }
    return true;
}

inline constexpr bool hasValidAuthority(std::wstring_view rest) noexcept {
    return !rest.empty() && rest.front() != L'/' && rest.front() != L'?' && rest.front() != L'#';
}

inline constexpr bool isAsciiDriveLetter(wchar_t ch) noexcept {
    return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
}
} // namespace detail

// Validates local optical disc URLs (`dvd`, `bluray`, `vcd`, `svcd`, `cdda`).
// Requires an empty authority (`scheme:///`) followed by a local drive root so
// optical schemes cannot be abused to reach remote UNC/SMB hosts.
inline constexpr bool isOpticalDiscUrl(std::wstring_view value) noexcept {
    if (!detail::validUrlCharacters(value)) return false;
    const auto separator = value.find(L":///");
    if (separator == value.npos) return false;
    const auto scheme = value.substr(0, separator);
    const auto rest = value.substr(separator + 4);
    if (rest.size() < 3 || !detail::isAsciiDriveLetter(rest[0]) || rest[1] != L':' || rest[2] != L'/') {
        return false;
    }
    for (std::wstring_view allowed : {L"dvd", L"bluray", L"vcd", L"svcd", L"cdda"}) {
        if (detail::asciiCaseInsensitiveEqual(scheme, allowed)) return true;
    }
    return false;
}

// Strict core streaming URL allowlist (BUG-052): http, https, rtsp, rtsps,
// mms, mmsh. Rejects file://, smb://, cifs://, dshow://, screen://, and any
// non-allowlisted or control-character-bearing URI.
inline constexpr bool isStrictNetworkStreamUrl(std::wstring_view value) noexcept {
    if (!detail::validUrlCharacters(value)) return false;
    const auto separator = value.find(L"://");
    if (separator == value.npos) return false;
    const auto rest = value.substr(separator + 3);
    if (!detail::hasValidAuthority(rest)) return false;
    const auto scheme = value.substr(0, separator);
    for (std::wstring_view allowed : {L"http", L"https", L"rtsp", L"rtsps", L"mms", L"mmsh"}) {
        if (detail::asciiCaseInsensitiveEqual(scheme, allowed)) return true;
    }
    return false;
}

// Strict media URL allowlist covering streaming (`http`, `https`, `rtsp`,
// `rtsps`, `mms`, `mmsh`) and optionally local optical disc routes (`dvd`,
// `bluray`, `vcd`, `svcd`, `cdda`). Never permits `file://` or `smb://`.
inline constexpr bool isStrictMediaUrl(std::wstring_view value, bool allowOpticalDisc = false) noexcept {
    if (isStrictNetworkStreamUrl(value)) return true;
    return allowOpticalDisc && isOpticalDiscUrl(value);
}

// Playlist (M3U/M3U8) network entry validation: restricts network streams to
// the strict allowlist and explicitly rejects file://, smb://, and exotic schemes.
inline constexpr bool isPlaylistNetworkUrl(std::wstring_view value) noexcept {
    return isStrictNetworkStreamUrl(value);
}

// Direct streaming input validation. Keeps explicit transport protocols tested
// by existing streaming suites (udp/rist/sftp) while rejecting file://, smb://,
// cifs://, ftp://, capture modules, and malformed URIs.
inline bool isNetworkMediaUrl(std::wstring_view value) noexcept {
    if (isStrictNetworkStreamUrl(value)) return true;
    if (!detail::validUrlCharacters(value)) return false;
    const auto separator = value.find(L"://");
    if (separator == value.npos) return false;
    const auto rest = value.substr(separator + 3);
    if (!detail::hasValidAuthority(rest)) return false;
    const auto scheme = value.substr(0, separator);
    for (std::wstring_view allowed : {L"udp", L"rist", L"sftp"}) {
        if (detail::asciiCaseInsensitiveEqual(scheme, allowed)) return true;
    }
    return false;
}

inline bool isNetworkOrDevicePath(std::wstring_view path) noexcept {
    const auto slash = [](wchar_t c) { return c == L'/' || c == L'\\'; };
    if (path.size() < 2 || !slash(path[0]) || !slash(path[1])) return false;
    // A regular local drive may use the extended-length path prefix.
    return !(path.size() >= 7 && path[2] == L'?' && slash(path[3]) &&
             detail::isAsciiDriveLetter(path[4]) &&
             path[5] == L':' && slash(path[6]));
}

// Detects remote UNC / SMB / WebDAV / remote-file-URI paths that could leak
// NTLM credentials on Windows if probed or expanded implicitly (BUG-052).
inline bool isRemoteUncOrNtlmLeakPath(std::wstring_view path) noexcept {
    // Strip leading ASCII whitespace only for leak detection so padded UNC
    // strings cannot bypass screening.
    std::wstring_view trimmed = path;
    while (!trimmed.empty() && (trimmed.front() == L' ' || trimmed.front() == L'\t')) {
        trimmed.remove_prefix(1);
    }
    if (isNetworkOrDevicePath(trimmed)) return true;
    const auto separator = trimmed.find(L"://");
    if (separator != trimmed.npos) {
        const auto scheme = trimmed.substr(0, separator);
        for (std::wstring_view dangerous : {L"file", L"smb", L"cifs", L"dav", L"davs"}) {
            if (detail::asciiCaseInsensitiveEqual(scheme, dangerous)) return true;
        }
    }
    return false;
}
}

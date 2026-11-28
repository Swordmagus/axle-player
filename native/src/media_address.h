#pragma once
#include <initializer_list>
#include <string_view>

namespace media {
inline bool isNetworkMediaUrl(std::wstring_view value) noexcept {
    const auto separator = value.find(L"://");
    if (separator == value.npos) return false;
    const auto rest = value.substr(separator + 3);
    if (rest.empty() || rest.front() == L'/' || rest.front() == L'?' || rest.front() == L'#') return false;
    for (wchar_t ch : value)
        if (ch <= L' ' || ch == 127 || ch == L'\\') return false;
    const auto scheme = value.substr(0, separator);
    for (std::wstring_view allowed : {L"https", L"http", L"rtsp", L"rtsps", L"rtmp", L"rtmps", L"rtp", L"udp",
                                     L"srt", L"tcp", L"rist", L"librist", L"tr06", L"satip", L"pnm",
                                     L"mms", L"mmsh", L"mmst", L"ftp", L"ftps", L"ftpes", L"sftp"}) {
        if (scheme.size() != allowed.size()) continue;
        bool equal = true;
        for (std::size_t i = 0; i < scheme.size(); ++i) {
            const wchar_t ch = scheme[i];
            if ((ch >= L'A' && ch <= L'Z' ? ch + (L'a' - L'A') : ch) != allowed[i]) { equal = false; break; }
        }
        if (equal) return true;
    }
    return false;
}

inline bool isNetworkOrDevicePath(std::wstring_view path) noexcept {
    const auto slash = [](wchar_t c) { return c == L'/' || c == L'\\'; };
    if (path.size() < 2 || !slash(path[0]) || !slash(path[1])) return false;
    // A regular local drive may use the extended-length path prefix.
    return !(path.size() >= 7 && path[2] == L'?' && slash(path[3]) &&
             ((path[4] >= L'A' && path[4] <= L'Z') || (path[4] >= L'a' && path[4] <= L'z')) &&
             path[5] == L':' && slash(path[6]));
}
}

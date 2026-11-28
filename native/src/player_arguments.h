#pragma once
#include <string_view>

namespace media::player_arguments {
enum class Kind { unknown, flag, media, path, literal, resourceEntry };

constexpr Kind kind(std::wstring_view option) noexcept {
    if (option == L"--open") return Kind::media;
    if (option == L"--resource-entry") return Kind::resourceEntry;
    constexpr std::wstring_view paths[]{L"--smoke-report", L"--diagnostics",
        L"--framing-diagnostics", L"--resource-phase-file"};
    for (const auto path : paths)
        if (path == option) return Kind::path;
    constexpr std::wstring_view literals[]{L"--backend", L"--profile", L"--resource-cycles",
        L"--resource-start-delay-ms", L"--resource-settle-ms", L"--resource-final-settle-ms",
        L"--resource-phase-timeout-ms", L"--resource-whole-timeout-ms"};
    for (const auto literal : literals)
        if (literal == option) return Kind::literal;
    constexpr std::wstring_view flags[]{L"--isolated-vlc", L"--visible-ui-smoke", L"--self-test-smoke",
        L"--ui-playback-smoke", L"--ui-chrome-smoke", L"--ui-equalizer-smoke", L"--ui-queue-smoke",
        L"--ui-frame-clock-smoke", L"--ui-frame-clock-vfr-smoke", L"--ui-resource-replay",
        L"--resource-eof", L"--resource-rapid", L"--resource-switch", L"--resource-failed-open",
        L"--experimental-fullscreen-overlay", L"--experimental-fullscreen-alpha-overlay", L"--ui-feature-smoke"};
    for (const auto flag : flags)
        if (flag == option) return Kind::flag;
    return Kind::unknown;
}
}

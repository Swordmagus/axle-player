// Run with a local video containing one subtitle stream. No profile is opened.
#include "ui_gpui/bridge.h"
#include <windows.h>
#include <cwchar>
#include <initializer_list>
#include <memory>
#include <string>

namespace {
constexpr unsigned playing = 2, paused = 3, error = 5;
constexpr int off = -1, unknown = -2;

struct Subtitles {
    int stream = unknown, selected = unknown;
    bool hasOff = false;
};

Subtitles subtitles(Playback* player) {
    Subtitles result;
    mp_tracks(player, false, [](void* context, std::int32_t id, const wchar_t*, std::size_t, bool selected) {
        auto& tracks = *static_cast<Subtitles*>(context);
        if (id == off) tracks.hasOff = true;
        if (id >= 0) tracks.stream = id;
        if (selected) tracks.selected = id;
    }, &result);
    return result;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 5 || (std::wcscmp(argv[3], L"vlc") && std::wcscmp(argv[3], L"directshow"))) {
        std::wprintf(L"test.exe <runtime> <worker> vlc|directshow <fixture>\n");
        return 2;
    }
    const DWORD attributes = GetFileAttributesW(argv[4]);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return 2;
    // A file cannot have a child path. Never use an existing sidecar for the stale picker result.
    const auto missing = std::wstring(argv[4]) + L"\\missing.srt";
    struct Host {
        HWND window;
        ~Host() { if (window) DestroyWindow(window); }
    } host{CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
                           0, 0, 940, 530, nullptr, nullptr, nullptr, nullptr)};
    if (!host.window) return 3;
    std::unique_ptr<Playback, decltype(&mp_destroy)> owned(mp_create(host.window, argv[1], argv[2]), mp_destroy);
    if (!owned) return 4;
    auto* player = owned.get();
    PlaybackState state{};
    Subtitles tracks;
    unsigned passed = 0, failed = 0;
    const auto check = [&](const wchar_t* label, bool ok) {
        ok ? ++passed : ++failed;
        std::wprintf(L"%ls %ls generation=%llu status=%u selected=%d %ls\n",
                     ok ? L"PASS" : L"FAIL", label, static_cast<unsigned long long>(state.generation),
                     state.status, tracks.selected, state.error);
        return ok;
    };
    bool closing = false;
    const auto wait = [&](auto predicate, DWORD timeout = 4500) {
        const auto deadline = GetTickCount64() + timeout;
        while (GetTickCount64() < deadline) {
            MSG message{};
            for (int i = 0; i < 64 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i)
                DispatchMessageW(&message);
            if (!mp_poll(player, &state)) return false;
            tracks = subtitles(player);
            if (predicate()) return true;
            if (!closing && state.status == error) return false;
            Sleep(15);
        }
        return false;
    };
    const auto ready = [&] {
        return wait([&] { return state.status == playing && state.extent; }, 12000) &&
               mp_action(player, PlaybackAction::pause, 0, nullptr) &&
               wait([&] { return state.status == paused && tracks.hasOff && tracks.stream >= 0 &&
                                 (tracks.selected == off || tracks.selected == tracks.stream); });
    };
    const auto track = [&](std::uint64_t generation, double id) {
        return mp_session_action(player, generation, PlaybackAction::subtitleTrack, id, nullptr);
    };

    do {
        if (!check(L"open fixture and find subtitles", mp_open(player, argv[4], argv[3]) && ready())) break;
        const auto former = state.generation;
        const int stream = tracks.stream;
        if (!check(L"accept same-path reopen", mp_open(player, argv[4], argv[3]))) break;
        check(L"reject old track before next poll", !track(former, stream));
        if (!check(L"new session reuses the subtitle ID", ready() && state.generation != former &&
                                                         tracks.stream == stream)) break;
        const auto current = state.generation;
        const int initial = tracks.selected;
        const int alternate = initial == off ? stream : off;
        check(L"reject old track after reopen", !track(former, alternate));
        check(L"reject old delay", !mp_session_action(player, former, PlaybackAction::subtitleDelay, -50, nullptr));
        check(L"reject old file picker result",
              !mp_session_action(player, former, PlaybackAction::subtitleFile, 0, missing.c_str()));
        check(L"reject unknown track", !track(current, unknown));
        check(L"reject fractional track", !track(current, stream + 0.5));
        for (const int target : {alternate, initial}) {
            if (!check(L"accept current track", track(current, target))) break;
            if (!check(L"observe track change while paused", wait([&] {
                    return state.generation == current && state.status == paused && tracks.selected == target;
                }))) break;
            if (target == stream)
                check(L"accept current delay", mp_session_action(player, current, PlaybackAction::subtitleDelay,
                                                                  -50, nullptr));
        }
    } while (false);

    closing = true;
    mp_shutdown(player);
    check(L"reject track during shutdown", !track(state.generation, off));
    check(L"cooperative shutdown", wait([&] { return state.retired != 0; }, 10000));
    std::wprintf(L"%ls passed=%u failed=%u\n", argv[3], passed, failed);
    return failed ? 1 : 0;
}

#include "../src/vlc_backend.h"
#include <iostream>

namespace {
constexpr UINT synchronousProbe = WM_APP + 1;
constexpr UINT queuedProbe = WM_APP + 2;

LRESULT CALLBACK joinProbe(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == synchronousProbe) return 42;
    return DefWindowProcW(window, message, w, l);
}

bool joinServicesOnlySentMessages() {
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = joinProbe;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"MediaPlayer.Test.VlcOpeningWorkerJoin";
    if (!RegisterClassW(&windowClass)) return false;
    const HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"", 0, 0, 0, 0, 0,
                                       HWND_MESSAGE, nullptr, windowClass.hInstance, nullptr);
    if (!window) return false;
    const bool posted = PostMessageW(window, queuedProbe, 0, 0) != FALSE;
    bool replied{};
    std::jthread worker([&] {
        DWORD_PTR answer{};
        replied = SendMessageTimeoutW(window, synchronousProbe, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK,
                                      1500, &answer) != 0 && answer == 42;
    });
    media::vlc_detail::joinOpeningWorker(worker);
    MSG message{};
    const bool stillQueued = PeekMessageW(&message, window, queuedProbe, queuedProbe, PM_REMOVE) != FALSE;
    DestroyWindow(window);
    return posted && replied && stillQueued;
}
}

int main() {
    using namespace media;
    unsigned passed{}, failed{};
    auto check = [&](bool condition, char const* label) {
        std::cout << (condition ? "PASS " : "FAIL ") << label << '\n';
        condition ? ++passed : ++failed;
    };
    VlcBackend vlc(std::filesystem::path(L"missing-timing-test-runtime"));
    check(!vlc.hasNativeInstance() && !vlc.hasNativePlayer(), "SYNC-IDLE-001-vlc-starts-uninitialized");
    check(vlc.setTimingDelay(timing::Target::audio, 0) == timing::Outcome::unavailable &&
          vlc.setTimingDelay(timing::Target::subtitles, 150000) == timing::Outcome::unavailable,
          "SYNC-IDLE-002-vlc-does-not-accept-without-a-player");
    check(vlc.setTimingDelay(timing::Target::audio, 1) == timing::Outcome::invalidArgument &&
          vlc.setTimingDelay(static_cast<timing::Target>(99), 0) == timing::Outcome::unknownCommand,
          "SYNC-IDLE-003-vlc-validates-without-initializing");
    check(!vlc.hasNativeInstance() && !vlc.hasNativePlayer(), "SYNC-IDLE-004-vlc-idle-requests-did-not-load-runtime");
    auto mpc = makeMpc(L"missing-timing-test-runtime", L"unused-timing-test-config");
    check(mpc->setTimingDelay(timing::Target::audio, 0) == timing::Outcome::unavailable &&
          mpc->setTimingDelay(timing::Target::subtitles, -150000) == timing::Outcome::unavailable,
          "SYNC-IDLE-005-mpc-without-loaded-input-does-not-report-delivery");
    check(mpc->setTimingDelay(timing::Target::audio, 1) == timing::Outcome::invalidArgument &&
          mpc->setTimingDelay(static_cast<timing::Target>(99), 0) == timing::Outcome::unknownCommand,
          "SYNC-IDLE-006-mpc-validates-before-transport");
    check(mpc->ownedProcessId() == 0 && mpc->poll().status == Status::stopped,
          "SYNC-IDLE-007-mpc-idle-requests-never-launch-a-process");
    check(joinServicesOnlySentMessages(), "VLC-LIFETIME-001-open-worker-join-services-sent-messages");
    std::cout << "SUMMARY " << passed << " passed " << failed << " failed\n";
    return failed ? 1 : 0;
}

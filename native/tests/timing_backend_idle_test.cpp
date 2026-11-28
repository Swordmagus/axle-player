#include "../src/vlc_backend.h"
#include <iostream>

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
    std::cout << "SUMMARY " << passed << " passed " << failed << " failed\n";
    return failed ? 1 : 0;
}

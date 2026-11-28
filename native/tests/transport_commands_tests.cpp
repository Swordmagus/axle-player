#include "../src/transport_commands.h"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>

static std::size_t allocations{};
void* operator new(std::size_t size) {
    if (void* value = std::malloc(size ? size : 1)) { ++allocations; return value; }
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* value) noexcept { std::free(value); }
void operator delete[](void* value) noexcept { std::free(value); }
void operator delete(void* value, std::size_t) noexcept { std::free(value); }
void operator delete[](void* value, std::size_t) noexcept { std::free(value); }

using namespace media::commands;
struct Host {
    Context state;
    unsigned calls{}, pickedFile{}, openedQueue{}, played{}, paused{}, stopped{}, shuffled{}, repeated{};
    bool playing{};
    int adjacentDelta{};
    double seekValue{}, rateValue{};
    Context commandContext() const noexcept { return state; }
    void togglePlay() {
        ++calls;
        if (!state.hasBackend) {
            state.queueSize ? ++openedQueue : ++pickedFile;
        } else if (playing) { ++paused; playing = false; }
        else { ++played; playing = true; }
    }
    void adjacent(int delta) { ++calls; adjacentDelta = delta; }
    void seek(double value) { ++calls; seekValue = value; state.position = value; }
    void volume(int value) { ++calls; state.volume = value; }
    void mute(bool value) { ++calls; state.muted = value; }
    void rate(double value) { ++calls; rateValue = value; }
    void stop() { ++calls; ++stopped; ++state.generation; state.position = 0; }
    void toggleShuffle() { ++calls; ++shuffled; }
    void cycleRepeat() { ++calls; ++repeated; }
};
int main() {
    unsigned passed{}, failed{};
    auto check = [&](bool condition, char const* label) {
        std::cout << (condition ? "PASS " : "FAIL ") << label << '\n';
        condition ? ++passed : ++failed;
    };
    Host idle;
    auto result = dispatch(idle, {Id::playPause});
    check(result && idle.calls == 1 && idle.pickedFile == 1, "CMD-001 idle-play-retains-file-picker-host-path");
    idle.state.queueSize = 2;
    dispatch(idle, {Id::playPause});
    check(idle.openedQueue == 1 && idle.pickedFile == 1, "CMD-002 idle-play-retains-queue-host-path");
    idle.state.hasBackend = true;
    idle.playing = true;
    dispatch(idle, {Id::playPause});
    dispatch(idle, {Id::playPause});
    check(idle.paused == 1 && idle.played == 1, "CMD-003 play-pause-routes-one-real-host-handler");

    Host intent;
    dispatch(intent, {Id::setVolume, 140.});
    dispatch(intent, {Id::toggleMute});
    check(intent.state.volume == 100 && intent.state.muted && intent.calls == 2,
          "CMD-004 volume-and-mute-intent-before-backend");
    dispatch(intent, {Id::toggleMute});
    check(!intent.state.muted, "CMD-005 consecutive-mute-uses-updated-host-intent");
    dispatch(intent, {Id::changeVolume, -10.});
    dispatch(intent, {Id::changeVolume, -10.});
    check(intent.state.volume == 80, "CMD-006 repeated-volume-delta-does-not-use-old-poll");
    dispatch(intent, {Id::setVolume, -50.});
    dispatch(intent, {Id::changeVolume, -std::numeric_limits<double>::max()});
    check(intent.state.volume == 0, "CMD-007-volume-lower-bound-and-extreme-delta");
    dispatch(intent, {Id::changeVolume, std::numeric_limits<double>::max()});
    check(intent.state.volume == 100, "CMD-008-volume-upper-bound-and-extreme-delta");

    Host media;
    media.state = {.hasBackend=true, .steadyPlayback=true, .queueSize=2, .generation=7,
                   .position=3, .duration=20};
    dispatch(media, {Id::back10});
    check(media.seekValue == 0, "CMD-009-back-ten-clamps-at-start");
    media.state.position = 19;
    dispatch(media, {Id::forward30});
    check(media.seekValue == 20, "CMD-010-forward-thirty-clamps-at-end");
    media.state.position = -2;
    dispatch(media, {Id::forward30});
    check(media.seekValue == 20, "CMD-011-clock-overshoot-normalized-before-skip");
    media.state.restoring = true;
    unsigned before = media.calls;
    result = dispatch(media, {Id::back10});
    check(result.outcome == Outcome::unavailable && media.calls == before,
          "CMD-012-skip-blocked-during-restore");
    result = dispatch(media, {Id::seekTo, 5.});
    check(result && media.seekValue == 5, "CMD-013-absolute-seek-preserves-pending-restore-intent");
    media.state.restoring = false;
    media.state.steadyPlayback = false;
    before = media.calls;
    result = dispatch(media, {Id::forward30});
    check(!result && media.calls == before, "CMD-014-opening-or-ended-skip-guard");
    media.state.steadyPlayback = true;
    dispatch(media, {Id::seekTo, -100.});
    check(media.seekValue == 0, "CMD-015-absolute-seek-lower-bound");
    dispatch(media, {Id::seekTo, 100.});
    check(media.seekValue == 20, "CMD-016-absolute-seek-upper-bound");

    bool badArgumentsRejected = true;
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto infinity = std::numeric_limits<double>::infinity();
    before = media.calls;
    for (Id id : {Id::seekTo, Id::setVolume, Id::changeVolume, Id::setRate})
        for (double value : {nan, infinity, -infinity})
            badArgumentsRejected = badArgumentsRejected &&
                dispatch(media, {id, value}).outcome == Outcome::invalidArgument;
    check(badArgumentsRejected && media.calls == before, "CMD-017-nonfinite-inputs-never-reach-host");
    bool missingRejected = true;
    for (Id id : {Id::seekTo, Id::setVolume, Id::changeVolume, Id::setRate})
        missingRejected = missingRejected && dispatch(media, {id}).outcome == Outcome::invalidArgument;
    check(missingRejected && dispatch(media, {Id::playPause, 1.}).outcome == Outcome::invalidArgument &&
              media.calls == before, "CMD-018-argument-contracts-reject-missing-and-unexpected-values");
    media.state.duration = infinity;
    result = dispatch(media, {Id::back10});
    check(!result && media.calls == before, "CMD-019-unknown-or-invalid-duration-is-not-seekable");
    media.state.duration = 20;
    media.state.position = nan;
    result = dispatch(media, {Id::back10});
    check(!result && media.calls == before, "CMD-020-invalid-position-is-not-a-skip-target");

    result = dispatch(media, {Id::setRate, .1});
    check(result.outcome == Outcome::invalidArgument && media.calls == before,
          "CMD-021-rate-outside-controller-contract-rejected");
    dispatch(media, {Id::setRate, 1.5});
    check(media.rateValue == 1.5 && media.calls == before + 1, "CMD-022-valid-rate-reaches-host-once");
    const Request oldPopup{Id::setVolume, 25., 7};
    media.state.failed = true;
    result = dispatch(media, {Id::stop});
    check(result && media.stopped == 1 && media.state.generation == 8,
          "CMD-023-stop-remains-available-for-error-backend-cleanup");
    media.state.failed = false;
    before = media.calls;
    result = dispatch(media, oldPopup);
    check(result.outcome == Outcome::staleGeneration && media.calls == before,
          "CMD-024-old-popup-cannot-affect-replacement-session");
    result = dispatch(media, {Id::setVolume, 25., 8});
    check(result && media.state.volume == 25, "CMD-025-current-generation-popup-is-accepted");

    Host navigation;
    navigation.state.hasBackend = true;
    navigation.state.position = 5;
    result = dispatch(navigation, {Id::previous});
    check(result && navigation.adjacentDelta == -1, "CMD-026-previous-retains-restart-current-host-behavior");
    before = navigation.calls;
    result = dispatch(navigation, {Id::next});
    check(!result && navigation.calls == before, "CMD-027-next-without-a-queue-does-not-invoke-noop");
    navigation.state.queueSize = 2;
    dispatch(navigation, {Id::next});
    dispatch(navigation, {Id::toggleShuffle});
    dispatch(navigation, {Id::cycleRepeat});
    check(navigation.adjacentDelta == 1 && navigation.shuffled == 1 && navigation.repeated == 1,
          "CMD-028-navigation-and-session-modes-route-to-existing-hosts");
    navigation.state.blocked = true;
    bool blocked = true;
    before = navigation.calls;
    for (auto const& descriptor : registry) {
        Request request{descriptor.id};
        if (descriptor.argument != Argument::none) request.argument = 1.;
        blocked = blocked && dispatch(navigation, request).outcome == Outcome::unavailable;
    }
    check(blocked && navigation.calls == before, "CMD-029-close-pending-blocks-every-external-transport-command");
    check(dispatch(navigation, {static_cast<Id>(255)}).outcome == Outcome::unknownCommand &&
              navigation.calls == before, "CMD-030-unknown-command-does-not-reach-host");

    Host repeated;
    const auto allocationStart = allocations;
    for (unsigned i = 0; i < 1000; ++i) {
        dispatch(repeated, {Id::setVolume, 70.});
        dispatch(repeated, {Id::changeVolume, -10.});
        dispatch(repeated, {Id::toggleMute});
    }
    const auto allocationEnd = allocations;
    check(allocationStart == allocationEnd && repeated.calls == 3000 &&
              repeated.state.volume == 60 && !repeated.state.muted,
          "CMD-031-dispatch-does-not-allocate-or-retain-per-call-work");
    check(registry.size() == 13 && describe(Id::setVolume)->key == "transport.set-volume" &&
              describe(Id::count) == nullptr, "CMD-032-bounded-implemented-subset-and-stable-semantic-identifiers");
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}

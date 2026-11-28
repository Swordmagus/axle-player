#include "../src/pending_seek_acknowledgement.h"
#include <cmath>
#include <iostream>
#include <limits>

using media::PendingSeekAck;
using media::SeekAcknowledgementContext;
using Observation = media::SeekAcknowledgementObservation;

// A deterministic asynchronous-backend model, not a decoder or production UI.
// Native time changes at750ms independently of UI polling. The old dormant
// paused-host path receives no wake; the proposed consumer policy explicitly
// arms its own bounded timer. A watchdog never supplies incidental poll calls.
struct PausedHost {
    PendingSeekAck pending;
    SeekAcknowledgementContext context{7, 0, true, false, false, false, true};
    double nativeTime{127}, snapshotTime{127}, requestedTime{127}, displayedTime{127};
    bool timer{}, pollPosted{};
    std::optional<double> knownBound{1000};
    unsigned polls{}, nativeSeeks{};
    void seek(double target, bool acknowledgementPolicy) {
        if (acknowledgementPolicy) {
            auto accepted = pending.request(target, knownBound, context);
            if (!accepted) return;
            requestedTime = *accepted;
            timer = pollPosted = true;
        } else requestedTime = target;
        ++nativeSeeks;
    }
    void advance(std::uint64_t nowMs) {
        context.nowMs = nowMs;
        if (nowMs >= 750) nativeTime = requestedTime;
        if (!timer && !pollPosted) return;
        pollPosted = false;
        ++polls;
        snapshotTime = nativeTime;
        pending.observe(snapshotTime, context);
        displayedTime = pending.intent(context).value_or(snapshotTime);
        timer = pending.waiting(context);
    }
};

int main() {
    unsigned passed{}, failed{};
    auto check = [&](bool condition, char const* label) {
        std::cout << (condition ? "PASS " : "FAIL ") << label << '\n';
        condition ? ++passed : ++failed;
    };
    SeekAcknowledgementContext context{7, 1000, true, false, false, false, true};
    PendingSeekAck ack;
    check(!ack.waiting(context) && !ack.intent(context), "SEEK-001-idle-has-no-poll-or-display-intent");
    check(ack.request(311, 1000, context) == 311 && ack.waiting(context),
          "SEEK-002-accepted-paused-request-creates-poll-intent");
    context.nowMs += 250;
    check(ack.observe(127, context) == Observation::waiting && ack.intent(context) == 311,
          "SEEK-003-stale-first-position-does-not-stop-the-watch");
    context.nowMs += 250;
    check(ack.observe(127, context) == Observation::waiting, "SEEK-004-repeated-stale-observation-still-waits");
    check(ack.observe(310.41, context) == Observation::acknowledged && !ack.waiting(context),
          "SEEK-005-observed-position-converges-within-explicit-tolerance");
    (void)ack.request(311, 1000, context);
    check(ack.observe(310.39, context) == Observation::waiting &&
          ack.observe(311.61, context) == Observation::waiting,
          "SEEK-006-outside-either-side-of-tolerance-is-not-acknowledged");
    check(ack.observe(311, context) == Observation::acknowledged &&
          ack.observe(311, context) == Observation::idle, "SEEK-007-acknowledgement-clears-the-intent-once");

    context.nowMs = 2000;
    (void)ack.request(311, 1000, context);
    context.nowMs = 2250;
    (void)ack.request(420, 1000, context);
    check(ack.observe(311, context) == Observation::waiting && ack.intent(context) == 420,
          "SEEK-008-latest-target-replaces-earlier-unacknowledged-seek");
    check(ack.observe(420, context) == Observation::acknowledged,
          "SEEK-009-only-the-latest-target-can-converge");
    (void)ack.request(311, 1000, context);
    ++context.generation;
    check(!ack.intent(context) && !ack.waiting(context) &&
          ack.observe(311, context) == Observation::cancelled,
          "SEEK-010-old-generation-cannot-update-a-replacement-session");
    check(ack.request(5, 1000, context) == 5 && ack.observe(311, context) == Observation::waiting,
          "SEEK-011-new-session-does-not-accept-old-session-position");
    ack.reset();
    check(!ack.waiting(context), "SEEK-012-explicit-stop-or-close-reset-is-idempotent");

    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    bool bad = true;
    for (double value : {nan, inf, -inf}) bad = bad && !ack.request(value, 1000, context);
    for (double duration : {nan, inf, -inf, 0., -1.}) bad = bad && !ack.request(10, duration, context);
    check(bad && !ack.waiting(context), "SEEK-013-nonfinite-target-or-invalid-duration-cannot-arm-polling");
    (void)ack.request(311, 1000, context);
    check(!ack.request(nan, 1000, context) && ack.intent(context) == 311,
          "SEEK-014-invalid-new-input-does-not-replace-a-valid-request");
    check(ack.observe(nan, context) == Observation::waiting &&
          ack.observe(inf, context) == Observation::waiting &&
          ack.observe(-1, context) == Observation::waiting,
          "SEEK-015-invalid-observation-cannot-fake-acknowledgement");
    check(ack.request(-10, 1000, context) == 0 && ack.request(2000, 1000, context) == 1000,
          "SEEK-016-finite-targets-are-clamped-to-the-known-duration");
    context.seekable = false;
    check(!ack.request(100, 1000, context) && !ack.waiting(context),
          "SEEK-017-known-unseekable-input-rejects-and-clears-intent");
    context.seekable.reset();
    check(ack.request(100, 1000, context) == 100,
          "SEEK-018-unknown-seekability-allows-only-a-bounded-watch");

    bool cancellation = true;
    for (unsigned reason = 0; reason < 4; ++reason) {
        auto current = context;
        (void)ack.request(311, 1000, current);
        if (reason == 0) current.failed = true;
        if (reason == 1) current.terminal = true;
        if (reason == 2) current.closing = true;
        if (reason == 3) current.backendPresent = false;
        cancellation = cancellation && !ack.intent(current) && !ack.waiting(current) &&
            ack.observe(311, current) == Observation::cancelled;
    }
    check(cancellation, "SEEK-019-error-stop-ended-close-or-missing-backend-cancels-immediately");
    context.nowMs = 10000;
    (void)ack.request(311, 1000, context);
    for (std::uint64_t elapsed = 250; elapsed < PendingSeekAck::acknowledgementBudgetMs; elapsed += 250) {
        context.nowMs = 10000 + elapsed;
        ack.observe(127, context);
    }
    context.nowMs = 10000 + PendingSeekAck::acknowledgementBudgetMs;
    check(!ack.intent(context) && !ack.waiting(context) && ack.observe(127, context) == Observation::expired,
          "SEEK-020-observations-do-not-renew-the-finite-deadline");
    check(ack.observe(311, context) == Observation::idle,
          "SEEK-021-late-arrival-cannot-resurrect-an-expired-intent");
    const auto start = std::numeric_limits<std::uint64_t>::max() - 500;
    context.nowMs = start;
    (void)ack.request(311, 1000, context);
    context.nowMs = start + 750;
    check(ack.waiting(context), "SEEK-022-monotonic-counter-wrap-retains-correct-request-age");
    context.nowMs = start + PendingSeekAck::acknowledgementBudgetMs;
    check(!ack.waiting(context) && ack.observe(127, context) == Observation::expired,
          "SEEK-023-counter-wrap-does-not-extend-the-deadline");
    context.nowMs = 1000;
    (void)ack.request(311, 1000, context);
    context.nowMs = 999;
    check(!ack.waiting(context), "SEEK-024-backward-clock-change-fails-closed");

    PausedHost broken, repaired;
    broken.seek(311, false);
    repaired.seek(311, true);
    broken.advance(0);
    repaired.advance(0);
    check(broken.polls == 0 && repaired.polls == 1 && repaired.timer &&
          repaired.snapshotTime == 127 && repaired.displayedTime == 311,
          "SEEK-025-dormant-timer-needs-an-explicit-wake-and-stale-first-poll-needs-retention");
    for (std::uint64_t time = 250; time <= 3500; time += 250) {
        broken.advance(time);
        repaired.advance(time);
    }
    check(broken.nativeTime == 311 && broken.snapshotTime == 127 && broken.displayedTime == 127,
          "SEEK-026-independent-native-progress-does-not-update-a-dormant-paused-ui");
    check(repaired.nativeTime == 311 && repaired.snapshotTime == 311 && repaired.displayedTime == 311 &&
          !repaired.pending.waiting(repaired.context),
          "SEEK-027-convergence-requires-real-observation-not-only-requested-clock-paint");
    check(repaired.nativeSeeks == 1 && repaired.polls == 4 && !repaired.timer,
          "SEEK-028-acknowledgement-stops-idle-polling-without-retrying-native-seek");
    context.nowMs = 10000;
    (void)ack.request(311, 1000, context);
    context.nowMs = 12750;
    (void)ack.request(420, 1000, context);
    context.nowMs = 13100;
    const bool latestWaiting = ack.waiting(context) && ack.observe(311, context) == Observation::waiting;
    context.nowMs = 12750 + PendingSeekAck::acknowledgementBudgetMs;
    check(latestWaiting && ack.observe(127, context) == Observation::expired,
          "SEEK-029-only-a-new-user-request-restarts-the-latest-intent-deadline");
    PausedHost unknownHost;
    unknownHost.knownBound.reset();
    unknownHost.seek(311, true);
    unknownHost.advance(0);
    check(unknownHost.timer && unknownHost.snapshotTime == 127 && unknownHost.displayedTime == 311 &&
          unknownHost.pending.waiting(unknownHost.context),
          "SEEK-030-unknown-duration-paused-seek-wakes-and-retains-stale-first-observation");
    for (std::uint64_t time = 250; time <= 3500; time += 250) unknownHost.advance(time);
    check(unknownHost.nativeTime == 311 && unknownHost.snapshotTime == 311 && unknownHost.displayedTime == 311 &&
          unknownHost.nativeSeeks == 1 && unknownHost.polls == 4 && !unknownHost.timer,
          "SEEK-031-unknown-duration-converges-from-real-model-observation-and-stops-polling");
    context.nowMs = 20000;
    (void)ack.request(132, std::nullopt, context);
    context.nowMs = 20250;
    (void)ack.request(137, std::nullopt, context);
    check(ack.intent(context) == 137 && ack.observe(132, context) == Observation::waiting &&
          ack.observe(137, context) == Observation::acknowledged,
          "SEEK-032-rapid-unknown-duration-controls-only-acknowledge-the-latest-target");
    (void)ack.request(0, std::nullopt, context);
    check(ack.observe(137, context) == Observation::waiting && ack.intent(context) == 0 &&
          ack.observe(0, context) == Observation::acknowledged &&
          ack.request(-5, std::nullopt, context) == 0,
          "SEEK-033-unknown-duration-previous-and-lower-clamp-converge-at-zero");
    check(ack.request(2000, std::nullopt, context) == 2000 && ack.intent(context) == 2000,
          "SEEK-034-unknown-duration-does-not-invent-an-upper-bound");
    context.nowMs += PendingSeekAck::acknowledgementBudgetMs;
    check(!ack.waiting(context) && ack.observe(127, context) == Observation::expired && !ack.intent(context),
          "SEEK-035-unknown-duration-retains-the-same-finite-deadline");
    (void)ack.request(311, std::nullopt, context);
    ++context.generation;
    check(!ack.intent(context) && !ack.waiting(context) && ack.observe(311, context) == Observation::cancelled,
          "SEEK-036-unknown-duration-request-cannot-cross-session-generation");
    bool invalidUnknown = true;
    for (double target : {nan, inf, -inf})
        invalidUnknown = invalidUnknown && !ack.request(target, std::nullopt, context);
    for (double bound : {nan, inf, -inf, 0., -1.})
        invalidUnknown = invalidUnknown && !ack.request(311, std::optional<double>{bound}, context);
    check(invalidUnknown && !ack.waiting(context),
          "SEEK-037-nullopt-and-supplied-invalid-duration-are-distinct-contracts");
    context.seekable = false;
    check(!ack.request(311, std::nullopt, context) && !ack.waiting(context),
          "SEEK-038-unknown-duration-does-not-override-known-unseekable-state");
    auto playing = context;
    playing.seekable = true;
    playing.advancingRate = 4.;
    playing.positionBeforeSeek = 15.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 250;
    check(ack.observe(16, playing) == Observation::waiting &&
          ack.observe(101, playing) == Observation::acknowledged,
          "SEEK-039-forward-4x-acknowledges-advanced-first-position-but-rejects-old-clock");
    playing.positionBeforeSeek = 112.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 250;
    check(ack.observe(113, playing) == Observation::waiting &&
          ack.observe(99, playing) == Observation::waiting &&
          ack.observe(101, playing) == Observation::acknowledged,
          "SEEK-040-backward-4x-seek-extends-only-the-forward-playback-direction");
    playing.positionBeforeSeek = 101.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 250;
    check(ack.observe(101, playing) == Observation::waiting &&
          ack.observe(101.5, playing) == Observation::waiting &&
          ack.observe(100, playing) == Observation::acknowledged,
          "SEEK-041-nearby-backward-seek-cannot-acknowledge-the-preseek-clock-as-progress");
    playing.positionBeforeSeek = 0.;
    playing.advancingRate = 0.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 1500;
    check(ack.observe(101, playing) == Observation::waiting,
          "SEEK-042-paused-clock-does-not-earn-elapsed-playback");
    playing.advancingRate = 4.;
    check(ack.observe(102, playing) == Observation::waiting,
          "SEEK-043-resume-cannot-credit-previous-paused-time");
    playing.nowMs += 250;
    check(ack.observe(102, playing) == Observation::waiting &&
          ack.observe(101, playing) == Observation::acknowledged,
          "SEEK-044-resumed-clock-only-receives-measured-forward-interval");
    (void)ack.request(100, 300, playing);
    playing.nowMs += 250;
    (void)ack.observe(0, playing);
    --playing.nowMs;
    check(ack.observe(110, playing) == Observation::expired,
          "SEEK-045-backwards-sample-tick-cannot-inflate-motion-budget");
    playing.nowMs = 1000;
    playing.positionBeforeSeek.reset();
    playing.advancingRate = 4.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 250;
    check(ack.observe(101, playing) == Observation::acknowledged,
          "SEEK-046-first-4x-poll-without-preseek-sample-can-land-at-101");

    playing.positionBeforeSeek = 15.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 250;
    check(ack.observe(101, playing) == Observation::acknowledged,
          "SEEK-047-known-origin-first-4x-poll-needs-no-prior-observe");

    playing.positionBeforeSeek.reset();
    (void)ack.request(100, 300, playing);
    check(ack.observe(101, playing) == Observation::waiting,
          "SEEK-048-early-101-is-not-an-acknowledgement");
    playing.nowMs += 250;
    check(ack.observe(101, playing) == Observation::waiting,
          "SEEK-049-first-stationary-observation-cannot-be-reused-as-progress");

    playing.positionBeforeSeek = 98.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 1000;
    playing.advancingRate = 1.;
    check(ack.observe(101, playing) == Observation::waiting,
          "SEEK-050-changing-rate-old-timeline-can-still-reach-101");

    playing.positionBeforeSeek.reset();
    (void)ack.request(100, 300, playing);
    playing.nowMs += 250;
    playing.advancingRate = 4.;
    check(ack.observe(101, playing) == Observation::waiting,
          "SEEK-051-rate-increase-cannot-retroactively-credit-four-times-speed");
    playing.positionBeforeSeek = 15.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 250;
    playing.advancingRate = 0.;
    check(ack.observe(101, playing) == Observation::waiting,
          "SEEK-052-paused-first-poll-does-not-credit-motion");
    playing.positionBeforeSeek.reset();
    playing.advancingRate = 4.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 750;
    check(ack.observe(101, playing) == Observation::waiting,
          "SEEK-053-unknown-origin-early-position-must-fit-first-poll-projection");
    playing.positionBeforeSeek = 15.;
    playing.advancingRate = 1.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 100;
    ack.rateChanged(playing, 4.);
    playing.advancingRate = 4.;
    playing.nowMs += 650;
    check(ack.observe(102.7, playing) == Observation::acknowledged,
          "SEEK-054-speed-command-splits-outstanding-seek-at-the-command-time");

    playing.positionBeforeSeek = 98.;
    (void)ack.request(100, 300, playing);
    ack.rateChanged(playing, 1.);
    playing.advancingRate = 1.;
    playing.nowMs += 1000;
    check(ack.observe(101, playing) == Observation::waiting,
          "SEEK-055-accepted-speed-decrease-keeps-the-old-clock-ambiguity");
    playing.positionBeforeSeek.reset();
    playing.advancingRate = 4.;
    (void)ack.request(100, 300, playing);
    playing.nowMs += 250;
    check(ack.observe(99, playing) == Observation::waiting,
          "SEEK-056-first-poll-cannot-apply-forward-travel-behind-the-target");
    std::cout << "SUMMARY " << passed << " passed " << failed << " failed\n";
    return failed ? 1 : 0;
}

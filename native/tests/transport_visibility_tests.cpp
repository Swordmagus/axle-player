#include "../ui_winui/transport_visibility.h"
#include <iostream>
#include <limits>

using namespace media::presentation;
int main() {
    unsigned passed{}, failed{};
    auto check = [&](bool value, char const *name) {
        std::cout << (value ? "PASS " : "FAIL ") << name << '\n';
        value ? ++passed : ++failed;
    };
    TransportVisibilityInputs input;
    input.enabled = input.hostEligible = true;
    TransportVisibilityPolicy p;
    check(!p.tick(10000) && !p.armed(), "disabled-default-never-hides");
    p.update(input, 10000);
    check(p.nextDeadline() == 13000, "three-second-monotonic-deadline");
    check(!p.tick(12999), "deadline-boundary-does-not-hide-early");
    auto hide = p.tick(13000);
    check(hide && hide->effect == VisibilityEffect::hide && hide->durationMs == 500,
          "hide-transition-duration");
    check(!p.hitTestEnabled() && !p.nextDeadline() && !p.tick(14000),
          "hide-disables-hit-testing-and-repeated-timer-work");
    check(p.complete(hide->generation, 14000) && p.phase() == VisibilityPhase::hidden,
          "matching-hide-completion-settles-hidden");
    auto reveal = p.activity(14100);
    check(reveal && reveal->effect == VisibilityEffect::reveal && reveal->durationMs == 300 &&
              p.hitTestEnabled(), "activity-reveals-with-short-duration");
    check(!p.activity(14200) && p.generation() == reveal->generation,
          "motion-does-not-restart-every-animation-frame");
    check(!p.complete(hide->generation, 14300) && p.phase() == VisibilityPhase::revealing,
          "stale-hide-cannot-complete-over-reveal");
    check(p.complete(reveal->generation, 14400) && p.nextDeadline() == 17400,
          "reveal-completion-arms-fresh-idle-interval");
    p.activity(15000);
    check(p.nextDeadline() == 18000 && !p.tick(17999), "activity-extends-visible-deadline");

    // Interrupt an in-flight hide before its old completion can collapse UI.
    auto interrupted = p.tick(18000);
    auto reversing = p.activity(18100);
    check(interrupted && reversing && reversing->effect == VisibilityEffect::reveal,
          "in-flight-hide-can-reverse");
    check(!p.complete(interrupted->generation, 18500), "interrupted-completion-rejected");
    p.complete(reversing->generation, 18500);

    using Flag = bool TransportVisibilityInputs::*;
    TransportVisibilityPolicy hover;
    hover.update(input, 0);
    auto hiding = hover.tick(3000);
    auto over = input;
    over.pointerOverTransport = true;
    auto hoverReveal = hover.update(over, 3200);
    check(hiding && hoverReveal && hoverReveal->effect == VisibilityEffect::reveal && hoverReveal->durationMs == 300,
          "hover-reverses-with-measured-reveal");
    check(!hover.activity(3250) && !hover.update(over, 3300) &&
          hoverReveal && hover.complete(hoverReveal->generation, 3500) && !hover.tick(10000),
          "continued-hover-preserves-reveal-clock-and-holds-controls");
    hover.update(input, 10000);
    check(hover.nextDeadline() == 13000, "leaving-controls-restarts-idle-timer");
    for (Flag flag : {&TransportVisibilityInputs::keyboardFocusWithin,
                      &TransportVisibilityInputs::pointerCaptured,
                      &TransportVisibilityInputs::recentPointerActivity,
                      &TransportVisibilityInputs::modalOpen,
                      &TransportVisibilityInputs::overlayOpen}) {
        TransportVisibilityPolicy guarded;
        guarded.update(input, 0);
        auto pending = guarded.tick(3000);
        auto blocked = input;
        blocked.*flag = true;
        auto visible = guarded.update(blocked, 3100);
        check(visible && visible->effect == VisibilityEffect::showImmediately &&
                  guarded.phase() == VisibilityPhase::visible && guarded.hitTestEnabled(),
              "guard-reveals-interrupted-hide");
        check(!guarded.complete(pending->generation, 3500) && !guarded.tick(100000),
              "guard-invalidates-completion-and-suppresses-idle");
        guarded.update(input, 100100);
        check(guarded.nextDeadline() == 103100 && !guarded.tick(103099),
              "guard-release-starts-new-interval");
    }

    TransportVisibilityPolicy tooltip;
    auto tips = input;
    tips.tooltipsOpen = true;
    tooltip.update(tips, 0);
    auto dismiss = tooltip.tick(3000);
    check(dismiss && dismiss->dismissTooltips, "tooltips-request-dismissal-rather-than-hold");
    auto modal = tips;
    modal.modalOpen = true;
    tooltip.update(modal, 3100);
    check(!tooltip.tick(10000), "modal-takes-precedence-over-tooltip-dismissal");

    TransportVisibilityPolicy paused;
    auto pause = input;
    pause.paused = true;
    paused.update(pause, 0);
    check(!paused.armed() && !paused.tick(10000), "paused-default-keeps-controls-visible");
    pause.allowPausedHide = true;
    paused.update(pause, 10000);
    auto pausedHide = paused.tick(13000);
    check(pausedHide.has_value(), "paused-hiding-requires-explicit-host-opt-in");
    pause.allowPausedHide = false;
    auto retained = paused.update(pause, 13100);
    check(retained && retained->effect == VisibilityEffect::showImmediately &&
              !paused.complete(pausedHide->generation, 13500),
          "pause-policy-change-restores-controls-and-rejects-old-completion");

    TransportVisibilityPolicy eligibility;
    eligibility.update(input, 0);
    auto eligibilityHide = eligibility.tick(3000);
    auto ineligible = input;
    ineligible.hostEligible = false;
    check(eligibility.update(ineligible, 3100).has_value() && !eligibility.tick(10000) &&
              !eligibility.complete(eligibilityHide->generation, 10000),
          "leaving-video-or-mode-cancels-hide");
    auto reset = eligibility.reset(11000);
    check(reset.effect == VisibilityEffect::showImmediately && !eligibility.armed() &&
              !eligibility.tick(20000), "lifecycle-reset-disables-policy");

    TransportVisibilityPolicy clock;
    clock.update(input, 100);
    clock.activity(1000);
    clock.activity(500); // Stale caller time must not move the deadline backward.
    check(clock.nextDeadline() == 4000 && !clock.tick(3999), "backward-clock-is-clamped");
    TransportVisibilityPolicy boundary;
    boundary.update(input, std::numeric_limits<std::uint64_t>::max() - 1000);
    check(boundary.nextDeadline() == std::numeric_limits<std::uint64_t>::max() &&
              !boundary.tick(std::numeric_limits<std::uint64_t>::max()),
          "deadline-overflow-cannot-hide-early");

    // Stress interruption/generation isolation without UI, timers or allocations
    // in the policy. This catches state carry-over across real command sequences.
    bool repeat = true;
    for (std::uint64_t cycle = 0; cycle < 4096; ++cycle) {
        auto now = cycle * 10000;
        TransportVisibilityPolicy state;
        state.update(input, now);
        auto old = state.tick(now + 3000);
        auto fresh = state.activity(now + 3100);
        repeat = repeat && old && fresh && !state.complete(old->generation, now + 3500) &&
                 state.complete(fresh->generation, now + 3500) && state.hitTestEnabled();
        auto closed = state.reset(now + 3600);
        repeat = repeat && closed.generation != fresh->generation && !state.tick(now + 9000);
    }
    check(repeat, "4096-interruption-and-disposal-sequences");
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}

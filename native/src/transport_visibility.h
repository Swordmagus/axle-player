// Independent transport visibility rules. No window, backend or timer ownership.
#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>

namespace media::presentation {
enum class VisibilityPhase { visible, revealing, hiding, hidden };
enum class VisibilityEffect { reveal, hide, showImmediately };

struct TransportVisibilityInputs {
    bool enabled{};
    // The reference's view-model predicate is not fully named. The host must
    // supply eligibility; this module does not infer it from a file extension.
    bool hostEligible{};
    bool paused{};
    bool allowPausedHide{}; // Independent opt-in; reference paused rule unresolved.
    bool pointerOverTransport{};
    bool keyboardFocusWithin{};
    bool pointerCaptured{};
    bool recentPointerActivity{};
    bool modalOpen{}; // Safety guard; not claimed as a recovered reference rule.
    bool overlayOpen{}; // Excludes ToolTips.
    bool tooltipsOpen{};
};

struct VisibilityTransition {
    std::uint64_t generation{};
    VisibilityEffect effect{VisibilityEffect::showImmediately};
    std::uint32_t durationMs{};
    bool dismissTooltips{};
};

class TransportVisibilityPolicy {
    TransportVisibilityInputs inputs_{};
    VisibilityPhase phase_{VisibilityPhase::visible};
    std::optional<std::uint64_t> armedAt_;
    std::uint64_t generation_{}, now_{};

    std::uint64_t acceptTime(std::uint64_t value) noexcept {
        return now_ = std::max(now_, value);
    }
    bool canAnimate() const noexcept {
        return inputs_.enabled && inputs_.hostEligible &&
               (!inputs_.paused || inputs_.allowPausedHide) &&
               !inputs_.keyboardFocusWithin &&
               !inputs_.pointerCaptured && !inputs_.recentPointerActivity &&
               !inputs_.modalOpen && !inputs_.overlayOpen;
    }
    bool eligible() const noexcept { return canAnimate() && !inputs_.pointerOverTransport; }
    VisibilityTransition begin(VisibilityEffect effect) noexcept {
        ++generation_;
        armedAt_.reset();
        phase_ = effect == VisibilityEffect::hide ? VisibilityPhase::hiding
                 : effect == VisibilityEffect::reveal ? VisibilityPhase::revealing
                                                      : VisibilityPhase::visible;
        return {generation_, effect,
                effect == VisibilityEffect::hide ? fadeOutMs
                : effect == VisibilityEffect::reveal ? fadeInMs : 0u,
                effect == VisibilityEffect::hide && inputs_.tooltipsOpen};
    }
    std::optional<VisibilityTransition> keepVisible() noexcept {
        armedAt_.reset();
        if (phase_ == VisibilityPhase::visible) return {};
        if (inputs_.pointerOverTransport && canAnimate()) {
            if (phase_ == VisibilityPhase::revealing) return {};
            return begin(VisibilityEffect::reveal);
        }
        return begin(VisibilityEffect::showImmediately);
    }

  public:
    static constexpr std::uint32_t idleMs = 3000, fadeOutMs = 500, fadeInMs = 300;
    VisibilityPhase phase() const noexcept { return phase_; }
    std::uint64_t generation() const noexcept { return generation_; }
    bool hitTestEnabled() const noexcept {
        return phase_ == VisibilityPhase::visible || phase_ == VisibilityPhase::revealing;
    }
    bool armed() const noexcept { return armedAt_.has_value(); }
    std::optional<std::uint64_t> nextDeadline() const noexcept {
        if (!armedAt_)
            return {};
        return *armedAt_ > std::numeric_limits<std::uint64_t>::max() - idleMs
                   ? std::numeric_limits<std::uint64_t>::max() : *armedAt_ + idleMs;
    }

    std::optional<VisibilityTransition> update(TransportVisibilityInputs inputs,
                                              std::uint64_t now) noexcept {
        acceptTime(now);
        const bool wasEligible = eligible();
        inputs_ = inputs;
        if (!eligible()) return keepVisible();
        if (!wasEligible && phase_ == VisibilityPhase::visible) {
            armedAt_ = now_;
        }
        return {};
    }

    std::optional<VisibilityTransition> activity(std::uint64_t now) noexcept {
        acceptTime(now);
        if (!eligible()) return keepVisible();
        if (phase_ == VisibilityPhase::hidden || phase_ == VisibilityPhase::hiding)
            return begin(VisibilityEffect::reveal);
        if (phase_ == VisibilityPhase::visible)
            armedAt_ = now_;
        return {};
    }

    std::optional<VisibilityTransition> tick(std::uint64_t now) noexcept {
        acceptTime(now);
        if (eligible() && phase_ == VisibilityPhase::visible && armedAt_ &&
            now_ - *armedAt_ >= idleMs)
            return begin(VisibilityEffect::hide);
        return {};
    }

    // Only the matching animation may settle the phase. An interrupted fade's
    // eventual Completed event cannot hide a newly revealed control.
    bool complete(std::uint64_t generation, std::uint64_t now) noexcept {
        acceptTime(now);
        if (generation != generation_)
            return false;
        if (phase_ == VisibilityPhase::hiding) {
            phase_ = VisibilityPhase::hidden;
            return true;
        }
        if (phase_ == VisibilityPhase::revealing) {
            phase_ = VisibilityPhase::visible;
            if (eligible())
                armedAt_ = now_;
            return true;
        }
        return false;
    }

    // Use before changing roots/islands/modes or disposing the UI. This also
    // invalidates completions even when the currently visible phase is stable.
    VisibilityTransition reset(std::uint64_t now) noexcept {
        acceptTime(now);
        inputs_ = {};
        return begin(VisibilityEffect::showImmediately);
    }
};
} // namespace media::presentation

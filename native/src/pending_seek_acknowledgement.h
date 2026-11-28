#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace media {
struct SeekAcknowledgementContext {
    std::uint64_t generation{}, nowMs{};
    bool backendPresent{}, failed{}, terminal{}, closing{};
    // Unknown is distinct from true. A backend reporting false cancels the
    // request; an unknown backend can only receive a bounded convergence wait.
    std::optional<bool> seekable{};
    double advancingRate{}; // Zero while paused, opening or buffering.
    std::optional<double> positionBeforeSeek{};
};
enum class SeekAcknowledgementObservation { idle, waiting, acknowledged, expired, cancelled };

// An internal UI/backend convergence budget, not reference-player timing or
// proof that a decoder presented a particular frame. It owns one scalar intent,
// performs no I/O, and never polls, retries a native seek, or changes a Snapshot.
class PendingSeekAck final {
public:
    static constexpr std::uint64_t acknowledgementBudgetMs = 3000;
    static constexpr double toleranceSeconds = .6;

    // Use the returned normalized value for the one native seek invocation.
    // The caller must arm its ordinary 250ms timer and request an immediate poll
    // on acceptance: a paused player may currently have no timer at all.
    [[nodiscard]] std::optional<double> request(double seconds, double duration,
                                               SeekAcknowledgementContext const& context) noexcept {
        return request(seconds, std::optional<double>{duration}, context);
    }
    // nullopt explicitly means no known upper bound. It does not establish
    // seekability. A supplied invalid bound is still rejected, not silently
    // reinterpreted as unknown; callers must make that metadata policy explicit.
    [[nodiscard]] std::optional<double> request(double seconds, std::optional<double> knownBound,
                                               SeekAcknowledgementContext const& context) noexcept {
        if (!usable(context)) {
            reset();
            return {};
        }
        if (!std::isfinite(seconds) ||
            (knownBound && (!std::isfinite(*knownBound) || *knownBound <= 0)))
            return {}; // Invalid input does not replace a valid earlier request.
        target_ = std::max(0., seconds);
        if (knownBound) target_ = std::min(*target_, *knownBound);
        generation_ = context.generation;
        requestedAtMs_ = context.nowMs;
        sampledAtMs_ = context.nowMs;
        previousRate_ = context.advancingRate;
        maximumRate_ = previousRate_;
        traveledSeconds_ = oldClockTravel_ = 0;
        origin_ = context.positionBeforeSeek;
        return target_;
    }
    [[nodiscard]] std::optional<double> intent(SeekAcknowledgementContext const& context) const noexcept {
        return valid(context) ? target_ : std::nullopt;
    }
    [[nodiscard]] bool waiting(SeekAcknowledgementContext const& context) const noexcept {
        return valid(context);
    }
    void rateChanged(SeekAcknowledgementContext const& before, double newAdvancingRate) noexcept {
        if (!valid(before) || before.nowMs - sampledAtMs_ >= acknowledgementBudgetMs ||
            before.advancingRate == newAdvancingRate) return;
        const double lastMaximum = maximumRate_;
        accumulateMotion(before);
        // The backend can still report the old speed until its next observation.
        maximumRate_ = std::max({lastMaximum, before.advancingRate, newAdvancingRate});
        previousRate_ = newAdvancingRate;
    }
    SeekAcknowledgementObservation observe(double actualSeconds,
                                           SeekAcknowledgementContext const& context) noexcept {
        if (!target_) return SeekAcknowledgementObservation::idle;
        if (!usable(context) || context.generation != generation_) {
            reset();
            return SeekAcknowledgementObservation::cancelled;
        }
        if (context.nowMs - requestedAtMs_ >= acknowledgementBudgetMs ||
            context.nowMs - sampledAtMs_ >= acknowledgementBudgetMs) {
            reset();
            return SeekAcknowledgementObservation::expired;
        }
        accumulateMotion(context);
        if (!std::isfinite(actualSeconds) || actualSeconds < 0) return SeekAcknowledgementObservation::waiting;
        const double offset = actualSeconds - *target_;
        // With no pre-seek sample, only the predicted landing (or the target
        // itself) can qualify. A known old clock rules out ambiguous progress.
        const bool moved = origin_ ? std::isfinite(*origin_) && *origin_ >= 0 &&
            (actualSeconds < *origin_ - toleranceSeconds || actualSeconds > *origin_ + oldClockTravel_ + toleranceSeconds)
            : std::abs(offset - traveledSeconds_) <= toleranceSeconds;
        if (actualSeconds >= *target_ - toleranceSeconds &&
            actualSeconds <= *target_ + (moved ? traveledSeconds_ : 0.) + toleranceSeconds) {
            reset();
            return SeekAcknowledgementObservation::acknowledged;
        }
        if (!origin_) {
            origin_ = actualSeconds;
            oldClockTravel_ = 0;
        }
        return SeekAcknowledgementObservation::waiting;
    }
    void reset() noexcept {
        target_.reset();
        origin_.reset();
        generation_ = requestedAtMs_ = sampledAtMs_ = 0;
        previousRate_ = maximumRate_ = traveledSeconds_ = oldClockTravel_ = 0;
    }
private:
    void accumulateMotion(SeekAcknowledgementContext const& context) noexcept {
        const double elapsed = static_cast<double>(context.nowMs - sampledAtMs_) / 1000.;
        if (std::isfinite(previousRate_) && std::isfinite(context.advancingRate) &&
            previousRate_ >= 0 && context.advancingRate >= 0) {
            traveledSeconds_ += elapsed * std::min(previousRate_, context.advancingRate);
            oldClockTravel_ += elapsed * std::max(maximumRate_, context.advancingRate);
        }
        sampledAtMs_ = context.nowMs;
        maximumRate_ = previousRate_ = context.advancingRate;
    }
    static bool usable(SeekAcknowledgementContext const& context) noexcept {
        return context.backendPresent && !context.failed && !context.terminal && !context.closing &&
               context.seekable != false;
    }
    bool valid(SeekAcknowledgementContext const& context) const noexcept {
        // Unsigned subtraction handles GetTickCount64 wrap and fails closed for
        // a backwards clock change. Observations never renew the request age.
        return target_.has_value() && usable(context) && context.generation == generation_ &&
               context.nowMs - requestedAtMs_ < acknowledgementBudgetMs;
    }
    std::optional<double> target_;
    std::optional<double> origin_;
    double previousRate_{}, maximumRate_{}, traveledSeconds_{}, oldClockTravel_{};
    std::uint64_t sampledAtMs_{};
    std::uint64_t generation_{}, requestedAtMs_{};
};
} // namespace media

#pragma once
#include <cmath>
#include <cstdint>
#include <optional>

namespace media {
struct AbRestartContext {
    std::uint64_t generation{}, nowMs{};
    bool backendPresent{}, rangeActive{}, failed{}, closing{}, restoring{};
    bool playing{}, paused{}, ended{}, stopped{};
    double duration{};
    std::optional<bool> seekable{};
};
enum class AbRestartObservation {
    idle, waitingForPlayback, seekReady, waitingForSeek, completed, expired, cancelled
};
struct AbRestartUpdate {
    AbRestartObservation observation{AbRestartObservation::idle};
    std::optional<double> seekTarget{};
};

// Owns only the opt-in EOF restart intent. No I/O, native calls, Snapshot edits,
// automatic retry or default-playback behavior. The host calls Play once after
// request() accepts, then polls normally and invokes the one returned seek only
// after a subsequent actual Playing/readiness observation. Keep the ordinary
// timer alive and suppress AbRepeat.update/EOF advance while pending().
class AbRestart final {
    enum class Phase { idle, playback, seek };
    Phase phase_{Phase::idle};
    std::uint64_t generation_{}, phaseAt_{};
    double a_{}, b_{};

    static bool usable(AbRestartContext const& context) noexcept {
        return context.backendPresent && context.rangeActive && !context.failed && !context.closing;
    }
    AbRestartUpdate finish(AbRestartObservation observation) noexcept {
        cancel();return {observation,{}};
    }
public:
    // Internal convergence limits, not reference animation/playback timings.
    static constexpr std::uint64_t playbackBudgetMs=5000, seekBudgetMs=3000;
    static constexpr double lowerToleranceSeconds=.2, upperToleranceSeconds=.6;
    bool pending() const noexcept {return phase_!=Phase::idle;}
    bool request(double a,double b,AbRestartContext const& context) noexcept {
        if(pending() || !usable(context) || !context.ended || context.paused ||
            context.playing || context.restoring || context.seekable==false ||
            !std::isfinite(a) || !std::isfinite(b) || !std::isfinite(context.duration) ||
            context.duration<=0 || a<0 || b<=a || b>context.duration)
            return false;
        a_=a;b_=b;generation_=context.generation;phaseAt_=context.nowMs;phase_=Phase::playback;
        return true;
    }
    AbRestartUpdate observe(AbRestartContext const& context,double actualPosition,bool seekPending) noexcept {
        if(!pending())return {};
        if(!usable(context) || context.generation!=generation_ || context.paused)
            return finish(AbRestartObservation::cancelled);
        // Known changed metadata can invalidate a range. Temporary unknown
        // metadata during the restarted input remains bounded by the deadline.
        if(std::isfinite(context.duration) && context.duration>0 && b_>context.duration)
            return finish(AbRestartObservation::cancelled);
        const auto budget=phase_==Phase::playback?playbackBudgetMs:seekBudgetMs;
        if(context.nowMs-phaseAt_>=budget)return finish(AbRestartObservation::expired);
        if(phase_==Phase::playback) {
            if(seekPending)return finish(AbRestartObservation::cancelled); // Independent user intent.
            if(context.playing && !context.restoring && context.seekable==false)
                return finish(AbRestartObservation::cancelled);
            if(context.playing && !context.restoring && context.seekable!=false &&
                std::isfinite(context.duration) && context.duration>0) {
                phase_=Phase::seek;phaseAt_=context.nowMs;
                return {AbRestartObservation::seekReady,a_};
            }
            // An ended->Stop->new input transition is allowed here. Explicit
            // Stop must call cancel(); its transient native Stopped readback is
            // not evidence that the user's restart request was cancelled.
            return {AbRestartObservation::waitingForPlayback,{}};
        }
        if(context.stopped)return finish(AbRestartObservation::cancelled);
        if(context.seekable==false)return finish(AbRestartObservation::cancelled);
        if(context.playing && !context.restoring && !seekPending && std::isfinite(actualPosition) &&
            actualPosition>=0 && actualPosition>=a_-lowerToleranceSeconds &&
            actualPosition<=a_+upperToleranceSeconds && actualPosition<b_)
            return finish(AbRestartObservation::completed);
        return {AbRestartObservation::waitingForSeek,{}};
    }
    // Use synchronously for manual seek, pause, Stop, clear/set A/B, session
    // replacement and window teardown. Returns whether an intent was removed.
    bool cancel() noexcept {
        const bool hadIntent=pending();phase_=Phase::idle;generation_=phaseAt_=0;a_=b_=0;return hadIntent;
    }
};
}

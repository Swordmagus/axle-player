#pragma once
#include <algorithm>
#include <cstdint>
#include <limits>

namespace media::owned_cleanup {
enum class WaitState { signaled, pending, failed };
struct WaitObservation { WaitState state; std::uint32_t error{}; };
// Win32 process-wait return codes, kept pure for injected outcome tests. The
// production adapter asserts these values against its Windows SDK constants.
constexpr WaitObservation classifyProcessWait(std::uint32_t status, std::uint32_t lastError) noexcept {
    if (status==0) return {WaitState::signaled,0};
    if (status==258) return {WaitState::pending,0};
    return {WaitState::failed,status==0xffffffffu?lastError:13u};
}
constexpr std::uint64_t saturatingAdd(std::uint64_t base, std::uint64_t delta) noexcept {
    constexpr auto maxVal = (std::numeric_limits<std::uint64_t>::max)();
    return delta > maxVal - base ? maxVal : base + delta;
}
constexpr std::uint32_t boundedBackoffMs(unsigned attempt, std::uint32_t baseMs = 1, std::uint32_t maxMs = 32) noexcept {
    const unsigned shift = attempt > 10u ? 10u : attempt;
    const std::uint64_t raw = std::uint64_t{baseMs ? baseMs : 1u} << shift;
    const std::uint64_t cap = maxMs ? maxMs : 1u;
    return static_cast<std::uint32_t>(raw > cap ? cap : raw);
}
struct TerminationObservation { bool accepted{}; std::uint32_t error{}; };
enum class Reason { none, waitFailed, terminationFailed, exitPending };
struct Result { bool exitConfirmed{}; Reason reason{Reason::none}; std::uint32_t error{}; };
struct State { bool closeRequested{}, terminationAccepted{}, running{}; };
struct Budget {
    std::uint32_t gracefulMs{2500}, forcedMs{1000}, retryMs{250}, sliceMs{25};
};

// Operations are injected for pure tests and map directly to owned Win32 process/job
// operations in production. This helper never restarts a process or pumps arbitrary
// posted UI commands. Only a signalled process grants releaseOwnership().
template<class Operations>
WaitObservation waitUntil(Operations& operations, std::uint64_t deadline, std::uint32_t sliceMs) {
    for (;;) {
        auto observed = operations.probe();
        if (observed.state != WaitState::pending) return observed;
        const auto now = operations.now();
        if (now >= deadline) return observed;
        const auto slice = static_cast<std::uint32_t>(std::min<std::uint64_t>(std::max(1u, sliceMs), deadline - now));
        observed = operations.serviceSynchronousMessages(slice);
        if (observed.state != WaitState::pending) return observed;
    }
}

template<class Operations>
Result step(State& state, Operations& operations, Budget budget = {}) {
    // Native close IPC can call into the controller synchronously. A nested
    // cleanup must defer without terminating/releasing under the outer call.
    if (state.running) return {false, Reason::exitPending, 0};
    state.running=true;
    struct RunningGuard { State& state; ~RunningGuard() noexcept { state.running=false; } } running{state};
    auto finish = [&](WaitObservation observed) -> Result {
        if (observed.state == WaitState::signaled) {
            operations.releaseOwnership();
            return {true, Reason::none, 0};
        }
        return {false, Reason::waitFailed, observed.error};
    };
    auto observed = operations.probe();
    if (observed.state != WaitState::pending) return finish(observed);
    const bool first = !state.closeRequested;
    if (first) {
        // Mark before native IPC, which may synchronously notify the controller.
        state.closeRequested = true;
        operations.requestClose();
        observed = waitUntil(operations, saturatingAdd(operations.now(), budget.gracefulMs), budget.sliceMs);
        if (observed.state != WaitState::pending) return finish(observed);
    }
    TerminationObservation termination{true, 0};
    if (!state.terminationAccepted) {
        termination = operations.terminate();
        state.terminationAccepted = termination.accepted;
    }
    observed = waitUntil(operations, saturatingAdd(operations.now(), first ? budget.forcedMs : budget.retryMs), budget.sliceMs);
    if (observed.state != WaitState::pending) return finish(observed);
    return {false, termination.accepted ? Reason::exitPending : Reason::terminationFailed, termination.error};
}
}

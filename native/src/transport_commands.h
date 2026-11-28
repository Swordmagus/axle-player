#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace media::commands {
// This is the implemented transport subset, not the VLC/MPC-HC command union.
enum class Id : unsigned char {
    playPause, previous, next, back10, forward30, seekTo,
    toggleMute, setVolume, changeVolume, setRate, stop, toggleShuffle, cycleRepeat,
    count
};
enum class Argument : unsigned char { none, seconds, volume, volumeDelta, rate };
struct Descriptor {
    Id id;
    std::string_view key;
    std::wstring_view label;
    Argument argument;
    std::string_view existingHandler;
};
inline constexpr std::array<Descriptor, static_cast<std::size_t>(Id::count)> registry{{
    {Id::playPause, "transport.play-pause", L"Play / pause", Argument::none, "Ui::togglePlay"},
    {Id::previous, "transport.previous", L"Previous", Argument::none, "Ui::adjacent(-1)"},
    {Id::next, "transport.next", L"Next", Argument::none, "Ui::adjacent(1)"},
    {Id::back10, "transport.back-10", L"Skip back 10 seconds", Argument::none, "Ui::skip(back10)"},
    {Id::forward30, "transport.forward-30", L"Skip forward 30 seconds", Argument::none, "Ui::skip(forward30)"},
    {Id::seekTo, "transport.seek-to", L"Seek", Argument::seconds, "PlaybackController::seek"},
    {Id::toggleMute, "transport.toggle-mute", L"Mute / unmute", Argument::none, "PlaybackController::mute"},
    {Id::setVolume, "transport.set-volume", L"Volume", Argument::volume, "PlaybackController::volume"},
    {Id::changeVolume, "transport.change-volume", L"Change volume", Argument::volumeDelta, "PlaybackController::volume"},
    {Id::setRate, "transport.set-rate", L"Playback speed", Argument::rate, "PlaybackController::rate"},
    {Id::stop, "transport.stop", L"Stop", Argument::none, "PlaybackController::stop"},
    {Id::toggleShuffle, "transport.toggle-shuffle", L"Shuffle", Argument::none, "Ui::toggleShuffle"},
    {Id::cycleRepeat, "transport.cycle-repeat", L"Cycle repeat mode", Argument::none, "Ui::cycleRepeat"},
}};
static_assert([] {
    for (std::size_t i = 0; i < registry.size(); ++i) {
        if (static_cast<std::size_t>(registry[i].id) != i) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (registry[i].key == registry[j].key) return false;
    }
    return true;
}());
constexpr Descriptor const* describe(Id id) noexcept {
    const auto index = static_cast<std::size_t>(id);
    return index < registry.size() ? &registry[index] : nullptr;
}
struct Context {
    bool blocked{}; // Closing/close-pending; external UI ownership stays with host.
    bool failed{};
    bool hasBackend{};
    bool restoring{};
    bool steadyPlayback{}; // Actual Playing or Paused, not Opening/Ended.
    std::size_t queueSize{};
    std::uint64_t generation{};
    double position{};
    double duration{};
    int volume{70}; // Current intent, including changes not yet polled.
    bool muted{};   // Current intent; host updates it when accepting mute().
};
struct Request {
    Id id;
    std::optional<double> argument{};
    // Set when a popup captured an earlier session. Ordinary fresh controls may
    // omit it; stale handlers must not affect a replacement backend/session.
    std::optional<std::uint64_t> expectedGeneration{};
};
enum class Outcome : unsigned char {
    accepted, unavailable, invalidArgument, staleGeneration, unknownCommand
};
struct Plan {
    Outcome outcome;
    Id id;
    double number{};
    bool boolean{};
    explicit operator bool() const noexcept { return outcome == Outcome::accepted; }
};
inline Plan resolve(Request const& request, Context const& context) noexcept {
    const auto* descriptor = describe(request.id);
    if (!descriptor) return {Outcome::unknownCommand, request.id};
    if (context.blocked) return {Outcome::unavailable, request.id};
    if (request.expectedGeneration && *request.expectedGeneration != context.generation)
        return {Outcome::staleGeneration, request.id};
    const bool numeric = descriptor->argument != Argument::none;
    if (numeric != request.argument.has_value() ||
        (numeric && !std::isfinite(*request.argument)))
        return {Outcome::invalidArgument, request.id};
    const auto unavailable = Plan{Outcome::unavailable, request.id};
    Plan plan{Outcome::accepted, request.id};
    switch (request.id) {
    case Id::playPause:
        // Host retains idle Play's queue/file-picker behavior.
        return context.failed ? unavailable : plan;
    case Id::previous:
        return context.queueSize || (context.hasBackend && std::isfinite(context.position) &&
                                     context.position > 3) ? plan : unavailable;
    case Id::next:
        return context.queueSize ? plan : unavailable;
    case Id::back10:
    case Id::forward30:
        if (!context.hasBackend || context.failed || context.restoring || !context.steadyPlayback ||
            !std::isfinite(context.position) || !std::isfinite(context.duration) || context.duration <= 0)
            return unavailable;
        plan.number = std::clamp(std::clamp(context.position, 0., context.duration) +
                                    (request.id == Id::back10 ? -10. : 30.), 0., context.duration);
        return plan;
    case Id::seekTo:
        if (!context.hasBackend || context.failed || !std::isfinite(context.duration) || context.duration <= 0)
            return unavailable;
        // Absolute seek may update the controller's pending restore intent.
        plan.number = std::clamp(*request.argument, 0., context.duration);
        return plan;
    case Id::toggleMute:
        if (context.failed) return unavailable;
        plan.boolean = !context.muted;
        return plan;
    case Id::setVolume:
    case Id::changeVolume:
        if (context.failed) return unavailable;
        plan.number = request.id == Id::setVolume ? std::clamp(*request.argument, 0., 100.)
            : std::clamp(std::clamp(context.volume, 0, 100) +
                         std::clamp(*request.argument, -100., 100.), 0., 100.);
        return plan;
    case Id::setRate:
        if (*request.argument < .25 || *request.argument > 4)
            return {Outcome::invalidArgument, request.id};
        if (!context.hasBackend || context.failed) return unavailable;
        plan.number = *request.argument;
        return plan;
    case Id::stop:
        // Retained/error/opening backend cleanup remains reachable.
        return context.hasBackend ? plan : unavailable;
    case Id::toggleShuffle:
    case Id::cycleRepeat:
        return plan;
    case Id::count:
        break;
    }
    return {Outcome::unknownCommand, request.id};
}

// Synchronous, UI-thread-owned and allocation-free in this layer. The host owns
// all effects and persistence. Update host intent before the next invocation.
// Accepted means one handler was invoked, not backend/output acknowledgement.
template<class Host> Plan dispatch(Host& host, Request const& request) {
    auto plan = resolve(request, host.commandContext());
    if (!plan) return plan;
    switch (plan.id) {
    case Id::playPause: host.togglePlay(); break;
    case Id::previous: host.adjacent(-1); break;
    case Id::next: host.adjacent(1); break;
    case Id::back10:
    case Id::forward30:
    case Id::seekTo: host.seek(plan.number); break;
    case Id::toggleMute: host.mute(plan.boolean); break;
    case Id::setVolume:
    case Id::changeVolume: host.volume(static_cast<int>(plan.number)); break;
    case Id::setRate: host.rate(plan.number); break;
    case Id::stop: host.stop(); break;
    case Id::toggleShuffle: host.toggleShuffle(); break;
    case Id::cycleRepeat: host.cycleRepeat(); break;
    case Id::count: break;
    }
    return plan;
}
}

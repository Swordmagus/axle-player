#pragma once
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>

namespace media::timing {
enum class Target : unsigned char { audio, subtitles };
// accepted is a successful native setter, submitted is IPC delivery without
// operation acknowledgement. Neither verifies audible/visible synchronization.
enum class Outcome : unsigned char {
    ready, accepted, submitted, unavailable, unsupported, busy, failed,
    invalidArgument, staleGeneration, unknownCommand
};
struct Request {
    Target target;
    double milliseconds;
    std::uint64_t generation;
};
struct Context {
    bool blocked{}, hasBackend{}, supported{}, steadyPlayback{}, restoring{};
    std::uint64_t generation{};
};
struct Plan {
    Outcome outcome;
    Target target;
    std::int64_t microseconds{};
};
inline bool parseMilliseconds(std::wstring_view text, std::int32_t& value) noexcept {
    const auto space = [](wchar_t ch) { return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n'; };
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    if (text.empty()) return false;
    bool negative = text.front() == L'-';
    if (negative || text.front() == L'+') text.remove_prefix(1);
    if (text.empty()) return false;
    const std::uint64_t limit = negative ? 2147483648ull : 2147483647ull;
    std::uint64_t parsed = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        const auto digit = std::uint64_t(ch - L'0');
        if (parsed > (limit - digit) / 10) return false;
        parsed = parsed * 10 + digit;
    }
    value = std::int32_t(negative ? -std::int64_t(parsed) : std::int64_t(parsed));
    return true;
}
constexpr bool validTarget(Target target) noexcept {
    return target == Target::audio || target == Target::subtitles;
}
// MPC-HC's API parses signed 32-bit milliseconds. Use the common exact range,
// including negative delays, and never truncate sub-millisecond input silently.
constexpr bool validMicroseconds(std::int64_t value) noexcept {
    return value % 1000 == 0 &&
           value >= std::int64_t(std::numeric_limits<std::int32_t>::min()) * 1000 &&
           value <= std::int64_t(std::numeric_limits<std::int32_t>::max()) * 1000;
}
inline Plan resolve(Request const& request, Context const& context) noexcept {
    if (!validTarget(request.target)) return {Outcome::unknownCommand, request.target};
    if (request.generation != context.generation)
        return {Outcome::staleGeneration, request.target};
    if (!std::isfinite(request.milliseconds) ||
        std::trunc(request.milliseconds) != request.milliseconds ||
        request.milliseconds < std::numeric_limits<std::int32_t>::min() ||
        request.milliseconds > std::numeric_limits<std::int32_t>::max())
        return {Outcome::invalidArgument, request.target};
    if (context.blocked || !context.hasBackend || !context.steadyPlayback || context.restoring)
        return {Outcome::unavailable, request.target};
    if (!context.supported) return {Outcome::unsupported, request.target};
    return {Outcome::ready, request.target, std::int64_t(request.milliseconds) * 1000};
}
template<class Apply>
Outcome dispatch(Request const& request, Context const& context, Apply&& apply) {
    auto plan = resolve(request, context);
    if (plan.outcome != Outcome::ready) return plan.outcome;
    auto result = std::forward<Apply>(apply)(plan.target, plan.microseconds);
    // A backend cannot accidentally turn a plan into a success report.
    return result == Outcome::ready ? Outcome::failed : result;
}
} // namespace media::timing

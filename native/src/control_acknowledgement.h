#pragma once
#include <cstdint>
#include <optional>
#include <type_traits>

namespace media {
// UI/backend value-convergence budget, not reference animation timing. This
// owns only a scalar intent; it neither calls a backend nor proves command
// execution. Equality means the observed value currently matches the intent.
template<class T> class PendingValueAck final {
    static_assert(std::is_same_v<T, bool> || std::is_same_v<T, int>,
                  "PendingValueAck supports allocation-free bool/int values only");
public:
    static constexpr std::uint64_t acknowledgementBudgetMs = 2000;

    constexpr void request(T value, std::uint64_t generation, std::uint64_t nowMs) noexcept {
        value_ = value;
        generation_ = generation;
        requestedAtMs_ = nowMs;
    }
    // Const context/paint queries suppress stale/error/expired intent. The next
    // observe physically clears it; queries never renew the acknowledgement age.
    [[nodiscard]] constexpr std::optional<T> intent(std::uint64_t generation, bool failed,
                                                   std::uint64_t nowMs) const noexcept {
        return valid(generation, failed, nowMs) ? value_ : std::nullopt;
    }
    constexpr void observe(T actual, std::uint64_t generation, bool failed,
                           std::uint64_t nowMs) noexcept {
        if (!valid(generation, failed, nowMs) || actual == *value_)
            reset();
    }
    [[nodiscard]] constexpr bool waiting(std::uint64_t generation, bool failed,
                                         std::uint64_t nowMs) const noexcept {
        return valid(generation, failed, nowMs);
    }
    constexpr void reset() noexcept {
        value_.reset();
        generation_ = requestedAtMs_ = 0;
    }
private:
    [[nodiscard]] constexpr bool valid(std::uint64_t generation, bool failed,
                                      std::uint64_t nowMs) const noexcept {
        // Use one monotonic uint64 millisecond clock (GetTickCount64 at the UI).
        // Unsigned subtraction also handles its counter wrap. A backward clock
        // jump larger than the budget fails closed instead of extending a wait.
        return value_.has_value() && generation == generation_ && !failed &&
               nowMs - requestedAtMs_ < acknowledgementBudgetMs;
    }
    std::optional<T> value_;
    std::uint64_t generation_{};
    std::uint64_t requestedAtMs_{};
};
}

#pragma once
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace media {
inline std::optional<double> parsePlaybackTime(std::wstring_view input) noexcept {
    constexpr std::wstring_view spaces=L" \t\r\n";
    const auto first=input.find_first_not_of(spaces);
    if (first==input.npos) return {};
    input=input.substr(first,input.find_last_not_of(spaces)-first+1);
    // Consecutive integer milliseconds must stay distinguishable as doubles.
    constexpr std::uint64_t maxMs=(std::uint64_t{1}<<52)-1;
    std::uint64_t seconds=0;
    for (unsigned field=0;field<3;++field) {
        std::uint64_t value=0;
        std::size_t digits=0;
        while (digits<input.size() && input[digits]>=L'0' && input[digits]<=L'9') {
            const auto digit=static_cast<unsigned>(input[digits]-L'0');
            if (value>(maxMs/1000-digit)/10) return {};
            value=value*10+digit;
            ++digits;
        }
        if (!digits || (field && (digits>2 || value>=60)) || seconds>(maxMs/1000-value)/60) return {};
        seconds=seconds*60+value;
        input.remove_prefix(digits);
        if (input.empty()) return double(seconds);
        if (input.front()==L':') {
            input.remove_prefix(1);
            continue;
        }
        if (input.front()!=L'.' || input.size()<2 || input.size()>10) return {};
        std::uint64_t fraction=0, denominator=1;
        for (const wchar_t ch:input.substr(1)) {
            if (ch<L'0' || ch>L'9') return {};
            fraction=fraction*10+static_cast<unsigned>(ch-L'0');
            denominator*=10;
        }
        if (seconds==maxMs/1000 && fraction*1000>(maxMs%1000)*denominator) return {};
        return static_cast<double>(seconds)+static_cast<double>(fraction)/static_cast<double>(denominator);
    }
    return {};
}

inline bool playbackTimeInRange(double seconds,double duration) noexcept {
    return std::isfinite(seconds) && std::isfinite(duration) && seconds>=0 && duration>0 && seconds<=duration;
}
} // namespace media

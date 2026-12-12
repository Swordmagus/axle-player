#pragma once
#include <algorithm>
#include <cmath>

namespace media::audio_reference {
// Use the portable MPC-HC slider law: amplitude = (percent / 100)^2.
// Both Windows VLC outputs apply their own cubic taper. Convert in both
// directions so the shell and persisted level stay in the same units.
inline constexpr int percent(int value) noexcept { return std::clamp(value, 0, 100); }
inline long directShow(int value, bool muted) noexcept {
    if (muted || value <= 0) return -10000;
    // IBasicAudio accepts hundredths of a decibel. MPC-HC truncates toward zero.
    return static_cast<long>(4000 * std::log10(percent(value) / 100.0));
}
inline int vlc(int value) noexcept {
    double v = percent(value) / 100.0;
    return static_cast<int>(std::lround(100.0 * std::cbrt(v * v)));
}
inline int fromVlc(int reported, int requested) noexcept {
    // Integer native steps collide. Keep an already acknowledged UI position.
    if (reported == vlc(requested)) return percent(requested);
    double v = percent(reported) / 100.0;
    return static_cast<int>(std::lround(100.0 * v * std::sqrt(v)));
}

// VLC 3 simple.c mixes center at 0.7071. Each side uses one surround at
// 0.7071 for 5.1 or two at 0.25 each for 7.1. LAV uses 1/10000 units.
inline constexpr unsigned surroundLevel(int channels, unsigned long speakerMask) noexcept {
    // WAVEFORMATEXTENSIBLE 5.1 (back or side), 7.1 (back and side).
    if (channels == 6 && (speakerMask == 0x3f || speakerMask == 0x60f)) return 7071;
    if (channels == 8 && speakerMask == 0x63f) return 2500;
    return 0;
}
}

#pragma once
#include <cstdint>
#include <optional>

namespace media {
template<class Geometry>
class BasicMpcViewportSchedule {
    using Tick = std::uint64_t;
    std::optional<Geometry> accepted_;
    std::optional<Tick> publishAt_;
    std::optional<Tick> heldSince_;
    Tick settleAt_{};
    static constexpr Tick delayMs = 90;
public:
    void holdSource(Tick now) { heldSince_ = now; }
    void releaseSource() { heldSince_.reset(); }
    bool holdingSource() const { return heldSince_.has_value(); }
    bool shouldCheckMoveLoop(Tick now) const {
        // WM_ENTERSIZEMOVE can precede the native GUI_INMOVESIZE flag.
        return heldSince_ && now - *heldSince_ >= 250;
    }
    bool notify(const Geometry& geometry, bool finalMove, Tick now) {
        if (!finalMove && accepted_ && *accepted_ == geometry) return false;
        accepted_ = geometry;
        if (finalMove) releaseSource();
        settleAt_ = finalMove ? now : now + delayMs;
        if (!publishAt_ || finalMove) publishAt_ = settleAt_;
        return true;
    }
    bool settling(Tick now) const { return now < settleAt_; }
    bool deferSourceLayout(Tick now) const { return holdingSource() || settling(now); }
    bool takePublication(Tick now) {
        if (!publishAt_ || (now < *publishAt_ && settling(now))) return false;
        if (settling(now)) publishAt_ = now + delayMs;
        else publishAt_.reset();
        return true;
    }
};
}

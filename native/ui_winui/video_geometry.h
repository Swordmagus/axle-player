// Native-host placement only. Backends retain ownership of DAR/SAR/rotation
// and aspect-fit; this module never crops, stretches or zooms a video frame.
#pragma once
#include <cmath>
#include <limits>
#include <optional>

namespace media::presentation {
struct DipRect {
    double x{}, y{}, width{}, height{};
};
struct PixelRect {
    int left{}, top{}, right{}, bottom{};
    constexpr int width() const noexcept { return right - left; }
    constexpr int height() const noexcept { return bottom - top; }
    constexpr bool operator==(PixelRect const &) const noexcept = default;
};
enum class PlacementStatus { ready, invalidInput, empty, outsideClient };
struct VideoPlacement {
    PlacementStatus status{PlacementStatus::invalidInput};
    std::optional<PixelRect> requested;
    constexpr bool ready() const noexcept { return status == PlacementStatus::ready; }
};

// Round shared edges, rather than origin and size independently. Fractional
// DPI can otherwise put the last pixel outside the client despite adjacent
// XAML elements sharing an edge. Allow at most one physical pixel of right
// or bottom rounding. Reject larger overshoots from a stale layout.
inline VideoPlacement videoPlacement(DipRect anchor, double scale, int clientWidth,
                                     int clientHeight) noexcept {
    if (!std::isfinite(scale) || scale <= 0 || !std::isfinite(anchor.x) ||
        !std::isfinite(anchor.y) || !std::isfinite(anchor.width) ||
        !std::isfinite(anchor.height) || anchor.width < 0 || anchor.height < 0)
        return {};
    if (clientWidth <= 0 || clientHeight <= 0 || anchor.width == 0 || anchor.height == 0)
        return {PlacementStatus::empty, {}};
    auto edge = [scale](double dip) -> std::optional<int> {
        const auto value = std::round(dip * scale);
        if (!std::isfinite(value) || value < std::numeric_limits<int>::min() ||
            value > std::numeric_limits<int>::max())
            return {};
        return static_cast<int>(value);
    };
    const auto left = edge(anchor.x), top = edge(anchor.y),
               right = edge(anchor.x + anchor.width), bottom = edge(anchor.y + anchor.height);
    if (!left || !top || !right || !bottom)
        return {};
    PixelRect requested{*left, *top, *right, *bottom};
    if (requested.left < 0 || requested.top < 0 ||
        static_cast<long long>(requested.right) > static_cast<long long>(clientWidth) + 1 ||
        static_cast<long long>(requested.bottom) > static_cast<long long>(clientHeight) + 1)
        return {PlacementStatus::outsideClient, requested};
    if (requested.right > clientWidth) requested.right = clientWidth;
    if (requested.bottom > clientHeight) requested.bottom = clientHeight;
    // Compare edges before subtracting: rejected unbounded coordinates cannot
    // overflow PixelRect::width/height.
    if (requested.right <= requested.left || requested.bottom <= requested.top)
        return {PlacementStatus::empty, requested};
    return {PlacementStatus::ready, requested};
}

inline VideoPlacement footerOverlayPlacement(int clientWidth, int clientHeight, double scale,
                                              double footerDip) noexcept {
    if (!std::isfinite(scale) || scale <= 0 || !std::isfinite(footerDip) || footerDip <= 0)
        return {};
    return videoPlacement({0, clientHeight / scale - footerDip, clientWidth / scale, footerDip},
                          scale, clientWidth, clientHeight);
}

constexpr bool appliedVideoPlacement(VideoPlacement const &placement,
                                      std::optional<PixelRect> actual) noexcept {
    return placement.ready() && actual && actual == placement.requested;
}

constexpr char const *placementStatusName(PlacementStatus status) noexcept {
    switch (status) {
    case PlacementStatus::ready: return "ready";
    case PlacementStatus::invalidInput: return "invalid-input";
    case PlacementStatus::empty: return "empty-layout";
    case PlacementStatus::outsideClient: return "outside-client";
    }
    return "unknown";
}
} // namespace media::presentation

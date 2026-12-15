// Independent presentation rules from the pinned Media Player observations.
// This module has no backend, HWND, timer, XAML or operating-system dependency.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

namespace media::presentation {
enum class Surface {
    library,
    nowPlaying
};
enum class WindowMode {
    normal,
    fullscreen,
    compact
};
enum class ChromePhase {
    visible,
    idlePending,
    hiding,
    hidden,
    revealing
};
enum class SkipCommand {
    back10,
    forward30
};

struct State {
    Surface surface{Surface::library};
    WindowMode window{WindowMode::normal};
    bool videoSelected{};
    double clientHeight{800};
    bool maximized{};
};
struct Layout {
    bool sidebarVisible{true};
    bool artworkVisible{true};
    bool skipVisible{};
    bool informationVisible{true};
    bool progressVisible{true};
    bool rightCommandsVisible{true};
    bool blackPresentation{};
    bool titlebarVisible{true};
    bool shuffleRepeatVisible{true};
    bool adjacentVisible{true};
    bool windowButtonsVisible{true};
    bool volumeVisible{true};
    double footerHeight{116};
    double footerBottomInset{};
    double timelineInset{8};
    double clockColumnWidth{57};
    double titleInset{};
    double titleFontSize{20};
    double artworkWidth{128};
    double playHitSize{50};
    double sideColumnWidth{330};
    double centerWidth{224};
    // A static capture does not establish an inactivity timeout or trajectory.
    ChromePhase chrome{ChromePhase::visible};
    bool inactivityHidingEnabled{};
    bool operator==(Layout const&) const = default;
};

inline Layout layout(State state, double availableWidth = 1400) noexcept {
    Layout result;
    result.skipVisible = state.videoSelected;
    if (state.surface == Surface::nowPlaying) {
        result.sidebarVisible = false;
        result.artworkVisible = false;
        result.skipVisible = true;
        result.blackPresentation = true;
        // Maximized playback and fullscreen can have the same client. Keep
        // their controls at the same distance from the edges.
        const bool usesScreenInsets = state.window == WindowMode::fullscreen || state.maximized;
        result.footerHeight = usesScreenInsets ? 149 : 117;
        result.footerBottomInset = usesScreenInsets ? 32 : 0;
        result.timelineInset = usesScreenInsets ? 40 : 16;
        result.clockColumnWidth = 61;
        result.titleInset = result.timelineInset;
        result.titlebarVisible = state.window != WindowMode::fullscreen;
        result.titleFontSize = 16;
        result.playHitSize = 50;
        if (state.window == WindowMode::normal) {
            // Keep the draggable title and its buttons clear even in a very
            // short window. Give up the timeline only when a usable row and
            // a 36-DIP play button physically cannot fit underneath it.
            constexpr double titleHeight=32, separation=4, timelineHeight=34, minimumButton=36;
            const double space=std::max(0.,state.clientHeight-titleHeight-separation);
            result.progressVisible=space>=timelineHeight+minimumButton;
            const double inset=space>=result.footerHeight ? result.footerBottomInset : 0;
            result.footerHeight=space<minimumButton?0.:std::min(space,result.progressVisible?117.+inset:48.);
            result.footerBottomInset=inset;
            result.playHitSize=result.footerHeight==0 ? 0 : std::clamp(result.footerHeight-inset-(result.progressVisible?timelineHeight:0.),
                                         minimumButton,50.);
        }
    }
    const double width = std::max(0., std::isfinite(availableWidth) ? availableWidth : 1400.);
    const auto measureCenter = [&] {
        const unsigned small = (result.shuffleRepeatVisible ? 2 : 0) + (result.adjacentVisible ? 2 : 0) +
                               (result.skipVisible ? 2 : 0);
        return result.playHitSize + 8. + small * 44.;
    };
    if (state.window == WindowMode::compact) {
        result.titlebarVisible=false;
        result.sidebarVisible = false;
        result.artworkVisible = false;
        result.skipVisible = state.videoSelected;
        result.informationVisible = false;
        result.progressVisible = false;
        result.rightCommandsVisible = false;
        result.blackPresentation = true;
        result.footerHeight = 48;
        result.footerBottomInset = 0;
        result.sideColumnWidth = 0;
        result.playHitSize = 36;
        if (width < measureCenter()) result.shuffleRepeatVisible = false;
        if (width < measureCenter()) result.adjacentVisible = false;
        if (width < measureCenter()) result.skipVisible = false;
        result.centerWidth = measureCenter();
        return result;
    }
    const double interior = std::max(0., width - (result.blackPresentation ? 0 : 10));
    double rightWidth = 220;
    if (interior < measureCenter() + 2 * rightWidth) {
        result.windowButtonsVisible = false;
        rightWidth = 132;
    }
    if (interior < measureCenter() + 2 * rightWidth)
        result.shuffleRepeatVisible = false;
    if (interior < measureCenter() + 2 * rightWidth)
        result.adjacentVisible = false;
    if (interior < measureCenter() + 2 * rightWidth) {
        result.volumeVisible = false;
        rightWidth = 44;
    }
    if (interior < measureCenter() + 2 * rightWidth)
        result.skipVisible = false;
    result.centerWidth = measureCenter();
    result.sideColumnWidth = std::min(330., std::max(0., (interior - result.centerWidth) / 2));
    const bool preview = state.surface == Surface::library && state.videoSelected;
    result.informationVisible = result.sideColumnWidth >= (preview ? 64 : 80);
    result.artworkVisible = result.artworkVisible && result.sideColumnWidth >= (preview ? 64 : 180);
    if (preview) result.artworkWidth = std::min(result.artworkWidth, result.sideColumnWidth);
    return result;
}

// Unknown/live duration, nonfinite clocks and a non-ready session are rejected.
// Normalizing the current clock before adding the delta also handles small
// end-of-file timestamp overshoots without producing an out-of-range seek.
inline std::optional<double> skipTarget(double position, double duration, SkipCommand command,
                                        bool sessionReady) noexcept {
    if (!sessionReady || !std::isfinite(position) || !std::isfinite(duration) || duration <= 0)
        return std::nullopt;
    const double delta = command == SkipCommand::back10 ? -10 : 30;
    return std::clamp(std::clamp(position, 0., duration) + delta, 0., duration);
}

inline double remainingSeconds(double position, double duration) noexcept {
    if (!std::isfinite(position) || !std::isfinite(duration) || duration <= 0)
        return 0;
    return duration - std::clamp(position, 0., duration);
}

constexpr bool videoVisible(bool hasPresentationSlot, bool hasBackend, bool audioOnly, bool error,
                            bool closing) noexcept {
    // A quarantined backend may remain owned after failure. Its HWND must stay
    // alive for cleanup, but ownership alone must never make it visible again.
    return hasPresentationSlot && hasBackend && !audioOnly && !error && !closing;
}

inline std::wstring clockText(double seconds) {
    // Bound untrusted metadata before conversion to an integer. 999999 hours
    // is a display bound, not a supported-content or precision claim.
    constexpr double maximum = 999999. * 3600 + 3599;
    const auto value =
        static_cast<std::uint64_t>(std::llround((std::isfinite(seconds) ? std::clamp(seconds,0.,maximum) : 0.)*1000.))/1000;
    auto minutes = std::to_wstring(value / 60 % 60);
    auto remainder = std::to_wstring(value % 60);
    if (minutes.size() == 1)
        minutes.insert(0, 1, L'0');
    if (remainder.size() == 1)
        remainder.insert(0, 1, L'0');
    return std::to_wstring(value / 3600) + L":" + minutes + L":" + remainder;
}
inline std::wstring frameClockText(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) seconds = 0.;
    const auto ms = static_cast<std::uint64_t>(std::llround(std::min(seconds, 3599999999.) * 1000.));
    const auto fraction = std::to_wstring(1000 + ms % 1000).substr(1);
    return clockText(static_cast<double>(ms / 1000)) + L"." + fraction;
}
} // namespace media::presentation

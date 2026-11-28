#include "../ui_winui/presentation_policy.h"
#include <iostream>
#include <limits>

int main() {
    using namespace media::presentation;
    unsigned passed{}, failed{};
    auto check = [&](bool condition, char const *id) {
        std::cout << (condition ? "PASS " : "FAIL ") << id << '\n';
        condition ? ++passed : ++failed;
    };
    const auto home = layout({});
    check(home.sidebarVisible && home.artworkVisible && !home.skipVisible && home.footerHeight == 116 &&
              home.playHitSize == 50,
          "PRES-001 baseline-library-presentation");
    const auto now = layout({Surface::nowPlaying, WindowMode::normal});
    check(!now.sidebarVisible && !now.artworkVisible && now.skipVisible && now.blackPresentation &&
              now.footerHeight == 117 && now.titleFontSize == 16 && now.titleInset == 16 &&
              now.playHitSize == 50,
          "PRES-002 measured-now-playing-normal");
    check(now.timelineInset == 16 && now.timelineInset + now.clockColumnWidth == 77,
          "PRES-003 normal-clock-and-slider-origin");
    const auto shortVideo=layout({Surface::nowPlaying,WindowMode::normal,true,116},535);
    check(shortVideo.progressVisible && shortVideo.footerHeight==80 && shortVideo.playHitSize==46,
          "PRES-short-window-keeps-seek-and-title-separated");
    bool fitsShortHeights=true;
    for (int height=0;height<=160;++height) {
        const auto rules=layout({Surface::nowPlaying,WindowMode::normal,true,double(height)},535);
        if (rules.footerHeight==0) fitsShortHeights &= rules.playHitSize==0;
        if (rules.footerHeight>0) {
            fitsShortHeights &= height-rules.footerHeight>=36 &&
                rules.footerHeight >= rules.playHitSize+(rules.progressVisible?34:0);
        }
    }
    check(fitsShortHeights,"PRES-short-window-controls-fit-every-integer-height");
    const auto full = layout({Surface::nowPlaying, WindowMode::fullscreen});
    check(full.footerHeight == 149 && full.footerBottomInset == 32 &&
              full.footerHeight - full.footerBottomInset == now.footerHeight && full.timelineInset == 40 &&
              full.timelineInset + full.clockColumnWidth == 101,
          "PRES-004 fullscreen-preserves-control-offsets");
    const auto maximized = layout({Surface::nowPlaying, WindowMode::normal, true, 2160, true}, 3840);
    const auto monitorFull = layout({Surface::nowPlaying, WindowMode::fullscreen, true, 2160}, 3840);
    check(maximized.titlebarVisible && !monitorFull.titlebarVisible &&
              maximized.footerHeight == monitorFull.footerHeight &&
              maximized.footerBottomInset == monitorFull.footerBottomInset &&
              maximized.timelineInset == monitorFull.timelineInset &&
              maximized.titleInset == monitorFull.titleInset,
          "maximized-and-fullscreen-keep-the-same-controls-at-monitor-size");
    const auto shortMaximized = layout({Surface::nowPlaying, WindowMode::normal, true, 126, true}, 650);
    check(shortMaximized.footerBottomInset == 0 && shortMaximized.footerHeight == 90 &&
              shortMaximized.progressVisible && shortMaximized.playHitSize == 50,
          "short-maximized-window-prioritizes-usable-controls-over-padding");
    const auto mini = layout({Surface::nowPlaying, WindowMode::compact});
    check(mini.footerHeight == 48 && !mini.progressVisible && !mini.informationVisible &&
              !mini.rightCommandsVisible && !mini.skipVisible && mini.sideColumnWidth == 0,
          "PRES-005 preserve-existing-compact-extension");
    bool visibleOnly = true;
    for (auto surface : {Surface::library, Surface::nowPlaying})
        for (auto window : {WindowMode::normal, WindowMode::fullscreen, WindowMode::compact}) {
            const auto rules = layout({surface, window});
            visibleOnly =
                visibleOnly && rules.chrome == ChromePhase::visible && !rules.inactivityHidingEnabled;
        }
    check(visibleOnly, "PRES-006 no-invented-auto-hide-policy");
    check(skipTarget(350, 5280, SkipCommand::back10, true) == 340, "PRES-007 actual-back-ten-target");
    check(skipTarget(350, 5280, SkipCommand::forward30, true) == 380,
          "PRES-008 actual-forward-thirty-target");
    check(skipTarget(3, 20, SkipCommand::back10, true) == 0, "PRES-009 back-clamped-at-zero");
    check(skipTarget(19, 20, SkipCommand::forward30, true) == 20, "PRES-010 forward-clamped-at-duration");
    check(!skipTarget(5, 0, SkipCommand::forward30, true) && !skipTarget(5, -1, SkipCommand::back10, true),
          "PRES-011 unknown-or-invalid-duration-rejected");
    check(!skipTarget(5, 20, SkipCommand::back10, false),
          "PRES-012 opening-error-or-unready-session-rejected");
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto infinity = std::numeric_limits<double>::infinity();
    check(!skipTarget(nan, 20, SkipCommand::back10, true) &&
              !skipTarget(5, infinity, SkipCommand::forward30, true) &&
              !skipTarget(infinity, 20, SkipCommand::forward30, true),
          "PRES-013 nonfinite-clock-rejected");
    check(skipTarget(21, 20, SkipCommand::back10, true) == 10 &&
              skipTarget(-1, 20, SkipCommand::forward30, true) == 20,
          "PRES-014 normalize-clock-overshoot-before-delta");
    check(clockText(350) == L"0:05:50" && clockText(4930) == L"1:22:10", "PRES-015 captured-clock-format");
    check(frameClockText(0) == L"0:00:00.000" && frameClockText(3.042) == L"0:00:03.042" &&
              frameClockText(3.25) == L"0:00:03.250", "paused-clock-preserves-valid-zero-and-milliseconds");
    check(frameClockText(3599.9999) == L"1:00:00.000" && frameClockText(nan) == L"0:00:00.000" &&
              frameClockText(-1) == L"0:00:00.000", "paused-clock-carries-rounded-time-and-handles-unavailable-time");
    check(remainingSeconds(350, 5280) == 4930 && clockText(remainingSeconds(350, 5280)) == L"1:22:10",
          "PRES-016 remaining-time-not-total-duration");
    check(remainingSeconds(5281, 5280) == 0 && remainingSeconds(-1, 5280) == 5280 &&
              remainingSeconds(5, 0) == 0 && remainingSeconds(nan, 20) == 0,
          "PRES-017 remaining-time-boundaries");
    check(clockText(-1) == L"0:00:00" && clockText(nan) == L"0:00:00" && clockText(infinity) == L"0:00:00" &&
              clockText(1e100) == L"999999:59:59",
          "PRES-018 safe-clock-format-boundaries");
    const auto width900 = layout({Surface::nowPlaying, WindowMode::normal}, 900);
    const auto width960 = layout({Surface::nowPlaying, WindowMode::normal}, 960);
    check(width900.centerWidth == 322 && width900.sideColumnWidth == 289 && width960.centerWidth == 322 &&
              width960.sideColumnWidth == 319 && width900.skipVisible && width960.skipVisible,
          "PRES-019 narrow-nine-hundred-and-nine-sixty-fit");
    bool fits = true;
    for (double width :
         {1400., 974., 960., 900., 650., 640., 474., 473., 386., 385., 298., 297., 226., 225., 146.}) {
        const auto rules = layout({Surface::nowPlaying, WindowMode::normal}, width);
        const double rightWidth = rules.windowButtonsVisible ? 220 : rules.volumeVisible ? 132 : 44;
        fits = fits && rules.sideColumnWidth >= rightWidth &&
               rules.centerWidth + rules.sideColumnWidth * 2 <= width;
    }
    check(fits, "PRES-020 responsive-command-groups-fit-at-boundaries");
    const auto wideAgain = layout({Surface::nowPlaying, WindowMode::normal}, 1400);
    check(wideAgain.sideColumnWidth == 330 && wideAgain.skipVisible && wideAgain.shuffleRepeatVisible &&
              wideAgain.adjacentVisible && wideAgain.windowButtonsVisible && wideAgain.volumeVisible,
          "PRES-021 wide-reference-geometry-restored");
    check(videoVisible(true, true, false, false, false) && !videoVisible(true, true, false, true, false) &&
              !videoVisible(true, true, false, false, true) &&
              !videoVisible(false, true, false, false, false),
          "PRES-022 retained-error-surface-stays-hidden-without-destruction");
    const auto libraryVideo = layout({Surface::library, WindowMode::normal, true}, 1400);
    check(libraryVideo.artworkVisible && libraryVideo.artworkWidth == 128 && libraryVideo.skipVisible,
          "PRES-023 library-video-has-full-preview-and-both-skip-commands");
    const auto narrowVideo = layout({Surface::library, WindowMode::normal, true}, 375);
    check(narrowVideo.skipVisible && narrowVideo.informationVisible && narrowVideo.artworkVisible &&
              narrowVideo.artworkWidth == narrowVideo.sideColumnWidth && narrowVideo.artworkWidth < 128 &&
              narrowVideo.sideColumnWidth * 2 + narrowVideo.centerWidth <= 365,
          "PRES-024 library-preview-and-skip-commands-fit-narrow-window");
    const auto tinyVideo = layout({Surface::library, WindowMode::normal, true}, 225);
    check(!tinyVideo.skipVisible && tinyVideo.rightCommandsVisible && tinyVideo.sideColumnWidth >= 44,
          "PRES-025 overflow-reachable-at-smallest-library-width");
    const auto compactVideo = layout({Surface::nowPlaying, WindowMode::compact, true}, 180);
    check(compactVideo.skipVisible && !compactVideo.adjacentVisible && !compactVideo.shuffleRepeatVisible &&
              compactVideo.centerWidth <= 180 && !compactVideo.informationVisible,
          "PRES-026 compact-video-keeps-both-skip-commands-within-window");
    const auto narrowMini = layout({Surface::nowPlaying, WindowMode::compact, true}, 100);
    check(!narrowMini.skipVisible && narrowMini.centerWidth <= 100,
          "compact-video-keeps-play-button-inside-a-100-DIP-client");
    std::cout << "RESULT " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}

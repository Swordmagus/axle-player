#pragma once
#include "backend.h"
#include <cmath>
#include <limits>
#include <thread>

namespace media {
namespace vlc_detail {
// Retire audio-only paused libVLC pipelines after 120 seconds of continuous
// background pause with exact-PTS resume, while preserving live video frames
// and DirectComposition extent contracts on paused video windows (BUG-047).
inline constexpr ULONGLONG pausedDwellRetireMs = 120000;

inline void joinOpeningWorker(std::jthread& worker) {
    if (!worker.joinable()) return;
    worker.request_stop();
    const HANDLE thread = worker.native_handle();
    // VLC may send to the host HWND while starting or releasing a video output.
    // Service synchronous messages without dispatching queued UI actions.
    while (MsgWaitForMultipleObjectsEx(1, &thread, INFINITE, QS_SENDMESSAGE,
                                       MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 + 1) {
        MSG message{};
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
    worker.join();
}

inline std::int64_t seekMilliseconds(double seconds, std::int64_t duration) noexcept {
    if (!std::isfinite(seconds) || seconds <= 0) return 0;
    const auto maximum = duration > 0 ? duration : (std::numeric_limits<std::int64_t>::max)();
    const auto limit = static_cast<double>(maximum);
    if (seconds >= limit / 1000.) return maximum;
    const double milliseconds = seconds * 1000.;
    // Multiplication close to the limit can round up to the next representable double.
    if (milliseconds >= limit) return maximum;
    return static_cast<std::int64_t>(milliseconds);
}
} // namespace vlc_detail

// The interface is native C++; decoding/rendering is provided by the bundled,
// unmodified official LibVLC C library, loaded only when media is opened.
class VlcBackend final : public Backend {
public:
    explicit VlcBackend(std::filesystem::path runtime);
    void setStateChangedCallback(StateChangedCallback callback) override;
    bool prepareRtx(bool enable) override;
    std::uint32_t rtxStatus() const override;
    ~VlcBackend() override;
    const wchar_t* id() const override;
    const wchar_t* name() const override;
    Capabilities capabilities() const override;
    bool open(const std::wstring& path, HWND video, HWND controller, std::wstring& error) override;
    Snapshot poll() override;
    void play() override;
    void pause() override;
    void stop() override;
    void seek(double seconds) override;
    void volume(int value) override;
    void mute(bool value) override;
    void rate(double value) override;
    std::vector<Track> audioTracks() override;
    std::vector<Track> subtitleTracks() override;
    void audioTrack(int id) override;
    void subtitleTrack(int id) override;
    void resize(int width, int height) override;
    void settings(HWND owner) override;
    void shutdown() override;
    bool addSubtitle(const std::wstring& path) override;
    bool snapshot(const std::wstring& path) override;
    bool equalizerSupported() const override;
    std::shared_future<SubmissionResult> applyEqualizer(const EqualizerSettings& config) override;
    void nextFrame() override;
    void chapter(int direction) override;
    NavigationChoices navigationChoices();
    std::shared_future<NavigationChoices> requestNavigation() override;
    bool selectNavigation(NavigationKind kind, int id, int title) override;
    void audioDelay(long long microseconds) override;
    void subtitleDelay(long long microseconds) override;
    timing::Outcome setTimingDelay(timing::Target target, std::int64_t microseconds) override;

    // Diagnostic counters for lifecycle verification; these do not start VLC.
    bool hasNativePlayer() const;
    bool hasNativeInstance() const;
    std::wstring nativeVersion() const;
    bool openingNativePlayer() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

#pragma once
#include "backend.h"
#include "pending_seek_acknowledgement.h"
#include <cstdint>
#include <functional>
#include <optional>

namespace media {
enum class StartupFailure { none, host, source, decoder, other };
// UI-thread-owned coordinator. Forward WM_COPYDATA to copyData(), and call poll()
// from the UI's playback timer. It owns at most one native backend at a time.
class PlaybackController final {
public:
    explicit PlaybackController(std::filesystem::path projectRoot, std::filesystem::path isolatedVlcWorker = {});
    ~PlaybackController();
    PlaybackController(const PlaybackController&) = delete;
    PlaybackController& operator=(const PlaybackController&) = delete;
    bool open(const std::wstring& path, HWND video, HWND controller,
              const std::wstring& choice, std::wstring& error);
    Snapshot poll(SeekAcknowledgementObservation* seekObservation = nullptr);
    // Optional surface preparation on the UI thread, after the previous engine
    // retires and just before the next engine opens its output.
    void setPrepareVideo(std::function<void(HWND)> callback) { prepareVideo_ = std::move(callback); }
    bool setMpcRuntime(std::filesystem::path directory);
    // Borrow only for an immediate advanced call; open/switch/shutdown invalidates it.
    Backend* backend() const noexcept { return active_.get(); }
    bool copyData(HWND sender, const COPYDATASTRUCT& data);
    bool switchBackend(const std::wstring& choice, std::wstring& error);
    bool switchVlcScaler(bool enable, std::wstring& error);
    // Keep the UI message loop running while an isolated worker drains its decoder.
    // Poll until backend() is null before destroying the HWND or controller.
    void requestShutdown() noexcept;
    void shutdown() noexcept;
    // Use these common controls during startup/handoff so a pending restore cannot
    // overwrite the user's newer choice. Advanced backend calls remain available.
    CommandAdmission play();
    bool pause();
    CommandAdmission stop(bool releaseGraph = false);
    CommandAdmission seek(double seconds);
    // The WinUI timeline uses the same pending request for its displayed clock
    // and for a final scrub accepted directly by the active backend.
    PendingSeekAck& seekAcknowledgement() noexcept { return pendingSeek_; }
    SeekAcknowledgementContext seekContext(ULONGLONG now, bool closing = false) const noexcept;
    CommandAdmission volume(int value);
    CommandAdmission mute(bool value);
    CommandAdmission rate(double value);
    double playbackRate() const noexcept { return state_.rate; }
    // Absolute milliseconds, only for this generation's Playing/Paused input.
    // Never queues/replays a request into a replacement session or engine.
    timing::Outcome setTimingDelay(timing::Request const& request);
    bool restoring() const noexcept { return restore_.has_value(); }
    bool retiring() const noexcept { return retiring_; }
    const std::wstring& choice() const noexcept { return choice_; }
    std::uint64_t generation() const noexcept { return generation_; }
    StartupFailure startupFailure() const noexcept { return startupFailure_; }
    bool hostStartupFailed() const noexcept { return startupFailure_ == StartupFailure::host; }
    const diagnostic::History& diagnostics() const noexcept { return *diagnostics_; }
    void recordDiagnostic(diagnostic::Origin origin) noexcept;
private:
    struct Restore {
        Snapshot desired;
        std::uint64_t generation = 0;
        bool seek = false;
        bool paused = false;
        // Track IDs may only be reused when reopening the same file on VLC.
        std::optional<int> vlcAudio, vlcSubtitle;
        ULONGLONG pauseRequestedAt = 0;
        std::optional<ULONGLONG> positionIssuedAt;
        double positionBeforeSeek = 0;
    };
    std::filesystem::path root_, isolatedVlcWorker_, mpcRuntime_;
    std::unique_ptr<Backend> active_;
    Snapshot state_;
    std::shared_ptr<diagnostic::History> diagnostics_=std::make_shared<diagnostic::History>();
    std::optional<Restore> restore_;
    PendingSeekAck pendingSeek_;
    std::function<void(HWND)> prepareVideo_;
    HWND video_ = nullptr, controller_ = nullptr;
    std::wstring path_, choice_ = L"vlc";
    std::uint64_t generation_ = 0;
    bool changing_ = false, cleanupPending_ = false, lastPausedIntent_ = false, retiring_ = false;
    bool deferredClose_ = false;
    StartupFailure startupFailure_ = StartupFailure::none;
    bool startupPending_ = false;
    bool openWithVlcScaler_ = false;
    bool begin(const std::wstring& path, HWND video, HWND controller,
               const std::wstring& choice, const Snapshot& desired,
               bool restorePosition, bool restorePaused, std::wstring& error, bool vlcScaler = false);
    bool releaseActive() noexcept;
    bool retireForTransition() noexcept;
    bool openSelected(std::wstring& error);
    Snapshot pollBackend();
    void observeRestorePosition();
    void close(bool cooperative) noexcept;
    void fail(const std::wstring& error, diagnostic::Origin origin) noexcept;
    CommandAdmission checked(CommandAdmission result) noexcept;
};
}

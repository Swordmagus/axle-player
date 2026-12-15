#pragma once
#include "backend.h"
#include "pending_seek_acknowledgement.h"
#include "win32_handle.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace media {
enum class StartupFailure { none, host, source, decoder, other };
// UI-thread-owned coordinator. Forward WM_COPYDATA to copyData(), and call poll()
// when woken by stateChangedEvent() / StateChangedCallback or active timeline ticks.
// It owns at most one native backend at a time.
class PlaybackController final {
public:
    using StateChangedCallback = std::function<void()>;

    // Bitmask of backend adapters compiled into this binary (A11 / BUG-039).
    static constexpr std::uint32_t kAdapterDirectShow = 1u << 0;
    static constexpr std::uint32_t kAdapterVlc        = 1u << 1;
    static constexpr std::uint32_t kAdapterMpv        = 1u << 2;
    static constexpr std::uint32_t kAdapterMpcCompat  = 1u << 3;

    static constexpr std::uint32_t compiledAdaptersMask() noexcept {
        std::uint32_t mask = kAdapterDirectShow;
#if AXLE_ENABLE_VLC
        mask |= kAdapterVlc;
#endif
#if AXLE_ENABLE_MPV
        mask |= kAdapterMpv;
#endif
#if AXLE_ENABLE_MPC_COMPAT
        mask |= kAdapterMpcCompat;
#endif
        return mask;
    }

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
    // Event-driven dirty notification hook (BUG-016 / R07).
    // Fires on backend worker threads or UI state transitions; callback must be non-blocking.
    void setStateChangedCallback(StateChangedCallback callback);
    // Borrowed auto-reset Win32 event signaled whenever playback state becomes dirty.
    // Valid for the lifetime of this PlaybackController.
    HANDLE stateChangedEvent() const noexcept;
    // Monotonic dirty counter incremented on every backend or controller state change.
    std::uint64_t dirtySequence() const noexcept;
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
    struct StateSignal {
        win32::UniqueHandle event;
        std::atomic<std::uint64_t> sequence{0};
        mutable std::mutex callbackMutex;
        StateChangedCallback callback;

        StateSignal() noexcept
            : event(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}

        void notify() noexcept {
            sequence.fetch_add(1, std::memory_order_release);
            if (event) SetEvent(event.get());
            StateChangedCallback cb;
            {
                std::lock_guard lock(callbackMutex);
                cb = callback;
            }
            if (cb) {
                try { cb(); } catch (...) {}
            }
        }
    };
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
    std::shared_ptr<StateSignal> stateSignal_=std::make_shared<StateSignal>();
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
    void notifyDirty() noexcept;
    CommandAdmission checked(CommandAdmission result) noexcept;
};
}

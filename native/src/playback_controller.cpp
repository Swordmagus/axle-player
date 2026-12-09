#include "playback_controller.h"
#include "backend_debug.h"
#ifdef MEDIA_ENABLE_ISOLATED_VLC
#include "isolated_vlc_backend.h"
#endif
#include "directshow_backend.h"
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <exception>
#include <utility>

namespace media {
namespace {
std::wstring normalizedChoice(std::wstring choice) {
    std::transform(choice.begin(), choice.end(), choice.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    return choice;
}
bool validChoice(const std::wstring& choice) { return choice == L"vlc" || choice == L"mpc" || choice == L"directshow"; }
struct ChangingGuard {
    bool& value;
    bool previous;
    explicit ChangingGuard(bool& flag) : value(flag), previous(flag) { value = true; }
    ~ChangingGuard() { value = previous; }
};
}
PlaybackController::PlaybackController(std::filesystem::path root, std::filesystem::path isolatedVlcWorker)
    : root_(std::filesystem::absolute(std::move(root))), isolatedVlcWorker_(std::move(isolatedVlcWorker)) {}
PlaybackController::~PlaybackController() { shutdown(); }

bool PlaybackController::setMpcRuntime(std::filesystem::path directory) {
    std::error_code error;
    if (!directory.is_absolute() || !std::filesystem::is_regular_file(directory / L"mpc-hc64.exe", error))
        return false;
    if (std::filesystem::equivalent(directory, root_ / L"runtimes" / L"mpc-hc-x64", error) || error)
        return false;
    mpcRuntime_ = std::move(directory);
    return true;
}
bool PlaybackController::retireForTransition() noexcept {
#ifdef MEDIA_ENABLE_ISOLATED_VLC
    if (active_ && !isolatedVlcWorker_.empty()) {
        const auto status = retireIsolatedVlc(*active_);
        retiring_ = status != WorkerRetirement::useShutdown;
        if (status == WorkerRetirement::overdue) {
            state_.status = Status::error;
            recordDiagnostic(MEDIA_ORIGIN(retirement));
            try { state_.error = L"The previous VLC worker is still closing."; } catch (...) {}
            return false;
        }
        if (retiring_) return true;
    }
#endif
    if (active_) {
        const auto status = active_->requestCooperativeRetirement();
        if (status != BackendRetirement::useShutdown) {
            retiring_ = true;
            if (status == BackendRetirement::pending) return true;
            state_.status = Status::error;
            recordDiagnostic(MEDIA_ORIGIN(retirement));
            try { state_.error = L"The previous playback engine is still closing."; } catch (...) {}
            return false;
        }
    }
    retiring_ = false;
    return releaseActive();
}
bool PlaybackController::releaseActive() noexcept {
    if (!active_) { cleanupPending_ = false; return true; }
    // A bounded shutdown may return while a decoder/graph worker is still alive.
    // Retain it and refuse replacement until its post-shutdown state is stopped.
    // Keep it reachable while shutdown services synchronous IPC.
    try {
        active_->shutdown();
        const auto after = active_->poll();
        if (after.status != Status::stopped) {
            cleanupPending_ = true;
            state_.status = Status::error;
            state_.error = after.error.empty() ? L"The previous playback engine has not finished cleanup." : after.error;
            return false;
        }
    } catch (...) {
        cleanupPending_ = true; state_.status = Status::error;
        recordDiagnostic(MEDIA_ORIGIN(retirement));
            try { state_.error = L"The previous playback engine could not finish cleanup."; } catch (...) {}
        return false;
    }
    active_.reset(); cleanupPending_ = false;
    return true;
}
void PlaybackController::recordDiagnostic(diagnostic::Origin origin) noexcept {
    const auto id=diagnostic::History::engineId(active_ ? std::wstring_view(active_->id()) : std::wstring_view(choice_));
    diagnostics_->push(origin,generation_,id);
}
void PlaybackController::fail(const std::wstring& error, diagnostic::Origin origin) noexcept {
    recordDiagnostic(origin);
    restore_.reset();
    if (!retireForTransition()) return;
    state_.status = Status::error;
    state_.position = state_.duration = 0;
    try { state_.error = error.empty() ? L"Playback could not start." : error; } catch (...) {}
}
bool PlaybackController::begin(const std::wstring& path, HWND video, HWND controller,
    const std::wstring& choice, const Snapshot& desired, bool restorePosition,
    bool restorePaused, std::wstring& error) {
    error.clear();
    if (changing_) { error = L"The playback engine is changing. Try again after it finishes."; return false; }
    if (deferredClose_) { error = L"Playback is closing."; return false; }
    const auto selected = normalizedChoice(choice);
    if (!validChoice(selected)) { error = L"Choose VLC, MPC-HC or the experimental DirectShow engine."; return false; }
    if (path.empty() || path.find(L'\0') != std::wstring::npos || !IsWindow(video) || !IsWindow(controller)) {
        error = L"Choose a media source and keep the playback window open."; return false;
    }
    ChangingGuard guard(changing_);
    if (!retireForTransition()) {
        // A quarantined graph may still expose its pre-seek clock. Keep the
        // desired handoff position for a retry after the old worker exits.
        if (restorePosition) state_.position = desired.position;
        error = state_.error;
        return false;
    }
    if (deferredClose_) { error = L"Playback is closing."; return false; }
    ++generation_;
    restore_.reset();
    pendingSeek_.reset();
    lastPausedIntent_ = restorePaused;
    path_ = path; choice_ = selected; video_ = video; controller_ = controller;
    state_ = {};
    state_.path = path;
    state_.volume = std::clamp(desired.volume, 0, 100);
    state_.muted = desired.muted;
    state_.rate = std::isfinite(desired.rate) && desired.rate >= 0.25 && desired.rate <= 4 ? desired.rate : 1;
    try {
        state_.title = std::filesystem::path(path).filename().wstring();
        state_.status = Status::opening;
        Restore restore;
        restore.desired = state_;
        restore.desired.position = restorePosition && std::isfinite(desired.position) ? std::max(0.0, desired.position) : 0;
        restore.desired.duration = restorePosition ? desired.duration : 0;
        restore.generation = generation_;
        restore.seek = restorePosition;
        restore.paused = restorePaused;
        restore_ = std::move(restore);
        state_.position = restore_->desired.position;
        state_.duration = restore_->desired.duration;
        // Latest target/command intents stay here while the old worker closes.
        return retiring_ || openSelected(error);
    } catch (...) {
        error = L"The playback engine could not be initialized."; fail(error,MEDIA_ORIGIN(initialization)); return false;
    }
}
bool PlaybackController::openSelected(std::wstring& error) {
    try {
        if (prepareVideo_) prepareVideo_(video_);
        if (choice_ == L"vlc") {
#ifdef MEDIA_ENABLE_ISOLATED_VLC
            active_ = isolatedVlcWorker_.empty() ? makeVlc(root_ / L"runtimes" / L"vlc-x64")
                : makeIsolatedVlc(root_ / L"runtimes" / L"vlc-x64",isolatedVlcWorker_);
#else
            if(!isolatedVlcWorker_.empty()) {error=L"This build does not contain the isolated VLC worker route.";fail(error,MEDIA_ORIGIN(runtimeMissing));return false;}
            active_ = makeVlc(root_ / L"runtimes" / L"vlc-x64");
#endif
        }
        else if (choice_ == L"mpc") {
            if (mpcRuntime_.empty()) active_ = makeMpc(root_ / L"runtimes" / L"mpc-hc-x64", root_ / L"userdata" / L"mpc");
            else active_ = makeMpc(mpcRuntime_, mpcRuntime_);
        }
        else active_ = makeDirectShow(root_ / L"runtimes" / L"mpc-hc-x64");
        active_->setDiagnosticSink({diagnostics_,generation_,diagnostic::History::engineId(active_->id())});
        // Seed audio controls before opening to avoid inheriting an unrelated player's state.
        active_->volume(state_.volume);
        active_->mute(state_.muted);
        active_->rate(state_.rate);
        if (!active_->open(path_, video_, controller_, error)) {
            const auto origin=active_->openingDiagnostic();
            fail(error,origin ? origin : MEDIA_ORIGIN(sourceRejected));
            return false;
        }
        return true; // Acceptance only; poll reports decode/output failure.
    } catch (const std::exception&) {
        debugCaughtBackendException("Opening playback: ");
        error = L"The playback engine could not be initialized."; fail(error,MEDIA_ORIGIN(initialization)); return false;
    } catch (...) {
        error = L"An unexpected playback initialization error occurred."; fail(error,MEDIA_ORIGIN(initialization)); return false;
    }
}
bool PlaybackController::open(const std::wstring& path, HWND video, HWND controller,
    const std::wstring& choice, std::wstring& error) {
    if (changing_) { error = L"The playback engine is changing."; return false; }
    Snapshot desired = restore_ ? restore_->desired : poll();
    return begin(path, video, controller, choice, desired, false, false, error);
}
void PlaybackController::observeRestorePosition() {
    if (!restore_ || !restore_->positionIssuedAt) return;
    const auto age = GetTickCount64() - *restore_->positionIssuedAt;
    const auto target = restore_->desired.position;
    const bool fresh = state_.position != restore_->positionBeforeSeek || state_.position == target;
    const auto advance = state_.status == Status::playing ? age * .001 * state_.rate : 0.;
    const bool settled = fresh &&
        state_.status == (restore_->paused ? Status::paused : Status::playing) &&
        state_.position >= target - PendingSeekAck::toleranceSeconds &&
        state_.position <= target + advance + PendingSeekAck::toleranceSeconds;
    if (settled || state_.status == Status::ended || state_.status == Status::stopped ||
        age >= PendingSeekAck::acknowledgementBudgetMs)
        restore_.reset();
}
Snapshot PlaybackController::poll(SeekAcknowledgementObservation* seekObservation) {
    auto observed = pollBackend();
    auto result = SeekAcknowledgementObservation::idle;
    if (!changing_ && !retiring_ && !cleanupPending_ && (!restore_ || restore_->positionIssuedAt))
        result = pendingSeek_.observe(observed.position,seekContext(GetTickCount64()));
    if (seekObservation) *seekObservation = result;
    return observed;
}
Snapshot PlaybackController::pollBackend() {
    if (changing_) return state_;
    if (deferredClose_) {
        close(true);
        return state_;
    }
    if (!active_) return state_;
    if (retiring_) {
        ChangingGuard guard(changing_);
        if (!retireForTransition()) restore_.reset();
        else if (!retiring_ && restore_ && !deferredClose_) {
            std::wstring error;
            openSelected(error);
        }
        return state_;
    }
    if (cleanupPending_) { ChangingGuard guard(changing_); releaseActive(); return state_; }
    const auto observedGeneration = generation_;
    try {
        Snapshot observed = active_->poll();
        if (observedGeneration != generation_) return state_;
        if (observed.path.empty()) observed.path = path_;
        if (observed.title.empty()) observed.title = state_.title;
        if (observed.status!=Status::error && observed.origin && observed.origin!=state_.origin)
            recordDiagnostic(observed.origin);
        state_ = std::move(observed);
        if (state_.status == Status::error) {
            const auto error = state_.error;
            ChangingGuard guard(changing_); fail(error,state_.origin ? state_.origin : MEDIA_ORIGIN(backendError)); return state_;
        }
        if (restore_ && restore_->generation == generation_) {
            if (restore_->positionIssuedAt) {
                observeRestorePosition();
                return state_;
            }
            // Short media can end before the first playing observation. Leave
            // the backend available for replay and stop waiting for startup.
            if (state_.status == Status::ended) {
                restore_.reset();
                return state_;
            }
            if (state_.status == Status::playing || state_.status == Status::paused) {
                // Some transports apply Pause asynchronously. Seek only after
                // a paused handoff observes the graph stop advancing.
                if (restore_->seek && (restore_->paused || restore_->pauseRequestedAt) &&
                    state_.status == Status::playing) {
                    const auto now = GetTickCount64();
                    if (!restore_->pauseRequestedAt) {
                        restore_->pauseRequestedAt = now;
                        active_->pause();
                        return state_;
                    }
                    // A newer Play must follow an already-dispatched Pause.
                    if (now - restore_->pauseRequestedAt < 5000) return state_;
                    if (restore_->paused) {
                        ChangingGuard guard(changing_);
                        fail(L"The playback engine did not pause for the saved position.",MEDIA_ORIGIN(transportRejected));
                        return state_;
                    }
                }
                const Restore restore = *restore_;
                if (restore.seek) {
                    // Preserve the requested handoff position until the new
                    // backend reports it, including asynchronous playing seeks.
                    restore_->positionIssuedAt = GetTickCount64();
                    restore_->positionBeforeSeek = state_.position;
                } else restore_.reset();
                active_->volume(restore.desired.volume);
                active_->mute(restore.desired.muted);
                active_->rate(restore.desired.rate);
                if (restore.seek) active_->seek(restore.desired.position);
                // Applying a speed can start a newly opened graph. Reassert the saved pause after seeking.
                if (restore.paused) active_->pause();
                if (!restore.paused && (state_.status == Status::paused || restore.pauseRequestedAt)) active_->play();
                auto observed=active_->poll();
                if (observedGeneration != generation_) return state_;
                if (observed.title.empty()) observed.title=state_.title;
                if (observed.status!=Status::error && observed.origin && observed.origin!=state_.origin)
                    recordDiagnostic(observed.origin);
                state_=std::move(observed);
                if (state_.path.empty()) state_.path = path_;
                if (state_.status == Status::error) {
                    const auto error = state_.error;
                    ChangingGuard guard(changing_); fail(error,state_.origin ? state_.origin : MEDIA_ORIGIN(backendError));
                } else if (restore.seek && !restore.paused) {
                    observeRestorePosition();
                }
            } else {
                // Keep the new model seeded while startup's native getters are not ready.
                state_.volume = restore_->desired.volume;
                state_.muted = restore_->desired.muted;
                state_.rate = restore_->desired.rate;
                if (restore_->seek) state_.position = restore_->desired.position;
            }
        }
        return state_;
    } catch (...) {
        ChangingGuard guard(changing_); fail(L"The playback engine reported an unexpected error.",MEDIA_ORIGIN(backendError));
        return state_;
    }
}
bool PlaybackController::switchBackend(const std::wstring& choice, std::wstring& error) {
    error.clear();
    if (changing_) { error = L"The playback engine is changing."; return false; }
    const auto target = normalizedChoice(choice);
    if (!validChoice(target)) { error = L"Choose VLC, MPC-HC or the experimental DirectShow engine."; return false; }
    if (target == choice_ && active_) return true;
    if (path_.empty()) { choice_ = target; return true; }
    const auto previousPath = path_;
    Snapshot desired = restore_ ? restore_->desired : poll();
    const bool paused = restore_ ? restore_->paused : (desired.status == Status::paused ||
        (desired.status == Status::error && lastPausedIntent_));
    if (!restore_) {
        if (const auto pending = pendingSeek_.intent(seekContext(GetTickCount64()))) desired.position = *pending;
    }
    if (!restore_ && (desired.status == Status::stopped || desired.status == Status::ended)) {
        // Selecting an engine is not a Play command. Release the stopped/ended
        // graph and defer the new decoder/process until the user explicitly plays.
        ChangingGuard guard(changing_);
        if (!retireForTransition()) { error = state_.error; return false; }
        ++generation_;
        choice_ = target;
        state_ = std::move(desired);
        if (state_.status == Status::stopped) state_.position = 0;
        return true;
    }
    return begin(previousPath, video_, controller_, target, desired, true, paused, error);
}
bool PlaybackController::copyData(HWND sender, const COPYDATASTRUCT& data) {
    // Never poll or send native commands from synchronous WM_COPYDATA callbacks.
    return active_ && active_->copyData(sender, data);
}
bool PlaybackController::play() {
    if (changing_ || cleanupPending_) return false;
    if (restore_) {
        if (restore_->pauseRequestedAt || restore_->positionIssuedAt) {
            if (!active_->submitPaused(false)) {
                recordDiagnostic(MEDIA_ORIGIN(transportRejected).warning(diagnostic::Cause::transportRejected));
                return false;
            }
            restore_->pauseRequestedAt=0;
        }
        restore_->paused = false;
    } else if (active_ && !retiring_) {
        if (!active_->submitPaused(false)) {
                recordDiagnostic(MEDIA_ORIGIN(transportRejected).warning(diagnostic::Cause::transportRejected));
                return false;
            }
    } else {
        if (path_.empty()) return false;
        const Snapshot desired = state_;
        const auto path = path_, choice = choice_;
        std::wstring error;
        return begin(path, video_, controller_, choice, desired, false, false, error);
    }
    lastPausedIntent_ = false;
    return true;
}
bool PlaybackController::pause() {
    if (changing_ || cleanupPending_) return false;
    if (restore_) {
        if (restore_->positionIssuedAt && !active_->submitPaused(true)) {
            recordDiagnostic(MEDIA_ORIGIN(transportRejected).warning(diagnostic::Cause::transportRejected));
            return false;
        }
        restore_->paused = true;
    } else if (!active_ || retiring_) {
        return false;
    } else if (!active_->submitPaused(true)) {
        recordDiagnostic(MEDIA_ORIGIN(transportRejected).warning(diagnostic::Cause::transportRejected));
        return false;
    }
    lastPausedIntent_ = true;
    return true;
}
void PlaybackController::stop() {
    if (changing_) return;
    ++generation_;
    pendingSeek_.reset();
    const bool opening = restore_.has_value();
    restore_.reset(); lastPausedIntent_ = false;
    if (opening || cleanupPending_ || retiring_) { ChangingGuard guard(changing_); if (!retireForTransition()) return; }
    else if (active_) active_->stop();
    state_.status = Status::stopped; state_.position = 0; state_.error.clear();
}
SeekAcknowledgementContext PlaybackController::seekContext(ULONGLONG now, bool closing) const noexcept {
    return {generation_, now, active_ != nullptr, state_.status == Status::error,
            state_.status == Status::stopped || state_.status == Status::ended, closing, std::nullopt,
            state_.status == Status::playing ? state_.rate : 0., state_.position};
}
void PlaybackController::seek(double seconds) {
    if (changing_ || !std::isfinite(seconds)) return;
    const std::optional<double> duration = std::isfinite(state_.duration) && state_.duration > 0
        ? std::optional<double>{state_.duration} : std::nullopt;
    const auto target = pendingSeek_.request(seconds, duration, seekContext(GetTickCount64()));
    if (!target) pendingSeek_.reset();
    seconds = target.value_or(std::max(0.0, seconds));
    if (restore_) {
        restore_->desired.position = seconds;
        restore_->seek = true;
        restore_->positionIssuedAt.reset();
        restore_->pauseRequestedAt = 0;
    }
    else if (active_ && !retiring_) active_->seek(seconds);
}
void PlaybackController::volume(int value) {
    if (changing_) return;
    state_.volume = std::clamp(value, 0, 100);
    if (restore_) restore_->desired.volume = state_.volume;
    if (active_ && !retiring_) active_->volume(state_.volume);
}
void PlaybackController::mute(bool value) {
    if (changing_) return;
    state_.muted = value;
    if (restore_) restore_->desired.muted = value;
    if (active_ && !retiring_) active_->mute(value);
}
void PlaybackController::rate(double value) {
    if (changing_ || !std::isfinite(value) || value < 0.25 || value > 4) return;
    const auto before = seekContext(GetTickCount64());
    state_.rate = value;
    pendingSeek_.rateChanged(before,seekContext(before.nowMs).advancingRate);
    if (restore_) restore_->desired.rate = value;
    if (active_ && !retiring_ && (!restore_ || restore_->positionIssuedAt)) active_->rate(value);
}
timing::Outcome PlaybackController::setTimingDelay(timing::Request const& request) {
    const timing::Context context{
        changing_ || cleanupPending_ || retiring_, active_ != nullptr,
        active_ && active_->capabilities().timingDelays,
        state_.status == Status::playing || state_.status == Status::paused,
        restoring(), generation_};
    try {
        return timing::dispatch(request, context, [this](auto target, auto microseconds) {
            // In particular, synchronous IPC replies cannot reenter restoration
            // or replace the backend while its timing setter is executing.
            ChangingGuard guard(changing_);
            return active_->setTimingDelay(target, microseconds);
        });
    } catch (...) {
        // A rejected optional timing change must not tear down normal playback.
        debugCaughtBackendException("Playback timing: ");
        return timing::Outcome::failed;
    }
}
void PlaybackController::close(bool cooperative) noexcept {
    // A synchronous backend shutdown may service sent window messages.
    // Let its caller unwind before a nested close can release the backend.
    if (changing_) {
        deferredClose_ = true;
        return;
    }
    deferredClose_ = false;
    ChangingGuard guard(changing_);
    ++generation_;
    restore_.reset();
    pendingSeek_.reset();
    if (cooperative) {
        if (!retireForTransition()) return;
    } else {
        retiring_ = false;
        if (!releaseActive()) return;
    }
    deferredClose_ = false;
    path_.clear(); video_ = controller_ = nullptr; lastPausedIntent_ = false;
    state_ = {};
}
void PlaybackController::requestShutdown() noexcept { close(true); }
void PlaybackController::shutdown() noexcept { close(false); }
}

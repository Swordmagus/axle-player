#include "playback_controller.h"
#include "backend_debug.h"
#include "ffi_guard.h"
#if AXLE_ENABLE_VLC && defined(MEDIA_ENABLE_ISOLATED_VLC)
#include "isolated_vlc_backend.h"
#endif
#include "directshow_backend.h"
#include "disc_input.h"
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
bool validChoice(const std::wstring& choice) {
    return choice == L"directshow"
#if AXLE_ENABLE_VLC
        || choice == L"vlc"
#endif
#if AXLE_ENABLE_MPV
        || choice == L"mpv"
#endif
#if AXLE_ENABLE_MPC_COMPAT
        || choice == L"mpc"
#endif
        ;
}
std::uint32_t diagnosticEngineId(std::wstring_view name) noexcept {
    if (name == L"mpv") return static_cast<std::uint32_t>(BackendKind::mpv);
    return diagnostic::History::engineId(name);
}
StartupFailure classifyStartup(std::wstring_view engine, diagnostic::Origin origin) noexcept {
    using diagnostic::Cause;
    using diagnostic::Code;
    using diagnostic::File;
    if (origin.cause == Cause::sourceRejected || origin.cause == Cause::sourceUnavailable)
        return StartupFailure::source;
    if (origin.cause == Cause::decoderOrOutput) return StartupFailure::decoder;
    // The controlled external player has no automatic alternative. Only
    // failures of a local host or component qualify, never media error text.
    if (engine == L"mpc" || origin.severity == diagnostic::Severity::warning)
        return StartupFailure::other;
    const bool packageCode = origin.domain == Code::none || (origin.domain == Code::win32 &&
        (origin.code == ERROR_FILE_NOT_FOUND || origin.code == ERROR_PATH_NOT_FOUND ||
         origin.code == ERROR_BAD_FORMAT || origin.code == ERROR_MOD_NOT_FOUND ||
         origin.code == ERROR_PROC_NOT_FOUND || origin.code == ERROR_BAD_EXE_FORMAT ||
         origin.code == ERROR_EXE_MACHINE_TYPE_MISMATCH));
    if (origin.cause == Cause::runtimeMissing && packageCode) return StartupFailure::host;
    if (engine == L"mpv" && origin.cause == Cause::initialization) return StartupFailure::host;
    if (engine == L"directshow" && origin.file == File::directshow &&
        origin.cause == Cause::workerLaunch) return StartupFailure::host;
    if (engine == L"vlc" && origin.file == File::isolatedVlc &&
        (origin.cause == Cause::workerTimeout || origin.cause == Cause::initialization ||
         (origin.cause == Cause::workerLaunch && origin.domain == Code::win32 && packageCode)))
        return StartupFailure::host;
    return StartupFailure::other;
}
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

void PlaybackController::setStateChangedCallback(StateChangedCallback callback) {
    if (!stateSignal_) return;
    std::lock_guard lock(stateSignal_->callbackMutex);
    stateSignal_->callback = std::move(callback);
}

HANDLE PlaybackController::stateChangedEvent() const noexcept {
    return stateSignal_ ? stateSignal_->event.get() : nullptr;
}

std::uint64_t PlaybackController::dirtySequence() const noexcept {
    return stateSignal_ ? stateSignal_->sequence.load(std::memory_order_acquire) : 0;
}

void PlaybackController::notifyDirty() noexcept {
    if (stateSignal_) stateSignal_->notify();
}

bool PlaybackController::setMpcRuntime(std::filesystem::path directory) {
#if AXLE_ENABLE_MPC_COMPAT
    std::error_code error;
    if (!directory.is_absolute() || !std::filesystem::is_regular_file(directory / L"mpc-hc64.exe", error))
        return false;
    if (std::filesystem::equivalent(directory, root_ / L"runtimes" / L"mpc-hc-x64", error) || error)
        return false;
    mpcRuntime_ = std::move(directory);
    return true;
#else
    (void)directory;
    return false;
#endif
}
bool PlaybackController::retireForTransition() noexcept {
#if AXLE_ENABLE_VLC && defined(MEDIA_ENABLE_ISOLATED_VLC)
    if (active_ && !isolatedVlcWorker_.empty()) {
        const auto status = retireIsolatedVlc(*active_);
        retiring_ = status != WorkerRetirement::useShutdown;
        if (status == WorkerRetirement::overdue) {
            state_.status = Status::error;
            recordDiagnostic(MEDIA_ORIGIN(retirement));
            ffi::guardVoid("PlaybackController::retireForTransition.vlc", [&] {
                state_.error = L"The previous VLC worker is still closing.";
            });
            notifyDirty();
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
            ffi::guardVoid("PlaybackController::retireForTransition.backend", [&] {
                state_.error = L"The previous playback engine is still closing.";
                if (const auto operation = active_->lastCompletedOperation(); !operation.empty())
                    state_.error += L" Last completed operation was " + operation + L".";
            });
            notifyDirty();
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
    const bool cleaned = ffi::guard("PlaybackController::releaseActive", [&]() -> bool {
        active_->shutdown();
        const auto after = active_->poll();
        if (after.status != Status::stopped) {
            cleanupPending_ = true;
            state_.status = Status::error;
            state_.error = after.error.empty() ? L"The previous playback engine has not finished cleanup." : after.error;
            notifyDirty();
            return false;
        }
        return true;
    }, [&](ffi::GuardResult) -> bool {
        cleanupPending_ = true;
        state_.status = Status::error;
        recordDiagnostic(MEDIA_ORIGIN(retirement));
        ffi::guardVoid("PlaybackController::releaseActive.msg", [&] {
            state_.error = L"The previous playback engine could not finish cleanup.";
        });
        notifyDirty();
        return false;
    });
    if (!cleaned) return false;
    active_.reset();
    cleanupPending_ = false;
    notifyDirty();
    return true;
}
void PlaybackController::recordDiagnostic(diagnostic::Origin origin) noexcept {
    const auto id = diagnosticEngineId(active_ ? std::wstring_view(active_->id()) : std::wstring_view(choice_));
    diagnostics_->push(origin, generation_, id);
}
void PlaybackController::fail(const std::wstring& error, diagnostic::Origin origin) noexcept {
    recordDiagnostic(origin);
    startupFailure_ = startupPending_ ? classifyStartup(choice_, origin) : StartupFailure::none;
    startupPending_ = false;
    state_.origin = origin;
    restore_.reset();
    if (!retireForTransition()) { startupFailure_ = StartupFailure::other; return; }
    state_.status = Status::error;
    state_.position = state_.duration = 0;
    ffi::guardVoid("PlaybackController::fail", [&] {
        state_.error = error.empty() ? L"Playback could not start." : error;
    });
    notifyDirty();
}
bool PlaybackController::begin(const std::wstring& path, HWND video, HWND controller,
    const std::wstring& choice, const Snapshot& desired, bool restorePosition,
    bool restorePaused, std::wstring& error, bool vlcScaler) {
    error.clear();
    startupFailure_ = StartupFailure::none;
    if (changing_) { error = L"The playback engine is changing. Try again after it finishes."; return false; }
    if (deferredClose_) { error = L"Playback is closing."; return false; }
    const auto selected = normalizedChoice(choice);
    if (!validChoice(selected)) {
        error = L"The selected playback engine is not available in this build.";
        return false;
    }
    if (path.empty() || path.find(L'\0') != std::wstring::npos || !IsWindow(video) || !IsWindow(controller)) {
        error = L"Choose a media source and keep the playback window open."; return false;
    }
    if (disc::requiresWorker(path) && (selected != L"vlc" || isolatedVlcWorker_.empty())) {
        error = L"This source requires the full player with the isolated VLC worker.";
        return false;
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
    startupPending_ = true;
    restore_.reset();
    pendingSeek_.reset();
    lastPausedIntent_ = restorePaused;
    openWithVlcScaler_ = vlcScaler;
    path_ = path; choice_ = selected; video_ = video; controller_ = controller;
    state_ = {};
    state_.path = path;
    state_.volume = std::clamp(desired.volume, 0, 100);
    state_.muted = desired.muted;
    state_.rate = validPlaybackRate(desired.rate) ? desired.rate : 1;
    return ffi::guard("PlaybackController::begin", [&]() -> bool {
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
        notifyDirty();
        // Latest target/command intents stay here while the old worker closes.
        return retiring_ || openSelected(error);
    }, [&](ffi::GuardResult) -> bool {
        error = L"The playback engine could not be initialized.";
        fail(error, MEDIA_ORIGIN(initialization));
        return false;
    });
}
bool PlaybackController::openSelected(std::wstring& error) {
    return ffi::guard("PlaybackController::openSelected", [&]() -> bool {
        if (prepareVideo_) prepareVideo_(video_);
        if (choice_ == L"vlc") {
#if AXLE_ENABLE_VLC
#ifdef MEDIA_ENABLE_ISOLATED_VLC
            active_ = isolatedVlcWorker_.empty() ? makeVlc(root_ / L"runtimes" / L"vlc-x64")
                : makeIsolatedVlc(root_ / L"runtimes" / L"vlc-x64", isolatedVlcWorker_);
#else
            if (!isolatedVlcWorker_.empty()) {
                error = L"This build does not contain the isolated VLC worker route.";
                fail(error, MEDIA_ORIGIN(runtimeMissing));
                return false;
            }
            active_ = makeVlc(root_ / L"runtimes" / L"vlc-x64");
#endif
#else
            error = L"This component-only build does not include the VLC engine.";
            fail(error, MEDIA_ORIGIN(runtimeMissing));
            return false;
#endif
        } else if (choice_ == L"mpv") {
#if AXLE_ENABLE_MPV
            const auto factory = registeredMpvFactory();
            if (!factory) {
                error = L"The libmpv engine adapter is not linked in this build.";
                fail(error, MEDIA_ORIGIN(runtimeMissing));
                return false;
            }
            active_ = factory(root_ / L"runtimes" / L"mpv-x64");
#else
            error = L"This component-only build does not include the libmpv engine.";
            fail(error, MEDIA_ORIGIN(runtimeMissing));
            return false;
#endif
        } else if (choice_ == L"mpc") {
#if AXLE_ENABLE_MPC_COMPAT
            if (mpcRuntime_.empty()) active_ = makeMpc(root_ / L"runtimes" / L"mpc-hc-x64", root_ / L"userdata" / L"mpc");
            else active_ = makeMpc(mpcRuntime_, mpcRuntime_);
#else
            error = L"This build does not include the external MPC-HC compatibility engine.";
            fail(error, MEDIA_ORIGIN(runtimeMissing));
            return false;
#endif
        } else {
            active_ = makeDirectShow(root_ / L"runtimes" / L"mpc-hc-x64");
        }
        active_->setDiagnosticSink({diagnostics_, generation_, diagnosticEngineId(active_->id())});
        std::weak_ptr<StateSignal> weakSignal = stateSignal_;
        active_->setStateChangedCallback([weakSignal = std::move(weakSignal)]() noexcept {
            if (auto signal = weakSignal.lock()) signal->notify();
        });
        if (openWithVlcScaler_ && !active_->prepareRtx(true)) {
            error = L"The renderer could not prepare Super Resolution.";
            fail(error, MEDIA_ORIGIN(initialization));
            return false;
        }
        // Seed audio controls before opening to avoid inheriting an unrelated player's state.
        if (!active_->submitVolume(state_.volume) || !active_->submitMute(state_.muted) ||
            !active_->submitRate(state_.rate)) {
            error = L"The playback engine could not accept its initial audio settings.";
            fail(error, MEDIA_ORIGIN(transportRejected));
            return false;
        }
        if (!active_->open(path_, video_, controller_, error)) {
            const auto origin = active_->openingDiagnostic();
            fail(error, origin ? origin : MEDIA_ORIGIN(sourceRejected));
            return false;
        }
        notifyDirty();
        return true; // Acceptance only; poll reports decode/output failure.
    }, [&](ffi::GuardResult status) -> bool {
        debugCaughtBackendException("Opening playback: ");
        error = status.code == ffi::ExceptionCode::badAlloc
            ? L"Not enough memory to initialize the playback engine."
            : L"The playback engine could not be initialized.";
        fail(error, MEDIA_ORIGIN(initialization));
        return false;
    });
}
bool PlaybackController::open(const std::wstring& path, HWND video, HWND controller,
    const std::wstring& choice, std::wstring& error) {
    startupFailure_ = StartupFailure::none;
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
        result = pendingSeek_.observe(observed.position, seekContext(GetTickCount64()));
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
        if (!retireForTransition()) {
            restore_.reset();
            startupPending_ = false;
            startupFailure_ = StartupFailure::other;
        }
        else if (!retiring_ && restore_ && !deferredClose_) {
            std::wstring error;
            openSelected(error);
        }
        return state_;
    }
    if (cleanupPending_) { ChangingGuard guard(changing_); releaseActive(); return state_; }
    const auto observedGeneration = generation_;
    const auto previousStatus = state_.status;
    return ffi::guard("PlaybackController::pollBackend", [&]() -> Snapshot {
        Snapshot observed = active_->poll();
        if (observedGeneration != generation_) return state_;
        if (observed.path.empty()) observed.path = path_;
        if (observed.title.empty()) observed.title = state_.title;
        if (observed.status != Status::error && observed.origin && observed.origin != state_.origin)
            recordDiagnostic(observed.origin);
        state_ = std::move(observed);
        if (state_.status != previousStatus) notifyDirty();
        if (state_.status == Status::error) {
            const auto error = state_.error;
            ChangingGuard guard(changing_);
            fail(error, state_.origin ? state_.origin : MEDIA_ORIGIN(backendError));
            return state_;
        }
        if (state_.status != Status::opening) startupPending_ = false;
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
                        if (!active_->submitPaused(true)) {
                            ChangingGuard guard(changing_);
                            fail(L"The playback engine could not accept the saved pause.", MEDIA_ORIGIN(transportRejected));
                            return state_;
                        }
                        restore_->pauseRequestedAt = now;
                        return state_;
                    }
                    // A newer Play must follow an already-dispatched Pause.
                    if (now - restore_->pauseRequestedAt < 5000) return state_;
                    if (restore_->paused) {
                        ChangingGuard guard(changing_);
                        fail(L"The playback engine did not pause for the saved position.", MEDIA_ORIGIN(transportRejected));
                        return state_;
                    }
                }
                const Restore restore = *restore_;
                auto controlsAccepted = bool(checked(active_->submitVolume(restore.desired.volume)));
                controlsAccepted &= bool(checked(active_->submitMute(restore.desired.muted)));
                controlsAccepted &= bool(checked(active_->submitRate(restore.desired.rate)));
                if (restore.vlcAudio)
                    controlsAccepted &= bool(checked(active_->submitAudioTrack(*restore.vlcAudio)));
                if (restore.vlcSubtitle)
                    controlsAccepted &= bool(checked(active_->submitSubtitleTrack(*restore.vlcSubtitle)));
                const bool issued = restore.seek && checked(active_->submitSeek(restore.desired.position));
                if (issued) {
                    // A deferred intent becomes an acknowledgement only on
                    // admission to the new backend in the same generation.
                    restore_->positionIssuedAt = GetTickCount64();
                    restore_->positionBeforeSeek = state_.position;
                    (void)pendingSeek_.request(restore.desired.position, std::nullopt,
                                               seekContext(*restore_->positionIssuedAt));
                } else restore_.reset();
                // Applying a speed can start a newly opened graph. Reassert the saved pause after seeking.
                if (restore.paused || state_.status == Status::paused || restore.pauseRequestedAt)
                    controlsAccepted &= active_->submitPaused(restore.paused);
                auto observedAfter = active_->poll();
                if (observedGeneration != generation_) return state_;
                if (observedAfter.title.empty()) observedAfter.title = state_.title;
                if (observedAfter.status != Status::error && observedAfter.error.empty()) {
                    if (!state_.error.empty() && state_.origin.severity == diagnostic::Severity::warning) {
                        observedAfter.error = state_.error;
                        observedAfter.origin = state_.origin;
                    } else if ((restore.seek && !issued) || !controlsAccepted) {
                        observedAfter.error = L"The playback engine declined a saved control. Please try again.";
                        observedAfter.origin = MEDIA_ORIGIN(transportRejected).warning(diagnostic::Cause::transportRejected);
                    }
                }
                if (observedAfter.status != Status::error && observedAfter.origin && observedAfter.origin != state_.origin)
                    recordDiagnostic(observedAfter.origin);
                state_ = std::move(observedAfter);
                if (state_.path.empty()) state_.path = path_;
                if (state_.status == Status::error) {
                    const auto error = state_.error;
                    ChangingGuard guard(changing_);
                    fail(error, state_.origin ? state_.origin : MEDIA_ORIGIN(backendError));
                } else if (issued && !restore.paused) {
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
    }, [&](ffi::GuardResult) -> Snapshot {
        ChangingGuard guard(changing_);
        fail(L"The playback engine reported an unexpected error.", MEDIA_ORIGIN(backendError));
        return state_;
    });
}
bool PlaybackController::switchVlcScaler(bool enable, std::wstring& error) {
#if AXLE_ENABLE_VLC
    // VLC 3 reads d3d11-upscale-mode when constructing the output. Reuse
    // the serialized handoff so no two workers can present at the same time.
    if (changing_ || retiring_ || restore_ || !active_ || choice_ != L"vlc" ||
        isolatedVlcWorker_.empty() || path_.empty() || disc::requiresWorker(path_)) return false;
    auto desired = poll();
    if (!active_ || retiring_ || !(active_->rtxStatus() & 1u) ||
        (desired.status != Status::playing && desired.status != Status::paused)) return false;
    if (const auto target = pendingSeek_.intent(seekContext(GetTickCount64()))) desired.position = *target;
    const auto source = path_;
    const auto selected = [](const std::vector<Track>& tracks) -> std::optional<int> {
        for (const auto& track : tracks) if (track.selected) return track.id;
        return std::nullopt;
    };
    const auto audio = selected(active_->audioTracks());
    const auto subtitle = selected(active_->subtitleTracks());
    if (!begin(source, video_, controller_, L"vlc", desired, true,
               desired.status == Status::paused, error, enable)) return false;
    if (restore_ && restore_->generation == generation_) {
        restore_->vlcAudio = audio;
        restore_->vlcSubtitle = subtitle;
    }
    return true;
#else
    (void)enable;
    error = L"VLC is not included in this build.";
    return false;
#endif
}
bool PlaybackController::switchBackend(const std::wstring& choice, std::wstring& error) {
    error.clear();
    startupFailure_ = StartupFailure::none;
    if (changing_) { error = L"The playback engine is changing."; return false; }
    const auto target = normalizedChoice(choice);
    if (!validChoice(target)) {
        error = L"The selected playback engine is not available in this build.";
        return false;
    }
    if (target == choice_ && active_) return true;
    if (disc::requiresWorker(path_) && (target != L"vlc" || disc::isPreview(path_))) {
        error = L"This source cannot be transferred to another playback engine.";
        return false;
    }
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
        notifyDirty();
        return true;
    }
    return begin(previousPath, video_, controller_, target, desired, true, paused, error);
}
bool PlaybackController::copyData(HWND sender, const COPYDATASTRUCT& data) {
    // Never poll or send native commands from synchronous WM_COPYDATA callbacks.
    return active_ && active_->copyData(sender, data);
}
CommandAdmission PlaybackController::play() {
    if (changing_ || cleanupPending_ || deferredClose_) return {};
    // A stale Play / queue replay may not restart a stopped or failed preview.
    if (disc::isPreview(path_) && !restore_ && (retiring_ || !active_ ||
        (state_.status != Status::playing && state_.status != Status::paused))) return {};
    CommandAdmission result{Admission::deferred, generation_};
    if (restore_) {
        if (restore_->pauseRequestedAt || restore_->positionIssuedAt) {
            if (!active_ || retiring_) return {};
            result = checked(active_->submitTransport(false));
            if (!result) return result;
            restore_->pauseRequestedAt = 0;
        }
        restore_->paused = false;
    } else if (active_ && !retiring_) {
        result = checked(active_->submitTransport(false));
        if (!result) return result;
    } else {
        if (path_.empty()) return {};
        const Snapshot desired = state_;
        const auto path = path_, choice = choice_;
        std::wstring error;
        if (!begin(path, video_, controller_, choice, desired, false, false, error)) return {};
        result.generation = generation_;
    }
    lastPausedIntent_ = false;
    notifyDirty();
    return result;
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
    notifyDirty();
    return true;
}
CommandAdmission PlaybackController::checked(CommandAdmission result) noexcept {
    result.generation = generation_;
    if (!result) recordDiagnostic(MEDIA_ORIGIN(transportRejected).warning(diagnostic::Cause::transportRejected));
    return result;
}
CommandAdmission PlaybackController::stop(bool releaseGraph) {
    if (changing_ || deferredClose_) return {};
    const bool opening = restore_.has_value();
    CommandAdmission submitted{Admission::applied};
    if (!opening && !cleanupPending_ && !retiring_ && active_) {
        submitted = checked(active_->submitStop());
        if (!submitted) return submitted;
    }
    ++generation_;
    startupPending_ = false;
    startupFailure_ = StartupFailure::none;
    pendingSeek_.reset();
    restore_.reset(); lastPausedIntent_ = false;
    // A deliberate Stop in the desktop player releases graph surfaces and
    // the child process. Keep path, window and settings so Play can reopen.
    // Pause never takes this path and retains its exact frame.
    if (releaseGraph || opening || cleanupPending_ || retiring_) {
        ChangingGuard guard(changing_);
        if (!retireForTransition()) return {};
        if (retiring_) submitted.status = Admission::deferred;
    }
    state_.status = Status::stopped; state_.position = 0; state_.error.clear();
    submitted.generation = generation_;
    notifyDirty();
    return submitted;
}
SeekAcknowledgementContext PlaybackController::seekContext(ULONGLONG now, bool closing) const noexcept {
    return {generation_, now, active_ != nullptr, state_.status == Status::error,
            state_.status == Status::stopped || state_.status == Status::ended, closing, std::nullopt,
            state_.status == Status::playing ? state_.rate : 0., state_.position};
}
CommandAdmission PlaybackController::seek(double seconds) {
    if (changing_ || cleanupPending_ || deferredClose_ || !std::isfinite(seconds)) return {};
    const std::optional<double> duration = std::isfinite(state_.duration) && state_.duration > 0
        ? std::optional<double>{state_.duration} : std::nullopt;
    seconds = std::max(0.0, seconds);
    if (duration) seconds = std::min(seconds, *duration);
    if (restore_) {
        pendingSeek_.reset();
        restore_->desired.position = seconds;
        restore_->seek = true;
        restore_->positionIssuedAt.reset();
        restore_->pauseRequestedAt = 0;
        notifyDirty();
        return {Admission::deferred, generation_};
    }
    if (!active_ || retiring_) return {};
    const auto result = checked(active_->submitSeek(seconds));
    if (result) {
        (void)pendingSeek_.request(seconds, duration, seekContext(GetTickCount64()));
        notifyDirty();
    }
    return result;
}
CommandAdmission PlaybackController::volume(int value) {
    if (changing_ || deferredClose_ || cleanupPending_ || (retiring_ && !restore_)) return {};
    value = std::clamp(value, 0, 100);
    const auto result = active_ && !retiring_ ? checked(active_->submitVolume(value))
        : CommandAdmission{restore_ ? Admission::deferred : Admission::applied, generation_};
    if (!result) return result;
    if (restore_) restore_->desired.volume = value;
    if (restore_ || !active_ || result.status == Admission::applied) state_.volume = value;
    notifyDirty();
    return result;
}
CommandAdmission PlaybackController::mute(bool value) {
    if (changing_ || deferredClose_ || cleanupPending_ || (retiring_ && !restore_)) return {};
    const auto result = active_ && !retiring_ ? checked(active_->submitMute(value))
        : CommandAdmission{restore_ ? Admission::deferred : Admission::applied, generation_};
    if (!result) return result;
    if (restore_) restore_->desired.muted = value;
    if (restore_ || !active_ || result.status == Admission::applied) state_.muted = value;
    notifyDirty();
    return result;
}
CommandAdmission PlaybackController::rate(double value) {
    if (changing_ || deferredClose_ || cleanupPending_ || (retiring_ && !restore_) ||
        !validPlaybackRate(value)) return {};
    const auto result = active_ && !retiring_ && (!restore_ || restore_->positionIssuedAt)
        ? checked(active_->submitRate(value))
        : CommandAdmission{restore_ ? Admission::deferred : Admission::applied, generation_};
    if (!result) return result;
    const auto before = seekContext(GetTickCount64());
    pendingSeek_.rateChanged(before, state_.status == Status::playing ? value : 0.);
    if (restore_) restore_->desired.rate = value;
    if (restore_ || !active_ || result.status == Admission::applied) state_.rate = value;
    notifyDirty();
    return result;
}
timing::Outcome PlaybackController::setTimingDelay(timing::Request const& request) {
    const timing::Context context{
        changing_ || cleanupPending_ || retiring_, active_ != nullptr,
        active_ && active_->capabilities().timingDelays,
        state_.status == Status::playing || state_.status == Status::paused,
        restoring(), generation_};
    return ffi::guard("PlaybackController::setTimingDelay", [&]() -> timing::Outcome {
        return timing::dispatch(request, context, [this](auto target, auto microseconds) {
            // In particular, synchronous IPC replies cannot reenter restoration
            // or replace the backend while its timing setter is executing.
            ChangingGuard guard(changing_);
            return active_->setTimingDelay(target, microseconds);
        });
    }, [&](ffi::GuardResult) -> timing::Outcome {
        // A rejected optional timing change must not tear down normal playback.
        debugCaughtBackendException("Playback timing: ");
        return timing::Outcome::failed;
    });
}
void PlaybackController::close(bool cooperative) noexcept {
    // A synchronous backend shutdown may service sent window messages.
    // Let its caller unwind before a nested close can release the backend.
    if (changing_) {
        deferredClose_ = true;
        return;
    }
    deferredClose_ = false;
    startupPending_ = false;
    startupFailure_ = StartupFailure::none;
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
    notifyDirty();
}
void PlaybackController::requestShutdown() noexcept { close(true); }
void PlaybackController::shutdown() noexcept { close(false); }
}

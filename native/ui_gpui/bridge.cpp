// GPUI owns the window, controls, keyboard and input. This adapter supplies the
// existing playback controller with its HWND message endpoint and GPU surface.
#include "bridge.h"
#include "ab_repeat.h"
#include "ab_restart.h"
#include "directshow_backend.h"
#include "directshow_bitmap_subtitles.h"
#include "disc_folder.h"
#include "ffi_guard.h"
#include "library.h"
#include "media_probe.h"
#if AXLE_ENABLE_MPV
#include "mpv_backend.h"
#endif
#include "playback_controller.h"
#include "playback_time.h"
#include "playlist_creation.h"
#include "presentation_policy.h"
#include "reference_transport_values.h"
#include "scrub_preview.h"
#include "transport_visibility.h"
#include "vlc_composition_contract.h"
#include "win32_handle.h"
#include <commctrl.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <dcomp.h>
#include <fstream>
#include <limits>
#include <mutex>
#include <shobjidl.h>
#include <stdexcept>

namespace {
// Reuse the shared event-driven ProfileLease from library.h (BUG-011 / BUG-018).
using media::ProfileLease;

struct DestroyWindowDeleter {
    void operator()(HWND value) const noexcept { DestroyWindow(value); }
};
using OwnedWindow = std::unique_ptr<HWND__, DestroyWindowDeleter>;

class PlaybackSurface final {
    HWND anchor_;
    media::win32::UniqueHandle handle_, ready_, section_;
    media::win32::UniqueMappedView<const LONG> extent_;

    void withdraw() const noexcept {
        using namespace media::vlc_composition;
        for (const auto& [key, value] : std::array{
                 std::pair{surfaceProperty, handle_.get()}, std::pair{readyProperty, ready_.get()},
                 std::pair{extentProperty, section_.get()}}) {
            if (value && GetPropW(anchor_, key) == value) RemovePropW(anchor_, key);
        }
    }

public:
    explicit PlaybackSurface(HWND anchor) : anchor_(anchor) {
        using namespace media::vlc_composition;
        auto ownerSecurity = media::win32::OwnerSidSecurityAttributes::forKernelObject(false);
        SECURITY_ATTRIBUTES* sa = ownerSecurity ? ownerSecurity->get() : nullptr;
        HANDLE handle{};
        if (FAILED(DCompositionCreateSurfaceHandle(GENERIC_ALL, sa, &handle)))
            throw std::runtime_error("Could not create the playback surface");
        handle_.reset(handle);
        ready_.reset(CreateEventW(sa, TRUE, FALSE, nullptr));
        section_.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, sa, PAGE_READWRITE, 0, sizeof(LONG), nullptr));
        if (section_)
            extent_.reset(static_cast<const LONG*>(MapViewOfFile(section_.get(), FILE_MAP_READ, 0, 0, sizeof(LONG))));
        if (!ready_ || !extent_ || !SetPropW(anchor_, surfaceProperty, handle_.get()) ||
            !SetPropW(anchor_, readyProperty, ready_.get()) || !SetPropW(anchor_, extentProperty, section_.get())) {
            withdraw();
            throw std::runtime_error("Could not publish the playback surface");
        }
    }

    ~PlaybackSurface() { withdraw(); }
    auto handle() const noexcept { return reinterpret_cast<std::uintptr_t>(handle_.get()); }
    std::uint32_t extent() const noexcept {
        if (WaitForSingleObject(ready_.get(), 0) != WAIT_OBJECT_0) return 0;
        static_assert(__atomic_always_lock_free(sizeof(LONG), nullptr));
        return static_cast<std::uint32_t>(__atomic_load_n(extent_.get(), __ATOMIC_ACQUIRE));
    }
};

struct GeometryTrace {
    struct Record {
        LONGLONG qpc;
        UINT event;
        RECT bounds;
        float width, height;
        bool held, full;
    };
    std::array<Record, 4096> records;
    std::filesystem::path path;
    std::size_t count{};

    void record(HWND window, UINT event, LPARAM parameter) noexcept {
        if (count == records.size()) return;
        LARGE_INTEGER stamp{};
        RECT outer{}, client{};
        QueryPerformanceCounter(&stamp);
        if (event == WM_SIZING && parameter) outer = *reinterpret_cast<RECT const*>(parameter);
        else if (!GetWindowRect(window, &outer)) return;
        if (!GetClientRect(window, &client)) return;
        const auto dpi = std::max(1u, GetDpiForWindow(window));
        records[count++] = {stamp.QuadPart, event, outer, client.right * 96.0f / dpi, client.bottom * 96.0f / dpi,
                            GetKeyState(VK_LBUTTON) < 0, !(GetWindowLongPtrW(window, GWL_STYLE) & WS_THICKFRAME)};
    }

    ~GeometryTrace() {
        media::ffi::guardVoid("GeometryTrace::~GeometryTrace", [&] {
            std::ofstream file(path, std::ios::app);
            for (std::size_t i = 0; i < count; ++i) {
                const auto& r = records[i];
                file << GetCurrentProcessId() << '\t' << GetTickCount64() << "\tgeometry-trace "
                     << r.qpc << ' ' << r.event << ' ' << r.bounds.left << ' ' << r.bounds.top << ' '
                     << r.bounds.right << ' ' << r.bounds.bottom << ' ' << r.width << ' ' << r.height
                     << ' ' << r.held << ' ' << r.full << '\n';
            }
        });
    }
};

// This adapter samples the original player's transport policy on the GPUI
// thread. Reversing a fade begins at the current position and opacity.
struct ChromeAnimation {
    media::presentation::TransportVisibilityPolicy policy;
    std::optional<media::presentation::VisibilityTransition> running;
    ULONGLONG started{};
    float opacity{1}, from{1};
    bool motion{true};

    ChromeAnimation() {
        BOOL enabled = TRUE;
        if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) motion = enabled;
    }
    void apply(std::optional<media::presentation::VisibilityTransition> transition, ULONGLONG now) {
        if (!transition) return;
        from = opacity;
        started = now;
        running = transition;
        sample(now);
    }
    void sample(ULONGLONG now) {
        if (!running) return;
        const bool hide = running->effect == media::presentation::VisibilityEffect::hide;
        const float target = hide ? 0.f : 1.f;
        if (!motion || !running->durationMs || now - started >= running->durationMs) {
            opacity = target;
            policy.complete(running->generation, now);
            running.reset();
            return;
        }
        const float t = static_cast<float>(now - started) / running->durationMs;
        const float reverse = 1.f - t;
        const float progress = hide ? t*t*t : 1.f - reverse*reverse*reverse;
        opacity = from + (target - from) * progress;
    }
    ChromeFrame update(bool eligible, bool protect, bool pointerOver, bool activity) {
        const auto now = GetTickCount64();
        sample(now);
        media::presentation::TransportVisibilityInputs input;
        input.enabled = eligible;
        input.hostEligible = eligible;
        input.pointerCaptured = protect;
        input.pointerOverTransport = pointerOver;
        apply(policy.update(input, now), now);
        if (activity) apply(policy.activity(now), now);
        apply(policy.tick(now), now);
        return {opacity, policy.hitTestEnabled(), running.has_value()};
    }
};
} // namespace

struct Playback {
    HWND window;
    OwnedWindow anchor;
    std::unique_ptr<PlaybackSurface> surface;
    std::uint64_t surfaceGeneration{};
    std::optional<std::uint64_t> displayedGeneration;
    media::scrubbing::CueLoader scrubCues;
    media::scrubbing::PreviewTargets scrubTargets;
    media::PlaybackController controller;
    media::Snapshot state;
    std::wstring error;
    std::unique_ptr<GeometryTrace> trace;
    std::shared_future<media::NavigationChoices> navigationRequest;
    // Held arrows can enqueue several distinct commands between UI polls.
    // Preserve each reply until observed or the playback generation changes.
    std::vector<std::shared_future<media::NavigationSubmission>> navigationSubmissions;
    std::shared_future<media::SubmissionResult> equalizerSubmission;
    std::uint64_t equalizerGeneration{};
    std::optional<media::NavigationChoices> navigation;
    std::uint64_t navigationGeneration{};
    ULONGLONG nextNavigationRequest{};
    ChromeAnimation chrome;
    media::AbRepeat loop;
    media::AbRestart loopRestart;
    UINT compositionChangedMsg{};
    std::mutex stateCallbackMutex;
    StateChangedCallback stateCallback{};
    void* stateCallbackContext{};
    std::atomic<bool> wakeRequested{false};
    bool closing{};

    void notifyStateChanged() noexcept {
        StateChangedCallback cb = nullptr;
        void* ctx = nullptr;
        {
            std::lock_guard lock(stateCallbackMutex);
            cb = stateCallback;
            ctx = stateCallbackContext;
            if (cb) {
                cb(ctx);
            }
        }
    }

    Playback(HWND owner, const wchar_t* runtimeRoot, const wchar_t* worker)
        : window(owner), anchor(CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_DISABLED,
                                               0, 0, 1, 1, owner, nullptr, nullptr, nullptr)),
          controller(runtimeRoot, worker),
          compositionChangedMsg(RegisterWindowMessageW(media::vlc_composition::changedMessage)) {
        if (!anchor) throw std::runtime_error("Could not create the playback message endpoint");
#if AXLE_ENABLE_MPV
        if (!media::registeredMpvFactory()) {
            media::registerMpvFactory(&media::makeMpv);
        }
#endif
        controller.setPrepareVideo([this](HWND target) {
            surface.reset();
            surface = std::make_unique<PlaybackSurface>(target);
            ++surfaceGeneration;
        });
        controller.setStateChangedCallback([this]() noexcept {
            notifyStateChanged();
        });
        if (!SetWindowSubclass(window, receive, 1, reinterpret_cast<DWORD_PTR>(this)))
            throw std::runtime_error("Could not receive playback messages");
    }

    ~Playback() {
        {
            std::lock_guard lock(stateCallbackMutex);
            stateCallback = nullptr;
            stateCallbackContext = nullptr;
        }
        controller.setStateChangedCallback({});
        if (window) RemoveWindowSubclass(window, receive, 1);
        controller.shutdown();
    }

    static LRESULT CALLBACK receive(HWND window, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR context) noexcept {
        auto& player = *reinterpret_cast<Playback*>(context);
        if (player.trace) {
            if (msg == WM_SIZE || msg == WM_SIZING || msg == WM_WINDOWPOSCHANGED ||
                msg == WM_ENTERSIZEMOVE || msg == WM_EXITSIZEMOVE)
                player.trace->record(window, msg, l);
        }
        if (msg == WM_NCDESTROY) {
            RemoveWindowSubclass(window, receive, id);
            // The parent will destroy the child HWND.
            player.anchor.release();
            player.window = nullptr;
        } else if (player.compositionChangedMsg && msg == player.compositionChangedMsg) {
            if (HANDLE ev = player.controller.stateChangedEvent()) SetEvent(ev);
            player.notifyStateChanged();
        } else if (msg == WM_COPYDATA && l) {
            const bool handled = media::ffi::guard("Playback::receive.WM_COPYDATA", [&]() -> bool {
                return player.controller.copyData(reinterpret_cast<HWND>(w),
                                                  *reinterpret_cast<const COPYDATASTRUCT*>(l));
            }, false);
            if (handled) {
                if (HANDLE ev = player.controller.stateChangedEvent()) SetEvent(ev);
                player.notifyStateChanged();
                return TRUE;
            }
            return FALSE;
        }
        return DefSubclassProc(window, msg, w, l);
    }
};

std::uint32_t mp_compiled_adapters() noexcept {
    return media::PlaybackController::compiledAdaptersMask();
}

Playback* mp_create(void* owner, const wchar_t* runtimeRoot, const wchar_t* worker) noexcept {
    return media::ffi::guard("mp_create", [&]() -> Playback* {
        if (!owner || !runtimeRoot || !worker) return nullptr;
        return new Playback(static_cast<HWND>(owner), runtimeRoot, worker);
    }, nullptr);
}

void mp_destroy(Playback* player) noexcept { delete player; }

std::uint64_t mp_dirty_sequence(Playback* player) noexcept {
    return player ? player->controller.dirtySequence() : 0;
}

std::uintptr_t mp_state_event(Playback* player) noexcept {
    if (!player) return 0;
    return reinterpret_cast<std::uintptr_t>(player->controller.stateChangedEvent());
}

bool mp_wait_dirty(Playback* player, std::uint64_t seenSequence, std::uint32_t timeoutMs) noexcept {
    if (!player) return false;
    if (player->closing || player->wakeRequested.exchange(false, std::memory_order_acq_rel) ||
        player->controller.dirtySequence() != seenSequence) {
        return true;
    }
    HANDLE ev = player->controller.stateChangedEvent();
    if (!ev) return false;
    const DWORD waitMs = (timeoutMs == UINT32_MAX) ? INFINITE : timeoutMs;
    const DWORD result = WaitForSingleObject(ev, waitMs);
    return result == WAIT_OBJECT_0 || player->closing ||
           player->wakeRequested.exchange(false, std::memory_order_acq_rel) ||
           player->controller.dirtySequence() != seenSequence;
}

void mp_set_state_callback(Playback* player, StateChangedCallback callback, void* context) noexcept {
    if (!player) return;
    std::lock_guard lock(player->stateCallbackMutex);
    player->stateCallback = callback;
    player->stateCallbackContext = callback ? context : nullptr;
}

void mp_wake_waiters(Playback* player) noexcept {
    if (!player) return;
    player->wakeRequested.store(true, std::memory_order_release);
    if (HANDLE ev = player->controller.stateChangedEvent()) SetEvent(ev);
    player->notifyStateChanged();
}

bool mp_native_diagnostic(Playback* player, bool current, std::uint64_t after, NativeDiagnosticRecord* out) noexcept {
    if (!out) return false;
    *out = {};
    if (!player) return false;
    const auto& history = player->controller.diagnostics();
    const auto event = current ? history.current(player->controller.generation()) : history.next(after, out->missed);
    if (!event) return false;
    const auto& origin = event->origin;
    out->generation = event->generation;
    out->ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - event->observed).count();
    out->sequence = event->sequence;
    out->engine = event->engine;
    out->cause = static_cast<std::uint32_t>(origin.cause);
    out->severity = static_cast<std::uint32_t>(origin.severity);
    out->file = static_cast<std::uint32_t>(origin.file);
    out->line = origin.line;
    out->domain = static_cast<std::uint32_t>(origin.domain);
    out->code = origin.code;
    for (std::size_t i = 0; i + 1 < sizeof(out->function) && origin.function[i]; ++i)
        out->function[i] = origin.function[i];
    return true;
}

bool mp_set_mpc_runtime(Playback* player, const wchar_t* directory) noexcept {
    return media::ffi::guard("mp_set_mpc_runtime", [&]() -> bool {
        return player && !player->closing && directory && player->controller.setMpcRuntime(directory);
    }, false);
}

static bool openSource(Playback* player, const wchar_t* path, const wchar_t* engine) {
    if (!player->controller.open(path, player->anchor.get(), player->window, engine, player->error)) return false;
    player->scrubTargets = {};
    player->scrubCues.select(player->controller.generation(), path);
    return true;
}

bool mp_open(Playback* player, const wchar_t* path, const wchar_t* engine) noexcept {
    return media::ffi::guard("mp_open", [&]() -> bool {
        if (!player || player->closing || !path || !engine) return false;
        if (!media::disc::ordinarySource(path)) {
            player->error = L"Choose a file or supported network address. Use the disc or capture command for other sources.";
            return false;
        }
        return openSource(player, path, engine);
    }, false);
}

bool mp_open_disc(Playback* player, const wchar_t* folder, const wchar_t* engine) noexcept {
    return media::ffi::guard("mp_open_disc", [&]() -> bool {
        if (!player || player->closing || !folder || !engine) return false;
        const std::wstring_view source(folder);
        const bool vlc = !_wcsicmp(engine, L"vlc");
        if (!vlc && _wcsicmp(engine, L"directshow")) {
            player->error = L"Use VLC for discs or native MPC for a local DVD.";
            return false;
        }
        if (const auto drive = media::disc::opticalAddress(source)) {
            if (!vlc) player->error = L"Use VLC for a Video CD, Super Video CD or audio CD.";
            else if (!media::disc::opticalDrive(drive->drive)) player->error = L"Choose an optical CD drive.";
            else return openSource(player, folder, engine);
            return false;
        }
        if (source.empty() || source.size() > 32767 || source.find(L"://") != source.npos ||
            !media::disc::ordinarySource(source) || source.starts_with(LR"(\\.\)")) {
            player->error = L"Choose a disc folder or a valid optical drive and CD track.";
            return false;
        }
        if (const auto address = media::disc::blurayUrl(folder); !address.empty()) {
            if (vlc) return openSource(player, address.c_str(), engine);
            player->error = L"Use VLC for authored Blu-ray menus.";
            return false;
        }
        const auto address = media::dvdFolderUrl(folder);
        if (address.empty()) {
            player->error = L"Choose a local Blu-ray folder with a readable BDMV\\index.bdmv or a DVD with VIDEO_TS\\VIDEO_TS.IFO.";
            return false;
        }
        if (!vlc && !address.starts_with(L"dvd:///")) {
            player->error = L"Use VLC for a shared DVD folder.";
            return false;
        }
        return openSource(player, address.c_str(), engine);
    }, false);
}

bool mp_preview_capture(Playback* player, std::uint32_t kind) noexcept {
    return media::ffi::guard("mp_preview_capture", [&]() -> bool {
        if (!player || player->closing) return false;
        const auto source = media::disc::previewLocation(kind);
        if (!source) {
            player->error = L"Choose camera or desktop preview.";
            return false;
        }
        return openSource(player, source, L"vlc");
    }, false);
}

bool mp_switch(Playback* player, const wchar_t* engine) noexcept {
    return media::ffi::guard("mp_switch", [&]() -> bool {
        if (!player || player->closing || !engine || !player->controller.switchBackend(engine, player->error)) return false;
        player->scrubTargets = {};
        player->scrubCues.select(player->controller.generation(), player->state.path);
        return true;
    }, false);
}

bool mp_poll(Playback* player, PlaybackState* out) noexcept {
    if (!player || !out) return false;
    return media::ffi::guard("mp_poll", [&]() -> bool {
        player->state = player->controller.poll();
        const auto& state = player->state;
        const auto* backend = player->controller.backend();
        const auto capabilities = backend ? backend->capabilities() : media::Capabilities{};
        const auto generation = player->controller.generation();
        const bool ready = state.status == media::Status::playing || state.status == media::Status::paused;
        const bool active = backend && player->surface && !player->closing && !player->controller.retiring();
        const auto extent = active && (ready || state.status == media::Status::opening) ? player->surface->extent() : 0;
        if (active && ready && extent) player->displayedGeneration = generation;
        else if (!active || state.status != media::Status::opening) player->displayedGeneration.reset();
        // LibVLC reports Opening while it buffers a seek. Keep the last
        // published picture on the same surface until the decoder replaces it.
        const bool hasPicture = active && (ready || (extent && player->displayedGeneration == generation));
        const bool isMpv = backend && std::wstring_view(backend->id()) == L"mpv";
        const auto rtx = ready && ((hasPicture && extent) || isMpv) ? (backend->rtxStatus() & 7u) : 0u;
        *out = {generation, player->surfaceGeneration,
                hasPicture ? player->surface->handle() : 0, state.position, state.duration, state.rate,
                hasPicture ? extent : 0, static_cast<std::uint32_t>(state.status),
                (capabilities.externalSubtitles ? 1u : 0u) | (capabilities.videoSnapshot ? 2u : 0u) |
                (capabilities.frameStep ? 4u : 0u) | (capabilities.chapters ? 8u : 0u) |
                (capabilities.timingDelays ? 16u : 0u) | (capabilities.nativeSettings ? 32u : 0u) |
                (backend && backend->equalizerSupported() ? 64u : 0u) | (rtx << 7),
                state.volume, state.muted, !backend, {}};
        const auto& error = state.error.empty() ? player->error : state.error;
        error.copy(out->error, std::size(out->error) - 1);
        return true;
    }, false);
}

bool mp_action(Playback* player, PlaybackAction action, double value, const wchar_t* path) noexcept {
    if (!player || player->closing || !std::isfinite(value)) return false;
    return media::ffi::guard("mp_action", [&]() -> bool {
        auto& controller = player->controller;
        const auto& state = player->state;
        auto* backend = controller.backend();
        const bool interruptsLoop = action == PlaybackAction::pause || action == PlaybackAction::stop ||
            action == PlaybackAction::seek || action == PlaybackAction::back10 ||
            action == PlaybackAction::forward30 || action == PlaybackAction::previousChapter ||
            action == PlaybackAction::nextChapter;
        if (interruptsLoop) player->loopRestart.cancel();
        // A discrete transport action can end a gesture before mouse-up.
        if (interruptsLoop || action == PlaybackAction::play || action == PlaybackAction::nextFrame)
            player->scrubTargets = {};
        switch (action) {
        case PlaybackAction::play: return controller.play();
        case PlaybackAction::pause: return controller.pause();
        case PlaybackAction::stop: return controller.stop(true);
        case PlaybackAction::seek: return controller.seek(value);
        case PlaybackAction::back10:
        case PlaybackAction::forward30: {
            using namespace media::presentation;
            auto target = skipTarget(state.position, state.duration,
                action == PlaybackAction::back10 ? SkipCommand::back10 : SkipCommand::forward30,
                state.status == media::Status::playing || state.status == media::Status::paused);
            if (!target) return false;
            return controller.seek(*target);
        }
        case PlaybackAction::volume: return controller.volume(static_cast<int>(std::clamp(value, 0., 100.)));
        case PlaybackAction::mute: return controller.mute(value != 0);
        case PlaybackAction::rate: return controller.rate(value);
        default: break;
        }
        if (!backend || controller.retiring()) return false;
        const auto capabilities = backend->capabilities();
        switch (action) {
        case PlaybackAction::audioTrack:
        case PlaybackAction::subtitleTrack: {
            if (value != std::trunc(value) || value < (std::numeric_limits<int>::min)() ||
                value > (std::numeric_limits<int>::max)()) return false;
            const bool audio = action == PlaybackAction::audioTrack;
            const int id = static_cast<int>(value);
            const auto tracks = audio ? backend->audioTracks() : backend->subtitleTracks();
            if (std::none_of(tracks.begin(), tracks.end(), [id](const auto& t) { return t.id == id; }))
                return false;
            return audio ? backend->submitAudioTrack(id) : backend->submitSubtitleTrack(id);
        }
        case PlaybackAction::subtitleFile:
            if (!path || !capabilities.externalSubtitles) return false;
            if (backend->addSubtitle(path)) return true;
            controller.recordDiagnostic(MEDIA_ORIGIN(transportRejected).warning(media::diagnostic::Cause::transportRejected));
            return false;
        case PlaybackAction::snapshot:
            if (!path || !capabilities.videoSnapshot) return false;
            if (backend->snapshot(path)) return true;
            controller.recordDiagnostic(MEDIA_ORIGIN(transportRejected).warning(media::diagnostic::Cause::transportRejected));
            return false;
        case PlaybackAction::nextFrame:
            if (!capabilities.frameStep) return false;
            return backend->submitNextFrame();
        case PlaybackAction::previousChapter:
        case PlaybackAction::nextChapter:
            if (!capabilities.chapters) return false;
            return backend->submitChapter(action == PlaybackAction::previousChapter ? -1 : 1);
        case PlaybackAction::rtxSuperResolution:
            if ((value != 0 && value != 1) || !(backend->rtxStatus() & 1u)) return false;
            if (std::wstring_view(backend->id()) == L"vlc") {
                if (!controller.switchVlcScaler(value == 1, player->error)) return false;
                player->scrubTargets = {};
                player->scrubCues.select(controller.generation(), player->state.path);
                return true;
            }
            return backend->submitRtx(value == 1);
        case PlaybackAction::rendererSettings:
            if (!capabilities.nativeSettings) return false;
            backend->settings(player->window);
            return true;
        case PlaybackAction::audioDelay:
        case PlaybackAction::subtitleDelay: {
            using namespace media::timing;
            const auto target = action == PlaybackAction::audioDelay ? Target::audio : Target::subtitles;
            const auto delay = controller.setTimingDelay({target, value, controller.generation()});
            return delay == Outcome::accepted || delay == Outcome::submitted;
        }
        default: return false;
        }
    }, false);
}

// The final packet seals the worker's replaceable preview and arms the same
// generation-bound clock acknowledgement that guards A–B repeat and restoration.
enum class ScrubMode { moving, settled, release };
static bool submitScrub(Playback* player, std::uint64_t generation, double seconds, ScrubMode mode, bool* busy = nullptr) noexcept {
    if (!player || player->closing || !std::isfinite(seconds)) return false;
    return media::ffi::guard("submitScrub", [&]() -> bool {
        auto& controller = player->controller;
        auto* backend = controller.backend();
        const auto& state = player->state;
        if (!backend || controller.retiring() || controller.generation() != generation ||
            (state.status != media::Status::playing && state.status != media::Status::paused) ||
            !std::isfinite(state.duration) || state.duration <= 0) return false;
        const double target = std::clamp(seconds, 0.0, state.duration);
        player->loopRestart.cancel();
        const bool final = mode == ScrubMode::release;
        const bool restoring = controller.restoring();
        auto send = [&](double time) {
            const auto result = restoring ? controller.seek(time) : backend->submitScrub(time, final);
            if (busy) *busy = result.status == media::Admission::busy;
            return bool(result);
        };
        if (final) {
            player->scrubTargets = {};
            if (!send(target)) return false;
        } else if (mode == ScrubMode::settled) {
            if (!player->scrubTargets.refine(generation, target, send)) return false;
        } else {
            // During an engine handoff the controller owns the exact restore
            // target. Likewise preserve normal seeks when no reliable cues exist.
            auto cue = restoring ? std::nullopt : player->scrubCues.preview(generation, target);
            if (!player->scrubTargets.move(generation, target, cue, GetTickCount64(), send)) return false;
        }
        if (restoring) return true;
        auto& acknowledgement = controller.seekAcknowledgement();
        if (final)
            (void)acknowledgement.request(target, state.duration, controller.seekContext(GetTickCount64()));
        else
            acknowledgement.reset();
        return true;
    }, false);
}

bool mp_scrub(Playback* player, std::uint64_t generation, double seconds, bool final) noexcept {
    return submitScrub(player, generation, seconds, final ? ScrubMode::release : ScrubMode::moving);
}

// 1 accepted, 0 busy (transient), -1 rejected. Never transport localized text as policy.
int mp_finish_scrub(Playback* player, std::uint64_t generation, double target, bool resume) noexcept {
    if (!player || player->closing || player->controller.generation() != generation ||
        player->controller.retiring() || !player->controller.backend()) return -1;
    return media::ffi::guard("mp_finish_scrub", [&]() -> int {
        if (resume) {
            auto result = player->controller.play();
            return result ? 1 : result.status == media::Admission::busy ? 0 : -1;
        }
        bool busy = false;
        return submitScrub(player, generation, target, ScrubMode::release, &busy) ? 1 : busy ? 0 : -1;
    }, -1);
}

bool mp_host_startup_failed(Playback* player, std::uint64_t generation) noexcept {
    return player && !player->closing && player->controller.generation() == generation &&
           player->controller.hostStartupFailed();
}

bool mp_refine_scrub(Playback* player, std::uint64_t generation, double seconds) noexcept {
    return submitScrub(player, generation, seconds, ScrubMode::settled);
}

bool mp_seek_pending(Playback* player, std::uint64_t generation) noexcept {
    if (!player || player->closing || player->controller.generation() != generation) return false;
    auto& controller = player->controller;
    return controller.seekAcknowledgement().waiting(controller.seekContext(GetTickCount64()));
}

// Check against the controller when dispatching. A picker or flyout can
// outlive the session for which its paths and track IDs were obtained.
bool mp_session_action(Playback* player, std::uint64_t generation, PlaybackAction action,
                       double value, const wchar_t* path) noexcept {
    if (!player || player->closing || player->controller.retiring() ||
        generation != player->controller.generation() || !player->controller.backend() ||
        (player->state.status != media::Status::playing &&
         player->state.status != media::Status::paused)) return false;
    return mp_action(player, action, value, path);
}

bool mp_active_formats(Playback* player, std::uint64_t generation, PlaybackFormats* out) noexcept {
    if (!player || !out || player->closing || player->controller.retiring() ||
        generation != player->controller.generation() || !player->controller.backend() ||
        (player->state.status != media::Status::playing &&
         player->state.status != media::Status::paused)) return false;
    return media::ffi::guard("mp_active_formats", [&]() -> bool {
        auto* backend = player->controller.backend();
        media::directshow_detail::ActiveFormats current = media::directShowActiveFormats(*backend);
#if AXLE_ENABLE_MPV
        if (current.decoder[0] == '\0' && std::wstring_view(backend->id()) == L"mpv") {
            current = media::mpvActiveFormats(*backend);
        }
#endif
        *out = {};
        static_assert(sizeof(current.decoder) == sizeof(out->decoder) && sizeof(current.codec) == sizeof(out->codec));
        std::copy_n(current.decoder, sizeof(out->decoder), out->decoder);
        std::copy_n(current.codec, sizeof(out->codec), out->codec);
        out->decodedChannels = current.decodedChannels;
        out->outputChannels = current.outputChannels;
        out->sampleRate = current.sampleRate;
        out->stereoFold = current.stereoFold;
        out->selectedAudio = (std::numeric_limits<int>::min)();
        for (const auto& track : backend->audioTracks()) {
            if (track.selected) { out->selectedAudio = track.id; break; }
        }
        return true;
    }, false);
}

void mp_tracks(Playback* player, bool audio, TrackVisitor visit, void* output) noexcept {
    if (!player || !visit || !player->controller.backend() || player->controller.retiring()) return;
    media::ffi::guardVoid("mp_tracks", [&] {
        auto* backend = player->controller.backend();
        for (const auto& track : audio ? backend->audioTracks() : backend->subtitleTracks())
            visit(output, track.id, track.name.data(), track.name.size(), track.selected);
    });
}

bool mp_subtitle_update(Playback* player, std::uint64_t* cursor, wchar_t* text, std::size_t capacity,
                        std::size_t* length) noexcept {
    if (!player || !cursor || !text || !capacity || !length) return false;
    *length = 0;
    const auto status = media::ffi::guard("mp_subtitle_update", [&]() -> int {
        if (!player->closing && !player->controller.retiring() &&
            (player->state.status == media::Status::playing || player->state.status == media::Status::paused)) {
            if (const auto* backend = player->controller.backend()) {
                auto update = media::directShowSubtitleUpdate(*backend, player->state.position, *cursor);
                if (!update) return 0;
                *length = update->copy(text, capacity);
                return 1;
            }
        }
        return -1;
    }, -1);
    if (status >= 0) return status == 1;
    return std::exchange(*cursor, 0) != 0;
}

std::size_t mp_subtitle(Playback* player, wchar_t* text, std::size_t capacity) noexcept {
    if (!player || !text || !capacity || player->closing || player->controller.retiring()) return 0;
    return media::ffi::guard("mp_subtitle", [&]() -> std::size_t {
        const auto* backend = player->controller.backend();
        if (!backend || (player->state.status != media::Status::playing &&
                         player->state.status != media::Status::paused)) return 0;
        const auto subtitle = media::directShowSubtitleAt(*backend, player->state.position);
        return subtitle.copy(text, capacity);
    }, std::size_t{0});
}

bool mp_navigation(Playback* player, NavigationState* state, NavigationVisitor visit, void* output) noexcept {
    if (!player || !state || !visit || player->closing || player->controller.retiring()) return false;
    return media::ffi::guard("mp_navigation", [&]() -> bool {
        auto* backend = player->controller.backend();
        if (!backend) return false;
        const auto generation = player->controller.generation();
        if (player->navigationGeneration != generation) {
            player->navigationGeneration = generation;
            player->navigation.reset();
            player->navigationRequest = {};
            player->navigationSubmissions.clear();
            player->nextNavigationRequest = 0;
        }
        constexpr auto immediate = std::chrono::milliseconds(0);
        std::erase_if(player->navigationSubmissions, [&](const auto& submission) {
            if (submission.wait_for(immediate) != std::future_status::ready) return false;
            const auto result = submission.get();
            if (result == media::NavigationSubmission::rejected)
                player->error = L"The playback engine did not accept that navigation command.";
            else if (result == media::NavigationSubmission::unknown)
                player->error = L"The playback engine did not confirm that navigation command.";
            player->nextNavigationRequest = 0;
            return true;
        });
        const auto now = GetTickCount64();
        if (!player->navigationRequest.valid() && now >= player->nextNavigationRequest) {
            player->navigationRequest = backend->requestNavigation();
            player->nextNavigationRequest = now + 250;
        }
        if (player->navigationRequest.valid() &&
            player->navigationRequest.wait_for(immediate) == std::future_status::ready) {
            auto request = std::exchange(player->navigationRequest, {});
            player->navigation = request.get();
        }
        if (!player->navigation) return false;
        const auto& choices = *player->navigation;
        *state = {generation, choices.title, choices.interactiveMenu};
        const std::array<const std::vector<media::Track>*, 3> groups{
            &choices.videoTracks, &choices.titles, &choices.chapters};
        for (std::uint32_t group = 0; group < groups.size(); ++group)
            for (const auto& track : *groups[group])
                visit(output, group, track.id, track.name.data(), track.name.size(), track.selected);
        return true;
    }, false);
}

bool mp_navigate(Playback* player, std::uint64_t generation, std::uint32_t kind, int id, int title) noexcept {
    if (!player || player->closing || player->controller.retiring() ||
        generation != player->controller.generation() ||
        kind > static_cast<std::uint32_t>(media::NavigationKind::discMenu)) return false;
    return media::ffi::guard("mp_navigate", [&]() -> bool {
        auto* backend = player->controller.backend();
        if (!backend) return false;
        if (player->navigationGeneration != generation || !player->navigation ||
            player->navigationSubmissions.size() >= 32) return false;
        player->navigationSubmissions.reserve(32);
        player->error.clear();
        auto submitted = backend->submitNavigation(static_cast<media::NavigationKind>(kind), id, title);
        if (!submitted.valid()) return false;
        if (submitted.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            if (submitted.get() != media::NavigationSubmission::submitted) return false;
        } else {
            player->navigationSubmissions.push_back(std::move(submitted));
        }
        if (kind == static_cast<std::uint32_t>(media::NavigationKind::videoTrack) ||
            kind == static_cast<std::uint32_t>(media::NavigationKind::title)) {
            // The file index describes the default video track and edition.
            player->scrubCues.select(generation, L"");
            player->scrubTargets = {};
        }
        player->nextNavigationRequest = 0;
        return true;
    }, false);
}

void mp_subtitle_picture(Playback* player, std::uint64_t current, SubtitlePicture* out,
                         BitmapRegionVisitor visit, void* context) noexcept {
    if (!out) return;
    *out = {};
    if (!player || player->closing || !visit || player->controller.retiring()) return;
    const auto res = media::ffi::guardVoid("mp_subtitle_picture", [&] {
        const auto* backend = player->controller.backend();
        if (!backend) return;
        const auto picture = media::directShowBitmapAt(*backend, player->state.position, current);
        if (!picture) return;
        *out = {picture->serial, picture->width, picture->height};
        if (current == picture->serial) return;
        for (const auto& region : picture->regions)
            visit(context, region.x, region.y, region.width, region.height,
                  reinterpret_cast<const std::uint8_t*>(region.bgra.data()),
                  region.bgra.size() * sizeof(std::uint32_t));
    });
    if (!res) *out = {};
}

void mp_chrome(Playback* player, bool eligible, bool protect, bool pointerOver,
               bool activity, ChromeFrame* out) noexcept {
    if (out) *out = player ? player->chrome.update(eligible, protect, pointerOver, activity)
                           : ChromeFrame{1.f, true, false};
}

bool mp_set_window_pin(Playback* player, bool pinned) noexcept {
    return player && player->window && SetWindowPos(
        player->window, pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
        SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER);
}

bool mp_apply_equalizer(Playback* player, std::uint64_t generation, const EqualizerConfig* input) noexcept {
    if (!player || player->closing || player->controller.retiring() || !input ||
        generation != player->controller.generation()) return false;
    return media::ffi::guard("mp_apply_equalizer", [&]() -> bool {
        auto* backend = player->controller.backend();
        if (!backend || !backend->equalizerSupported() ||
            (player->equalizerSubmission.valid() && player->equalizerGeneration == generation))
            return false;
        media::EqualizerSettings settings;
        settings.enabled = input->enabled != 0;
        settings.preampDb = input->preamp;
        std::copy(std::begin(input->bands), std::end(input->bands), settings.bandDb.begin());
        if (!settings.valid()) return false;
        player->equalizerSubmission = backend->applyEqualizer(settings);
        player->equalizerGeneration = generation;
        return player->equalizerSubmission.valid();
    }, false);
}

int mp_poll_equalizer(Playback* player, std::uint64_t generation) noexcept {
    if (!player || player->closing || generation != player->controller.generation() ||
        generation != player->equalizerGeneration || !player->equalizerSubmission.valid()) return -1;
    return media::ffi::guard("mp_poll_equalizer", [&]() -> int {
        if (player->equalizerSubmission.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return 0;
        auto result = std::exchange(player->equalizerSubmission, {});
        return result.get() == media::SubmissionResult::submitted ? 1 : -1;
    }, -1);
}

bool mp_recent_media(const wchar_t* root, const wchar_t* opened, HistoryVisitor visit,
                      void* output) noexcept {
    if (!root || !*root || !visit) return false;
    return media::ffi::guard("mp_recent_media", [&]() -> bool {
        std::vector<std::wstring> recent;
        {
            const ProfileLease lease(root, opened && *opened);
            media::Store store(root);
            if (!store.complete() || (opened && *opened && !store.remember(opened))) return false;
            recent = std::move(store.recent);
        }
        // Visitors can re-enter the bridge, including from another language.
        for (std::size_t i = 0; i < (std::min)(std::size_t{30}, recent.size()); ++i)
            visit(output, recent[i].data(), recent[i].size());
        return true;
    }, false);
}

static bool readLibrarySnapshot(const wchar_t* root, LibraryVisitor visit, LibraryVisitorV2 visitV2,
                                void* output, std::size_t* unavailable, bool* truncated) noexcept {
    if (!root || !*root || (!visit && !visitV2) || !unavailable || !truncated) return false;
    return media::ffi::guard("readLibrarySnapshot", [&]() -> bool {
        const media::Store store(root);
        if (!store.complete()) return false;
        auto music = store.scanDetailed(true);
        auto videos = store.scanDetailed(false);
        auto playlists = media::playlist_creation::listOwnedPlaylists(root);
        *unavailable = music.errorCount + videos.errorCount + !playlists.ok;
        *truncated = music.truncated || videos.truncated;
        auto send = [&](LibraryList kind, const auto& paths, const std::uint64_t* times = nullptr) {
            for (const auto& path : paths) {
                if (visitV2)
                    visitV2(output, static_cast<std::uint32_t>(kind), path.data(), path.size(), times ? *times++ : 0);
                else
                    visit(output, static_cast<std::uint32_t>(kind), path.data(), path.size());
            }
        };
        send(LibraryList::musicFolders, store.foldersFor(true));
        send(LibraryList::videoFolders, store.foldersFor(false));
        send(LibraryList::music, music.files, music.modified.data());
        send(LibraryList::video, videos.files, videos.modified.data());
        if (playlists.ok) send(LibraryList::playlists, playlists.paths);
        return true;
    }, false);
}

bool mp_library_snapshot(const wchar_t* root, LibraryVisitor visit, void* output,
                         std::size_t* unavailable, bool* truncated) noexcept {
    return readLibrarySnapshot(root, visit, nullptr, output, unavailable, truncated);
}

bool mp_library_snapshot_v2(const wchar_t* root, LibraryVisitorV2 visit, void* output,
                            std::size_t* unavailable, bool* truncated) noexcept {
    return readLibrarySnapshot(root, nullptr, visit, output, unavailable, truncated);
}

bool mp_library_list(const wchar_t* root, LibraryList kind, HistoryVisitor visit, void* output) noexcept {
    if (!root || !*root || !visit) return false;
    return media::ffi::guard("mp_library_list", [&]() -> bool {
        media::Store store(root);
        if (kind != LibraryList::playlists && !store.complete()) return false;
        std::vector<std::wstring> paths;
        switch (kind) {
        case LibraryList::musicFolders: paths = store.foldersFor(true); break;
        case LibraryList::videoFolders: paths = store.foldersFor(false); break;
        case LibraryList::music: paths = store.scan(true); break;
        case LibraryList::video: paths = store.scan(false); break;
        case LibraryList::queue: paths = std::move(store.queue); break;
        case LibraryList::playlists: {
            auto result = media::playlist_creation::listOwnedPlaylists(root);
            if (!result.ok) return false;
            paths = std::move(result.paths);
            break;
        }
        default: return false;
        }
        for (const auto& path : paths) visit(output, path.data(), path.size());
        return true;
    }, false);
}

static std::shared_ptr<media::MediaProbe> mediaProbe(const wchar_t* runtime) {
    static std::mutex mutex;
    static std::filesystem::path probeRoot;
    static std::shared_ptr<media::MediaProbe> probe;
    const auto directory = std::filesystem::path(runtime) / L"runtimes" / L"mpc-hc-x64";
    const std::lock_guard lock(mutex);
    if (!probe || probeRoot != directory) {
        probe = std::make_shared<media::MediaProbe>(directory);
        probeRoot = directory;
    }
    return probe; // The inspection owns its handle and happens after unlocking.
}

void mp_probe_source(const wchar_t* runtime, const wchar_t* path, SourceProbe* out) noexcept {
    mp_probe_open_source(runtime, path, nullptr, out);
}

void mp_probe_open_source(const wchar_t* runtime, const wchar_t* path, void* file, SourceProbe* out) noexcept {
    if (!out) return;
    *out = {};
    if (!runtime || !*runtime || !path || !*path) return;
    const auto status = media::ffi::guardVoid("mp_probe_open_source", [&] {
        media::ProbeBudget budget;
        const auto details = mediaProbe(runtime)->inspect(path, false, &budget, false, file);
        out->bytesRead = budget.bytesRead; out->reads = budget.reads; out->limited = budget.limited;
        out->available = details.available;
        out->encrypted = details.encrypted;
        auto count = [](std::size_t n) { return static_cast<std::uint32_t>((std::min)(n, std::size_t{UINT32_MAX})); };
        out->videos = count(details.videoStreams); out->audios = count(details.audioStreams);
        out->subtitles = count(details.subtitleStreams);
        auto label = [](auto& dest, const std::wstring& value) {
            std::size_t n = 0;
            for (auto c : value) {
                if (n + 1 == sizeof(dest)) break;
                dest[n++] = c >= 32 && c < 127 ? static_cast<char>(c) : '_';
            }
            dest[n] = '\0';
        };
        label(out->container, details.container); label(out->audioCodec, details.audioCodec);
        const media::VideoStreamDetails* selected = nullptr;
        if (details.videoStreams == 1 && !details.videoDetails.empty()) selected = &details.videoDetails.front();
        else if (!details.videoDetailsTruncated) {
            for (const auto& video : details.videoDetails) if (video.defaultTrack) {
                if (selected) { selected = nullptr; break; }
                selected = &video;
            }
        }
        // A BDAV transport stream can expose both the UHD picture and a
        // smaller auxiliary stream with no default flag. Prefer stream zero
        // for routing only when every stream agrees on the video contract.
        // Never infer Dolby Vision from the presence of a second HEVC PID.
        if (!selected && details.container == L"BDAV" && details.videoStreams > 1 &&
            !details.videoDetailsTruncated && !details.videoDetails.empty()) {
            const auto& first = details.videoDetails.front();
            const bool consensus = std::all_of(details.videoDetails.begin(), details.videoDetails.end(),
                [&](const auto& v) {
                    return !v.defaultTrack && v.codec == first.codec && v.bitDepth == first.bitDepth &&
                        v.transfer == first.transfer && v.primaries == first.primaries &&
                        v.hdrFormat == first.hdrFormat && v.hdrCompatibility == first.hdrCompatibility &&
                        v.dolbyVisionProfile == first.dolbyVisionProfile && v.encrypted == first.encrypted;
                });
            if (consensus) selected = &first;
        }
        if (!selected) return;
        auto numeric = [](const std::wstring& value) -> std::uint32_t {
            if (value.empty() || value.size() > 8) return 0;
            std::uint32_t n = 0;
            for (auto c : value) { if (c < L'0' || c > L'9') return 0; n = n * 10 + static_cast<unsigned>(c - L'0'); }
            return n;
        };
        out->selected = count(selected->index + 1); out->depth = numeric(selected->bitDepth);
        out->width = numeric(selected->width); out->height = numeric(selected->height);
        out->pq = selected->pq; out->hlg = selected->hlg; out->dolbyVision = selected->dolbyVision;
        out->encrypted |= selected->encrypted;
        label(out->codec, selected->codec); label(out->transfer, selected->transfer);
        label(out->primaries, selected->primaries); label(out->hdrFormat, selected->hdrFormat);
        label(out->hdrProfile, selected->dolbyVisionProfile); label(out->hdrCompatibility, selected->hdrCompatibility);
    });
    if (!status) *out = {};
}

std::uint64_t mp_file_duration(const wchar_t* runtime, const wchar_t* path) noexcept {
    if (!runtime || !*runtime || !path || !*path) return 0;
    return media::ffi::guard("mp_file_duration", [&]() -> std::uint64_t {
        media::ProbeBudget budget;
        const auto text = media::utf8(mediaProbe(runtime)->inspect(path, false, &budget, true).durationMilliseconds);
        double ms = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), ms);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
            !std::isfinite(ms) || ms < 1 || ms >= static_cast<double>(INT64_MAX)) return 0;
        return static_cast<std::uint64_t>(ms);
    }, std::uint64_t{0});
}

bool mp_library_folder(const wchar_t* root, bool audio, bool add, const wchar_t* path) noexcept {
    if (!root || !*root || !path || !*path) return false;
    return media::ffi::guard("mp_library_folder", [&]() -> bool {
        std::error_code error;
        if (add && !std::filesystem::is_directory(path, error)) return false;
        const ProfileLease lease(root);
        media::Store store(root);
        if (!store.complete()) return false;
        if (add) store.addFolder(audio, path);
        else store.removeFolder(audio, path);
        return store.save();
    }, false);
}

bool mp_commit_playback(const wchar_t* root, const wchar_t* opened, bool replaceQueue,
                        const wchar_t* const* paths, std::size_t count, bool* remembered) noexcept {
    if (!root || !*root || (opened && !*opened) || (count && (!paths || !replaceQueue)) ||
        count > media::Store::maxQueue) return false;
    return media::ffi::guard("mp_commit_playback", [&]() -> bool {
        const ProfileLease lease(root);
        media::Store store(root);
        if (!store.complete()) return false;
        if (replaceQueue) {
            store.queue.clear();
            for (std::size_t i = 0; i < count; ++i) {
                if (!paths[i] || !*paths[i]) return false;
                store.queue.emplace_back(paths[i]);
            }
        }
        const bool add = opened && store.rememberRecent;
        if (add && !store.addRecent(opened)) return false;
        if ((replaceQueue || add) && !store.save()) return false;
        if (remembered) *remembered = add;
        return true;
    }, false);
}

bool mp_write_queue(const wchar_t* root, const wchar_t* const* paths, std::size_t count) noexcept {
    return mp_commit_playback(root, nullptr, true, paths, count, nullptr);
}

int mp_remember_recent(const wchar_t* root, int enabled) noexcept {
    if (!root || !*root || enabled < -1 || enabled > 1) return -1;
    return media::ffi::guard("mp_remember_recent", [&]() -> int {
        const ProfileLease lease(root, enabled != -1);
        media::Store store(root);
        if (!store.complete()) return -1;
        if (enabled != -1 && !store.setRememberRecent(enabled != 0)) return -1;
        return store.rememberRecent ? 1 : 0;
    }, -1);
}

bool mp_read_playlist(const wchar_t* file, HistoryVisitor visit, void* output) noexcept {
    if (!file || !*file || !visit) return false;
    return media::ffi::guard("mp_read_playlist", [&]() -> bool {
        std::vector<std::wstring> paths;
        std::wstring error;
        if (!media::readPlaylist(file, paths, error)) return false;
        for (const auto& path : paths) visit(output, path.data(), path.size());
        return true;
    }, false);
}

bool mp_create_playlist(const wchar_t* root, const wchar_t* title, HistoryVisitor visit, void* output) noexcept {
    if (!root || !*root || !title || !visit) return false;
    return media::ffi::guard("mp_create_playlist", [&]() -> bool {
        auto result = media::playlist_creation::createEmptyPlaylist(root, title);
        const auto text = result.ok ? result.path.wstring() : result.error;
        visit(output, text.data(), text.size());
        return result.ok;
    }, false);
}

bool mp_edit_playlist(const wchar_t* root, const wchar_t* path, const wchar_t* const* files,
                      std::size_t count, HistoryVisitor visit, void* output) noexcept {
    if (!root || !*root || !path || !*path || !files || !count || count > 10000 || !visit) return false;
    return media::ffi::guard("mp_edit_playlist", [&]() -> bool {
        using namespace media::playlist_creation;
        auto current = loadForEditing(root, path);
        if (!current.ok) {
            visit(output, current.error.data(), current.error.size());
            return false;
        }
        // A repeated path is a separate playlist slot, including when the
        // play queue is saved. Keep the same append order as WinUI.
        current.entries.reserve(current.entries.size() + count);
        for (std::size_t index = 0; index < count; ++index) {
            if (!files[index] || !*files[index]) return false;
            current.entries.emplace_back(files[index]);
        }
        auto saved = saveEntries(root, path, current.entries, current.revision);
        if (!saved.ok) visit(output, saved.error.data(), saved.error.size());
        return saved.ok;
    }, false);
}

bool mp_thumbnail(const wchar_t* file, std::uint32_t size,
                   BitmapRegionVisitor visit, void* output) noexcept {
    if (!file || !*file || size < 16 || size > 512 || !visit) return false;
    return media::ffi::guard("mp_thumbnail", [&]() -> bool {
        std::error_code error;
        if (!std::filesystem::is_regular_file(file, error)) return false;
        const auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(result) && result != RPC_E_CHANGED_MODE) return false;
        struct Apartment {
            bool owned;
            ~Apartment() { if (owned) CoUninitialize(); }
        } apartment{SUCCEEDED(result)};
        media::win32::ComPtr<IShellItemImageFactory> factory;
        if (FAILED(SHCreateItemFromParsingName(file, nullptr, IID_PPV_ARGS(factory.put())))) return false;
        HBITMAP image = nullptr;
        const auto flags = static_cast<SIIGBF>(SIIGBF_THUMBNAILONLY | SIIGBF_RESIZETOFIT);
        const auto dimension = static_cast<LONG>(size);
        const auto status = factory->GetImage({dimension, dimension}, flags, &image);
        factory.reset();
        if (FAILED(status) || !image) return false;
        struct Bitmap {
            HBITMAP value;
            ~Bitmap() { DeleteObject(value); }
        } bitmap{image};
        BITMAP source{};
        if (!GetObjectW(image, sizeof(source), &source)) return false;
        if (source.bmWidth <= 0 || source.bmWidth > 512 ||
            source.bmHeight <= 0 || source.bmHeight > 512) return false;
        const auto width = static_cast<std::uint32_t>(source.bmWidth);
        const auto height = static_cast<std::uint32_t>(source.bmHeight);
        BITMAPINFO format{};
        format.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        format.bmiHeader.biWidth = source.bmWidth;
        format.bmiHeader.biHeight = -source.bmHeight;
        format.bmiHeader.biPlanes = 1;
        format.bmiHeader.biBitCount = 32;
        format.bmiHeader.biCompression = BI_RGB;
        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4);
        HDC context = CreateCompatibleDC(nullptr);
        if (!context) return false;
        const int rows = GetDIBits(context, image, 0, height, pixels.data(), &format, DIB_RGB_COLORS);
        DeleteDC(context);
        if (rows != static_cast<int>(height)) return false;
        // Providers sometimes return BGRX, where the unused byte reads as 0.
        bool hasAlpha = false;
        for (std::size_t i = 3; i < pixels.size(); i += 4) hasAlpha |= pixels[i] != 0;
        if (!hasAlpha) {
            for (std::size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
        }
        visit(output, 0, 0, width, height, pixels.data(), pixels.size());
        return true;
    }, false);
}

bool mp_parse_time(const wchar_t* text, double duration, double* seconds) noexcept {
    if (!text || !seconds) return false;
    const auto value = media::parsePlaybackTime(text);
    if (!value || !media::playbackTimeInRange(*value, duration)) return false;
    *seconds = *value;
    return true;
}

bool mp_loop(Playback* player, std::uint32_t action, LoopMarkers* result) noexcept {
    if (!player || !result || player->closing) return false;
    return media::ffi::guard("mp_loop", [&]() -> bool {
        auto& loop = player->loop;
        auto& controller = player->controller;
        const auto generation = controller.generation();
        loop.session(generation);
        const auto& state = player->state;
        auto& restart = player->loopRestart;
        bool accepted = true;
        if (action == 0) {
            using media::Status;
            const auto status = state.status;
            const auto now = GetTickCount64();
            const bool seekPending = controller.seekAcknowledgement().waiting(controller.seekContext(now));
            const media::AbRestartContext context{
                generation, now, controller.backend() != nullptr, loop.active(),
                status == Status::error, player->closing, controller.restoring(),
                status == Status::playing, status == Status::paused, status == Status::ended,
                status == Status::stopped, state.duration};
            const bool wasRestarting = restart.pending();
            const auto observed = restart.observe(context, state.position, seekPending);
            if (observed.seekTarget) controller.seek(*observed.seekTarget);
            if (observed.observation == media::AbRestartObservation::expired ||
                observed.observation == media::AbRestartObservation::cancelled) loop.clear();
            if (!wasRestarting && !restart.pending()) {
                const auto target = loop.update(generation, state.position, state.duration,
                    context.playing, context.paused, context.ended,
                    context.failed || !context.backendPresent || context.restoring || context.stopped,
                    seekPending, now);
                if (target && context.ended) {
                    if (restart.request(*target, loop.end(), context)) controller.play();
                    else loop.clear();
                } else if (target) {
                    controller.seek(*target);
                }
            }
        } else if (action == 1) {
            restart.cancel();
            accepted = loop.setA(state.position, state.duration, generation);
        } else if (action == 2) {
            restart.cancel();
            accepted = loop.setB(state.position, state.duration, generation);
        } else if (action == 3) {
            restart.cancel();
            loop.clear();
        } else {
            return false;
        }
        *result = {loop.start(), loop.end(), loop.hasA(), loop.active()};
        return accepted;
    }, false);
}

void mp_shutdown(Playback* player) noexcept {
    if (player && !player->closing) {
        player->closing = true;
        player->controller.requestShutdown();
        mp_wake_waiters(player);
    }
}

void mp_trace(Playback* player, const wchar_t* path) noexcept {
    if (!player || !path) return;
    media::ffi::guardVoid("mp_trace", [&] {
        auto trace = std::make_unique<GeometryTrace>();
        trace->path = path;
        player->trace = std::move(trace);
    });
}

void mp_trace_f11(Playback* player) noexcept {
    if (player && player->trace && player->window)
        player->trace->record(player->window, VK_F11, 0);
}

void mp_ring_palette(std::uint32_t state, RingPalette* out) noexcept {
    using namespace media::ui::reference_transport;
    if (!out) return;
    *out = {};
    const auto mode = static_cast<Interaction>(std::min(state, 2u));
    const auto range = endpoints(mode);
    out->startY = static_cast<float>(range.startY);
    out->endY = static_cast<float>(range.endY);
    out->background = colors(Theme::dark).playBackground[static_cast<std::size_t>(mode)];
    const auto copy = [&](const auto& stops) {
        out->count = static_cast<std::uint32_t>(stops.size());
        for (std::size_t i = 0; i < stops.size(); ++i) {
            out->colors[i] = stops[i].argb;
            out->offsets[i] = static_cast<float>(stops[i].offset);
        }
    };
    switch (mode) {
    case Interaction::pointerOver: copy(zestPointerOver); break;
    case Interaction::pressed: copy(zestPressed); break;
    default: copy(zestNormal); break;
    }
}

void mp_layout(bool videoSurface, bool videoTrack, bool fullscreen, bool compact, bool maximized,
               double width, double height, TransportLayout* out) noexcept {
    using namespace media::presentation;
    if (!out) return;
    const auto rules = layout({videoSurface ? Surface::nowPlaying : Surface::library,
                              compact ? WindowMode::compact : fullscreen ? WindowMode::fullscreen : WindowMode::normal,
                              videoTrack, height, maximized}, width);
    *out = {rules.footerHeight, rules.footerBottomInset, rules.timelineInset, rules.clockColumnWidth,
            rules.titleInset, rules.titleFontSize, rules.artworkWidth, rules.playHitSize, rules.sideColumnWidth,
            rules.centerWidth,
            (rules.titlebarVisible ? 1u : 0u) | (rules.progressVisible ? 2u : 0u) |
            (rules.shuffleRepeatVisible ? 4u : 0u) | (rules.adjacentVisible ? 8u : 0u) |
            (rules.skipVisible ? 16u : 0u) | (rules.windowButtonsVisible ? 32u : 0u) |
            (rules.volumeVisible ? 64u : 0u) | (rules.informationVisible ? 128u : 0u) |
            (rules.artworkVisible ? 256u : 0u) | (rules.rightCommandsVisible ? 512u : 0u)};
}

#include "../src/playback_controller.h"
#include <cstdio>
#include <cstdlib>

namespace {
using namespace media;
void check(bool value, const char* what) {
    if (!value) { std::fprintf(stderr, "FAIL %s\n", what); std::exit(1); }
}

struct Fixture final : Backend {
    Snapshot state;
    inline static std::optional<diagnostic::Origin> rejectOpen;
    inline static std::wstring message;
    bool full = false, refuseSeek = false, delayed = false;
    BackendRetirement retirement = BackendRetirement::useShutdown;
    int seeks = 0;
    const wchar_t* id() const override { return L"directshow"; }
    const wchar_t* name() const override { return id(); }
    bool open(const std::wstring& path, HWND, HWND, std::wstring& error) override {
        if (rejectOpen) {
            openingOrigin_ = *rejectOpen;
            rejectOpen.reset();
            error = message;
            return false;
        }
        state.path = path; state.duration = 200; state.status = Status::playing;
        return true;
    }
    Snapshot poll() override { return state; }
    void play() override { state.status = Status::playing; }
    void pause() override { state.status = Status::paused; }
    void stop() override { state.status = Status::stopped; }
    void seek(double seconds) override { ++seeks; if (!delayed) state.position = seconds; }
    void volume(int level) override { state.volume = level; }
    void mute(bool muted) override { state.muted = muted; }
    void rate(double value) override { state.rate = value; }
    std::vector<Track> audioTracks() override { return {}; }
    std::vector<Track> subtitleTracks() override { return {}; }
    void audioTrack(int) override {}
    void subtitleTrack(int) override {}
    void resize(int, int) override {}
    void settings(HWND) override {}
    void shutdown() override { stop(); }
    BackendRetirement requestCooperativeRetirement() noexcept override { return retirement; }
    std::wstring lastCompletedOperation() const override { return L"test seek"; }
    CommandAdmission submitTransport(bool paused) override {
        if (full) return {Admission::busy};
        return Backend::submitTransport(paused);
    }
    CommandAdmission submitStop() override {
        if (full) return {Admission::busy};
        return Backend::submitStop();
    }
    CommandAdmission submitSeek(double seconds) override {
        if (full || refuseSeek) return {Admission::busy};
        seek(seconds);
        return {Admission::queued, 0, std::uint64_t(seeks)};
    }
    CommandAdmission submitVolume(int level) override {
        if (full) return {Admission::busy};
        return Backend::submitVolume(level);
    }
    CommandAdmission submitMute(bool muted) override {
        if (full) return {Admission::busy};
        return Backend::submitMute(muted);
    }
    CommandAdmission submitRate(double value) override {
        if (full) return {Admission::busy};
        return Backend::submitRate(value);
    }
};
Fixture* active = nullptr;
int engines = 0;
auto create() {
    auto result = std::make_unique<Fixture>();
    active = result.get();
    ++engines;
    return result;
}
}
namespace media {
std::unique_ptr<Backend> makeMpc(const std::filesystem::path&, const std::filesystem::path&) { return create(); }
std::unique_ptr<Backend> makeDirectShow(const std::filesystem::path&) { return create(); }
std::unique_ptr<Backend> makeVlc(const std::filesystem::path&) { return create(); }
}
int main() {
    HWND owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(owner != nullptr, "message-only fixture");
    PlaybackController p(std::filesystem::current_path());
    auto pending = [&] { return p.seekAcknowledgement().intent(p.seekContext(GetTickCount64())); };
    std::wstring error;
    check(!p.seek(5.) && !pending(), "seek without backend refused");
    {
        PlaybackController replay(std::filesystem::current_path());
        check(replay.open(L"reopen.mkv", owner, owner, L"directshow", error), "open for stop and replay");
        replay.poll();
        check(replay.stop(true) && !replay.backend() && replay.poll().status == Status::stopped,
              "explicit stop releases the stopped graph");
        check(replay.play() && replay.backend() && replay.poll().path == L"reopen.mkv",
              "replay after released graph retains the intended source");
    }
    check(!p.rate(.249) && p.rate(.25) && p.rate(4.) && !p.rate(4.001), "controller rate boundaries");
    check(p.volume(21) && p.mute(true) && p.open(L"first.mkv", owner, owner, L"directshow", error),
          "seed and open");
    check(active->state.volume == 21 && active->state.muted && active->state.rate == 4.,
          "settings before first poll");
    p.poll();
    const auto initial = p.generation();
    active->full = true;
    check(p.seek(41.).status == Admission::busy && !pending() && !active->seeks, "no phantom acknowledgement");
    check(p.play().status == Admission::busy && !p.play(), "resume exposes temporary refusal as false");
    check(!p.stop() && p.generation() == initial, "refused stop preserves generation");
    check(!p.volume(50) && !p.mute(false) && !p.rate(1.5) && p.playbackRate() == 4., "refused settings");
    check(p.open(L"next.mkv", owner, owner, L"directshow", error), "replace after refusal");
    check(active->state.volume == 21 && active->state.muted && active->state.rate == 4.,
          "no rejected preference inherited");
    p.poll();
    active->delayed = true;
    auto accepted = p.seek(41.);
    check(accepted && accepted.generation == p.generation() && accepted.token == 1 && pending() == 41.,
          "drain and retry arms exactly one acknowledgement");
    active->full = true;
    check(!p.seek(88.) && pending() == 41., "rejected request preserves prior accepted target");
    active->full = false;
    active->state.position = 41.;
    SeekAcknowledgementObservation observed;
    p.poll(&observed);
    check(observed == SeekAcknowledgementObservation::acknowledged && !pending(), "target observed");
    std::puts("PASS rate boundaries, refused settings, no inherited rejection, delayed seek and retry");
    active->retirement = BackendRetirement::pending;
    const auto prior = engines;
    check(p.switchBackend(L"vlc", error) && p.retiring(), "deferred switch");
    const auto deferred = p.seek(76.);
    check(deferred.status == Admission::deferred && deferred.generation == p.generation() && !pending(),
          "deferred seek bound to replacement generation");
    check(p.volume(35).status == Admission::deferred && p.mute(false).status == Admission::deferred &&
          p.rate(.5).status == Admission::deferred, "defer controls for new generation");
    p.poll();
    check(engines == prior, "no concurrent engine");
    active->retirement = BackendRetirement::useShutdown;
    p.poll();
    check(engines == prior + 1 && active->state.volume == 35 && !active->state.muted && active->state.rate == .5,
          "new engine seeded after confirmed exit");
    active->refuseSeek = true;
    const auto warning = p.poll();
    check(!p.restoring() && !active->seeks && !pending() && !warning.error.empty() &&
          warning.status == Status::playing, "deferred refusal has a terminal warning and no phantom seek");
    check(p.poll().error.empty(), "no repeated warning");
    active->refuseSeek = false;
    check(p.seek(76.) && active->seeks == 1 && p.poll().position == 76., "retry after restore");
    check(p.switchBackend(L"mpc", error), "replacement");
    check(p.seek(60.).status == Admission::deferred && !pending(), "defer before first playing observation");
    active->delayed = true;
    p.poll();
    check(p.restoring() && pending() == 60. && active->seeks == 1, "arm after restore admission");
    active->state.position = 60.;
    p.poll();
    check(!p.restoring() && !pending(), "restored seek observed");
    std::puts("PASS generation-bound deferred seek, refusal, warning, retry, handoff controls and acknowledgement");
    const auto last = engines;
    active->retirement = BackendRetirement::pending;
    p.requestShutdown();
    active->retirement = BackendRetirement::overdue;
    const auto overdue = p.poll();
    check(overdue.status == Status::error && overdue.error.find(L"test seek") != std::wstring::npos &&
          p.retiring() && p.backend() == active && !p.open(L"blocked.mkv", owner, owner, L"mpc", error) &&
          engines == last, "quarantined backend reports last completion and blocks replacement");
    active->retirement = BackendRetirement::useShutdown;
    p.poll();
    check(!p.backend() && !p.retiring() && engines == last, "exit releases final ownership");
    using namespace media::diagnostic;
    auto reject = [&](const wchar_t* engine, Origin origin, const wchar_t* message, StartupFailure expected) {
        Fixture::message = message;
        Fixture::rejectOpen = origin;
        check(!p.open(L"fixture.mkv", owner, owner, engine, error), "immediate refusal");
        check(p.startupFailure() == expected && p.hostStartupFailed() == (expected == StartupFailure::host) &&
              p.poll().error == message && p.poll().origin == origin, "typed failure independent of wording");
        const auto record = p.diagnostics().current(p.generation());
        check(record && record->origin.code == origin.code && record->origin.domain == origin.domain,
              "preserve original native error domain and code");
    };
    const auto missing = Origin{Cause::runtimeMissing, File::directshow, 200, "fixture", Code::win32, ERROR_MOD_NOT_FOUND};
    reject(L"directshow", missing, L"Arbitrary text", StartupFailure::host);
    reject(L"directshow", missing, L"Different description", StartupFailure::host);
    reject(L"mpc", missing, L"Arbitrary text", StartupFailure::other);
    reject(L"directshow", {Cause::sourceRejected, File::directshow, 201, "fixture", Code::hresult, 0x80004005u},
           L"An app-local filter or its dependency could not be loaded.", StartupFailure::source);
    reject(L"directshow", {Cause::decoderOrOutput, File::directshow, 202, "fixture"},
           L"No supported stream", StartupFailure::decoder);
    reject(L"vlc", {Cause::workerLaunch, File::isolatedVlc, 203, "fixture", Code::win32, ERROR_ACCESS_DENIED},
           L"Cannot launch the isolated VLC worker (2).", StartupFailure::other);
    reject(L"vlc", {Cause::workerLaunch, File::isolatedVlc, 204, "fixture", Code::win32, ERROR_BAD_EXE_FORMAT},
           L"Wrong format", StartupFailure::host);
    check(!p.open(L"", owner, owner, L"vlc", error) && !p.hostStartupFailed(), "invalid input clears prior category");
    check(p.open(L"fixture.mkv", owner, owner, L"vlc", error), "asynchronous open accepted");
    active->state.status = Status::error;
    active->state.error = L"Translated timeout";
    active->state.origin = {Cause::workerTimeout, File::isolatedVlc, 205, "fixture"};
    active->retirement = BackendRetirement::pending;
    check(p.poll().status == Status::error && p.hostStartupFailed() && p.retiring(), "async host failure");
    const auto beforeFallback = engines;
    check(p.open(L"fixture.mkv", owner, owner, L"directshow", error) && engines == beforeFallback &&
          !p.hostStartupFailed(), "alternative held until retirement");
    active->retirement = BackendRetirement::useShutdown;
    p.poll();
    check(p.poll().status == Status::playing && engines == beforeFallback + 1, "one replacement after retirement");
    active->state.status = Status::error;
    active->state.origin = missing;
    active->state.error = L"Failure after playing";
    check(p.poll().status == Status::error && !p.hostStartupFailed(), "late fault cannot trigger startup fallback");
    std::puts("PASS typed startup eligibility, changed wording, native error codes, async retirement and late fault");
    DestroyWindow(owner);
    std::puts("PASS quarantined engine ownership and overdue operation detail");
}

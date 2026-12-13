// Headless adapter for the controller's actual restore, poll and replacement logic.
// Only this test translation unit replaces the IsWindow guard and factory.
// The separate DirectShow translation unit uses the project's existing inert hook.
#include "../src/playback_controller.h"
#include "../src/directshow_backend.h"
#include <cstdio>
#include <cstdlib>
namespace media { std::unique_ptr<Backend> fixtureDirectShow(const std::filesystem::path&); }
#define IsWindow(token) ((token) != nullptr)
#define makeDirectShow fixtureDirectShow
#include "../src/playback_controller.cpp"
#undef makeDirectShow
#undef IsWindow

using namespace media;
using namespace media::directshow_detail;
namespace {
void check(bool ok, const char* label) {
    if (!ok) { std::fprintf(stderr, "FAIL %s\n", label); std::exit(1); }
}
struct Fixture : Backend {
    std::unique_ptr<Backend> worker;
    bool closed = false;
    unsigned polls = 0;
    const wchar_t* id() const override { return L"directshow"; }
    const wchar_t* name() const override { return id(); }
    bool open(const std::wstring& path, HWND, HWND, std::wstring&) override {
        // C is a clean replacement. No player window, devices, source files,
        // decoders, or renderer are used by any of the three sessions.
        if (path == L"C.mkv") return true;
        worker = makeDirectShow(std::filesystem::current_path());
        worker->setDiagnosticSink(diagnosticSink_);
        return directShowTestControlBatch(*worker);
    }
    Snapshot poll() override {
        ++polls;
        if (worker) return worker->poll();
        Snapshot clean;
        clean.status = closed ? Status::stopped : Status::paused;
        return clean;
    }
    void shutdown() override { if (worker) worker->shutdown(); closed = true; }
    // The inert NativeGraph has no transport interface. Do not issue real
    // startup/restoration operations to it. The injected batch tests real
    // savePng, silent volume and resize on that graph.
    void play() override {}
    void pause() override {}
    void stop() override {}
    void seek(double) override {}
    void volume(int) override {}
    void mute(bool) override {}
    void rate(double) override {}
    std::vector<Track> audioTracks() override { return {}; }
    std::vector<Track> subtitleTracks() override { return {}; }
    void audioTrack(int) override {}
    void subtitleTrack(int) override {}
    void resize(int, int) override {}
    void settings(HWND) override {}
};
Result take(Backend& worker, uint64_t seq, Kind kind, Outcome outcome) {
    const auto deadline = GetTickCount64() + 4000;
    for (;;) {
        std::uint64_t missed = 0;
        if (auto result = directShowCommandAfter(worker, seq-1, missed)) {
            check(!missed && result->generation == 1 && result->sequence == seq &&
                  result->token == seq && result->kind == kind &&
                  result->outcome == outcome, "worker completion identity/order");
            return *result;
        }
        check(GetTickCount64() < deadline, "worker completion deadline");
        Sleep(1);
    }
}
Result batch(Fixture& fixture) {
    auto& w = *fixture.worker;
    take(w, 1, Kind::testSilentGraph, Outcome::applied);
    auto rejection = take(w, 2, Kind::snapshot, Outcome::failed);
    take(w, 3, Kind::volume, Outcome::applied);
    take(w, 4, Kind::resize, Outcome::applied);
    // A command admitted after result 4 can only execute in a later batch.
    // This ensures prior publish without consuming the pending warning.
    directShowTestHold(w, 0);
    take(w, 5, Kind::testHold, Outcome::applied);
    check(fixture.polls == 0, "no accidental pre-consumption");
    return rejection;
}
uint64_t verifyJournal(PlaybackController& p, const Result& rejection, uint64_t after) {
    uint64_t missed = 0;
    auto e = p.diagnostics().next(after, missed);
    auto origin = rejection.origin;
    check(origin.published && origin.file == diagnostic::File::directshow &&
          origin.severity == diagnostic::Severity::warning &&
          origin.cause == diagnostic::Cause::transportRejected, "warning provenance");
    origin.published = false;
    check(e && e->origin == origin && e->engine == 2 && e->generation == p.generation()
          && e->sequence == after+1 && !missed && !p.diagnostics().next(e->sequence, missed),
          "one correlated diagnostic for rejected command");
    return e->sequence;
}
}
namespace media {
std::unique_ptr<Backend> fixtureDirectShow(const std::filesystem::path&) { return std::make_unique<Fixture>(); }
std::unique_ptr<Backend> makeVlc(const std::filesystem::path&) { std::abort(); }
std::unique_ptr<Backend> makeMpc(const std::filesystem::path&,const std::filesystem::path&) { std::abort(); }
}
int main() {
    PlaybackController p(std::filesystem::current_path());
    std::wstring error;
    int sentinel = 0;
    const auto opaque = reinterpret_cast<HWND>(&sentinel);
    auto open = [&](const wchar_t* source, uint64_t generation) -> Fixture& {
        check(p.open(source, opaque, opaque, L"directshow", error) && p.generation() == generation &&
              p.backend() && !p.retiring() && p.restoring(), "controller source transition");
        return static_cast<Fixture&>(*p.backend());
    };
    auto& a = open(L"A.mkv", 1);
    auto failed = batch(a);
    auto visible = p.poll();
    check(a.polls == 2 && !p.restoring() && visible.path == L"A.mkv" && visible.volume == 15 &&
          visible.status == Status::paused && visible.origin == failed.origin &&
          visible.error.find(L"Audio-only") != std::wstring::npos, "restore double poll preserved primary warning");
    for (int i=0; i<100; ++i) {
        auto clean=p.poll();
        check(clean.status == Status::paused && clean.volume == 15 &&
              clean.error.empty() && !clean.origin, "warning consumed exactly once");
    }
    auto cursor = verifyJournal(p, failed, 0);
    std::printf("PASS generation=1 snapshot=2 failed volume=3 applied resize=4 applied controller_warnings=1 restore_reads=2 clean_polls=100 journal=1 origin_line=%u\n",failed.origin.line);
    // Additional case: deliberately repeat the same rejected operation with a
    // unique token and a successful state change on the same media generation.
    directShowTestQueueSnapshot(*a.worker);
    auto volume = a.worker->submitVolume(31);
    check(volume && volume.token == 7, "second volume admitted");
    auto second = take(*a.worker, 6, Kind::snapshot, Outcome::failed);
    take(*a.worker, 7, Kind::volume, Outcome::applied);
    directShowTestHold(*a.worker, 0);
    take(*a.worker, 8, Kind::testHold, Outcome::applied);
    auto again = p.poll();
    check(again.status == Status::paused && again.volume == 31 && again.origin == second.origin
          && again.error == visible.error && p.poll().error.empty(), "second rejection separately consumed");
    uint64_t missed = 0;
    const bool separate = bool(p.diagnostics().next(cursor, missed));
    if (separate) cursor = verifyJournal(p,second,cursor);
    std::printf("%s generation=1 snapshot=6 failed volume=7 applied controller_warnings=2 journal=%llu\n",
                separate ? "PASS" : "GAP same-origin repeat collapsed", (unsigned long long)cursor);
    auto& b = open(L"B.mkv", 2);
    auto stale = batch(b);
    cursor = verifyJournal(p, stale, cursor);
    check(!b.polls, "B warning pending before replacement");
    open(L"C.mkv", 3);
    for (int i=0;i<100;++i) {
        auto c = p.poll();
        check(c.path == L"C.mkv" && c.status == Status::paused && c.error.empty() && !c.origin,
              "no B warning in C");
    }
    check(!p.diagnostics().current(3) && p.diagnostics().current(2) &&
          p.diagnostics().current(1) && !p.diagnostics().next(cursor,missed) && !missed,
          "historical events retained without new generation contamination");
    std::puts("PASS unconsumed generation=2 replaced by clean generation=3 clean_polls=100 retained_prior_generations=2");
    p.shutdown();
    return separate ? 0 : 3;
}

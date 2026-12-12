#include "../src/directshow_backend.h"
#include "../src/directshow_text_subtitles.h"
#include <cstdio>
#include <cstdlib>
#include <map>

namespace {
using namespace media;
using namespace media::directshow_detail;
void check(bool value, const char* what) {
    if (!value) { std::fprintf(stderr, "FAIL %s\n", what); std::exit(1); }
}
template<class Test> void waitFor(Test ready, const char* what) {
    const auto deadline = GetTickCount64() + 3000;
    while (!ready()) {
        check(GetTickCount64() < deadline, what);
        Sleep(2);
    }
}
void pressureMatrix() {
    unsigned cases = 0;
    for (auto kind : {Kind::open, Kind::play, Kind::pause, Kind::seek, Kind::volume, Kind::mute, Kind::rate,
                      Kind::audio, Kind::subtitle, Kind::subtitleFile, Kind::subtitleDelay, Kind::navigation,
                      Kind::chapter, Kind::snapshot}) {
        for (int depth : {63, 64, 65}) for (bool preview : {false, true}) {
            std::deque<Command> queue;
            std::optional<Command> geometry;
            std::uint64_t next = 0;
            auto put = [&](Kind action, Command* replaced = nullptr) {
                Command cmd{action, {}};
                cmd.generation = 5;
                cmd.token = ++next;
                return enqueueCommand(queue, std::move(cmd), &geometry, replaced);
            };
            check(put(kind), "admit one-off action");
            const int ordinary = std::min(64, depth);
            while (int(queue.size()) < ordinary - int(preview)) check(put(Kind::pause), "fill");
            if (preview) check(put(Kind::preview), "admit preview");
            if (depth == 65) check(put(Kind::stop), "admit reserved stop");
            check(put(Kind::resize), "independent geometry slot");
            const auto replacedResize = geometry->token;
            Command replaced{};
            check(put(Kind::resize, &replaced) && replaced.token == replacedResize &&
                  queue.size() == std::size_t(depth) && geometry->token == next, "coalesce only resize");
            const bool accepted = put(Kind::seek, &replaced);
            check(accepted == (depth == 63 || (depth == 64 && preview)), "capacity and trailing preview");
            if (preview && accepted) check(replaced.kind == Kind::preview, "only trailing preview replaced");
            check(queue.front().token == 1 && queue.front().kind == kind &&
                  std::count_if(queue.begin(), queue.end(), [](const auto& c){return c.token == 1;}) == 1,
                  "one-off survived once");
            check(put(Kind::stop) && queue.back().kind == Kind::stop && queue.size() <= 65, "stop reserve");
            ++cases;
        }
    }
    CommandHistory history;
    for (std::uint64_t index = 1; index <= 260; ++index) {
        Command c{Kind::snapshot, {}};
        c.token = index;
        history.finish(c, Outcome::applied);
    }
    std::uint64_t missed = 0;
    const auto first = history.next(0, missed);
    check(first && first->sequence == 5 && first->token == 5 && missed == 4, "bounded history overrun");
    std::printf("PASS %u capacity cases, reserved stop, geometry slot, completion overrun\n", cases);
}

void heldWorker() {
    auto player = makeDirectShow(std::filesystem::current_path());
    check(!player->submitRate(.249) && player->submitRate(.25) && player->submitRate(4.) &&
          !player->submitRate(4.001) && player->submitVolume(22) && player->submitMute(true),
          "pre-open rate boundaries and preference seed");
    directShowTestHold(*player, 400);
    waitFor([&] { return directShowTestIsHolding(*player); }, "worker barrier");
    for (int i = 0; i < 63; ++i) check(player->submitPaused(true), "sealed pause");
    const auto seek = player->submitSeek(9);
    check(seek && seek.token && player->submitSeek(10).status == Admission::busy &&
          !player->submitVolume(80) && !player->submitRate(2) && !player->submitMute(false) &&
          !player->submitAudioTrack(5) && !player->submitSubtitleTrack(4) && !player->submitChapter(1) &&
          !player->scrub(11, true) && player->submitScrub(11, true).status == Admission::busy &&
          player->submitTransport(false).status == Admission::busy &&
          player->submitScrub(NAN, true).status == Admission::rejected, "bounded worker propagates refusal");
    player->resize(200, 120);
    player->resize(300, 160);
    const auto stop = player->submitStop();
    check(stop && !player->submitPaused(false), "reserved stop prevents overtaking");
    const auto state = player->poll();
    check(state.volume == 22 && state.muted && state.rate == 4., "refusal preserves settings");
    std::map<std::uint64_t, Result> results;
    std::uint64_t sequence = 0, missed = 0;
    waitFor([&] {
        while (auto r = directShowCommandAfter(*player, sequence, missed)) {
            check(!missed && r->sequence == sequence + 1 && results.emplace(r->token, *r).second,
                  "one terminal result per accepted token");
            sequence = r->sequence;
        }
        return results.size() == stop.token;
    }, "terminal results after drain");
    check(results.at(seek.token).outcome == Outcome::cancelled &&
          results.at(stop.token).outcome == Outcome::cancelled &&
          results.at(seek.token + 1).outcome == Outcome::superseded,
          "no graph cancels sealed actions explicitly, earlier geometry superseded");
    check(player->submitSeek(10), "retry after drain");
    player->shutdown();
    std::printf("PASS stalled worker refused seek/settings/tracks at capacity, %zu unique outcomes and retry\n",
                results.size());
}

void batchWarnings() {
    auto player = makeDirectShow(std::filesystem::current_path());
    auto journal = std::make_shared<diagnostic::History>();
    player->setDiagnosticSink({journal, 23, 2});
    std::uint64_t sequence = 0, missed = 0;
    auto submit = [&](unsigned generation) {
        check(directShowTestControlBatch(*player), "inject inert graph followed by failed snapshot and two successes");
        const auto end = sequence + 4;
        int failures = 0, applied = 0;
        waitFor([&] {
            while (auto result = directShowCommandAfter(*player, sequence, missed)) {
                check(!missed && result->generation == generation, "generation-bound completion");
                sequence = result->sequence;
                if (result->outcome == Outcome::failed) {
                    ++failures;
                    check(result->kind == Kind::snapshot && result->origin.published &&
                          result->origin.severity == diagnostic::Severity::warning, "snapshot warning provenance");
                } else if (result->outcome == Outcome::applied) ++applied;
            }
            return sequence == end;
        }, "batch completed");
        check(failures == 1 && applied == 3, "exactly one failure in batch");
    };
    auto drain = [&] {
        int displayed = 0;
        waitFor([&] {
            auto state = player->poll();
            if (!state.error.empty()) {
                ++displayed;
                check(state.error.find(L"Audio-only") != std::wstring::npos && state.origin.published,
                      "specific warning survives success");
            }
            return state.status == Status::paused && state.volume == 15;
        }, "paused transport remains available");
        check(displayed == 1 && player->poll().error.empty(), "present one warning only");
    };
    submit(1); drain();
    const auto first = journal->next(0, missed);
    check(first && first->generation == 23 && first->origin.file == diagnostic::File::directshow &&
          first->origin.cause == diagnostic::Cause::transportRejected && !journal->next(first->sequence, missed),
          "one diagnostic warning for first failed command");
    submit(2); // do not poll this generation
    submit(3); drain();
    check(player->lastCompletedOperation() == L"video resize", "last successful operation retained");
    player->shutdown();
    std::puts("PASS failed snapshot then volume and resize, one poll warning, native origin, stale generation discarded");
}

void startupAudio() {
    int attempts = 0;
    auto reject = [&]() -> HRESULT { ++attempts; return E_ACCESSDENIED; };
    check(SUCCEEDED(applyGraphVolume(false, reject)) && attempts == 0, "silent graph skips audio interface");
    check(FAILED(applyGraphVolume(true, reject)) && attempts == 1, "failed initial audio cannot reach Run");
    check(FAILED(applyGraphVolume(true, []{return E_NOINTERFACE;})) &&
          FAILED(applyGraphVolume(true, []{return S_FALSE;})), "missing and ineffective audio rejected");
    check(SUCCEEDED(applyGraphVolume(true, []{return S_OK;})), "successful application permits Run");
    std::puts("PASS injected initial audio fail, absent interface, ineffective level, silent graph and success");
}

void captions(const std::filesystem::path& file) {
    using media::text_subtitles::Timeline;
    Timeline t;
    std::uint64_t cursor = 0;
    check(!t.update(0, cursor), "no repeated empty text");
    t.select(0);
    t.receive(0, 5, L"first");
    t.receive(1, 2, L"short");
    check(t.update(0, cursor) == L"first" && cursor, "first text");
    for (int i=0; i<10000; ++i) check(!t.update(.5, cursor), "unchanged caption");
    check(t.update(1.5, cursor) == L"short" && t.update(2.5, cursor) == L"first", "overlap and return");
    t.delay(1);
    check(!t.update(5.5, cursor) && t.update(6, cursor) == L"" && !t.update(7, cursor),
          "delay, clear once and no stale cue");
    t.delay(0);
    check(t.update(.25, cursor) == L"first", "reverse seek");
    check(t.external(file) && t.update(.25, cursor) == L"external" && !t.update(.25, cursor),
          "external track visible once");
    t.select(0);
    check(t.update(.25, cursor) == L"first", "embedded track restored");
    Timeline reopened;
    reopened.select(0);
    check(reopened.update(.25, cursor) == L"" && !cursor, "reopen clears previous text");
    reopened.receive(0, 5, L"first");
    check(reopened.update(.25, cursor) == L"first", "reopened timeline has fresh cue identity");
    reopened.flush();
    check(reopened.update(.25, cursor) == L"" && !reopened.update(.25, cursor), "flush clears once");
    std::puts("PASS 10000 unchanged cue polls, overlaps, delay, clear, reverse, external switch and reopen");
}
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    pressureMatrix();
    heldWorker();
    batchWarnings();
    startupAudio();
    captions(argv[1]);
}

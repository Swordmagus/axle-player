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

void localPrefetch() {
    struct Splitter {
        DWORD packets = 350, mib = 256;
        int calls = 0;
        bool refuse = false;
        DWORD GetMaxQueueSize() { return packets; }
        DWORD GetMaxQueueMemSize() { return mib; }
        HRESULT SetMaxQueueSize(DWORD value) {
            ++calls;
            if (refuse) return E_NOTIMPL;
            packets = value;
            return S_FALSE; // runtime-only LAV does not persist settings
        }
        HRESULT SetMaxQueueMemSize(DWORD value) {
            ++calls;
            if (refuse) return E_NOTIMPL;
            mib = value;
            return S_FALSE;
        }
    } settings;
    configureLocalPrefetch(settings, false);
    check(!settings.calls && settings.packets == 350 && settings.mib == 256, "no nonlocal prefetch change");
    configureLocalPrefetch(settings, true);
    check(settings.calls == 2 && settings.packets == 100 && settings.mib == 32, "fixed-drive runtime queue hints");
    settings.packets = 80;
    settings.mib = 8;
    configureLocalPrefetch(settings, true);
    check(settings.calls == 2 && settings.packets == 80 && settings.mib == 8, "strict limits never raised");
    settings = {};
    settings.refuse = true;
    configureLocalPrefetch(settings, true);
    check(settings.calls == 2 && settings.packets == 350 && settings.mib == 256, "refusal leaves splitters usable");
    std::puts("PASS fixed-file splitter packet and per-pin MiB hints, stricter limits and refusal");
}

void indexedCaptions() {
    using bitmap_subtitles::IndexedPicture;
    text_subtitles::Timeline timeline;
    timeline.select(0);
    auto first = std::make_unique<IndexedPicture>(1280, 720);
    const auto* header = &first->header;
    std::uint8_t rows[] = {0, 1, 2, 0xff, 3, 2, 255, 0xff};
    const std::uint32_t colors[] = {0x00123456, 0x33775511, 0x88765432, 0xffabcdef};
    const auto* palette = reinterpret_cast<const std::uint8_t*>(colors);
    check(!first->append(1279, 0, 3, 2, rows, 4, palette, 4) &&
          !first->append(0, 0, 3, 2, rows, 2, palette, 4) &&
          !first->append(0, 0, 3, 2, rows, SIZE_MAX, palette, 4) &&
          !first->append(0, 0, 3, 2, rows, 4, palette, 257) &&
          !first->append(0, 0, UINT32_MAX, 2, rows, 4, palette, 4), "bounded palette, rectangle and stride");
    check(first->append(12, 31, 3, 2, rows, 4, palette, 4) && first->pixels() == 6,
          "indexed rows exclude stride padding");
    std::fill(std::begin(rows), std::end(rows), 0);
    timeline.receive({1, 9, std::move(first)});
    auto active = timeline.bitmapAt(2);
    check(active && active->regions.size() == 1 && active->width == 1280 && active->height == 720 &&
          active->regions[0].x == 12 && active->regions[0].y == 31 &&
          active->regions[0].width == 3 && active->regions[0].height == 2, "placement and dimensions");
    const std::vector<std::uint32_t> expected{colors[0], colors[1], colors[2], colors[3], colors[2], 0};
    check(active->regions[0].bgra == expected, "exact BGRA and alpha, invalid palette entry transparent");
    for (int i = 0; i < 10000; ++i) {
        auto same = timeline.bitmapAt(2, active->serial);
        check(same.get() == header && same->regions.empty(), "no new allocation or BGRA on unchanged cue");
    }
    timeline.receive({3, 9, {}});
    check(!timeline.bitmapAt(4), "explicit clear overrides previous subtitle");
    timeline.delay(2);
    const auto previous = timeline.bitmapAt(4);
    check(previous && previous->serial == active->serial && previous->regions[0].bgra == expected,
          "reverse lookup and delay preserve the image");
    timeline.flush();
    check(!timeline.bitmapAt(4) && active->regions[0].bgra == expected, "flush preserves reader-owned pixels");
    timeline.delay(0);
    std::vector<std::uint8_t> plane(1024 * 1024, 3);
    std::weak_ptr<const bitmap_subtitles::Picture> oldest, retained;
    for (int i = 0; i < 13; ++i) {
        auto image = std::make_unique<IndexedPicture>(1024, 1024);
        auto* metadata = &image->header;
        check(image->append(0, 0, 1024, 1024, plane.data(), 1024, palette, 4), "full indexed plane");
        timeline.receive({double(i), double(i + 1), std::move(image)});
        if (i == 0) oldest = timeline.bitmapAt(.5, metadata->serial);
        if (i == 1) retained = timeline.bitmapAt(1.5, metadata->serial);
        if (i == 11) check(!oldest.expired(), "12 Mi pixels retained");
    }
    check(oldest.expired() && !retained.expired(), "13th Mi pixel evicts exactly one image");
    timeline.retire();
    timeline.select(0);
    timeline.receive(1, 9, L"late");
    check(retained.expired() && !timeline.bitmapAt(2) && timeline.at(2).empty(), "retirement drains and seals cues");
    std::puts("PASS indexed subtitles, exact alpha, no expansion on 10000 unchanged polls, 12 Mi pixels and retirement");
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
    localPrefetch();
    indexedCaptions();
    captions(argv[1]);
}

#include "../src/directshow_backend.h"
#include <cstdio>
#include <cstdlib>

namespace {
using namespace media;
void check(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "FAIL %s\n", message); std::exit(1); }
}

void trial(DWORD holdMs) {
    auto player = makeDirectShow(std::filesystem::current_path());
    directShowTestHold(*player, holdMs);
    const auto deadline = GetTickCount64() + 3000;
    while (!directShowTestIsHolding(*player) && GetTickCount64() < deadline) Sleep(1);
    check(directShowTestIsHolding(*player), "worker hold has started");

    const auto start = GetTickCount64();
    check(player->requestCooperativeRetirement() == BackendRetirement::pending, "quarantine pending");
    const auto first = GetTickCount64() - start;
    std::wstring error;
    check(!player->open(L"unused.mp4", nullptr, nullptr, error) &&
          error.find(L"previous graph") != std::wstring::npos, "replacement cannot overtake old worker");
    check(!player->submitSeek(5.) && !player->submitRate(2.), "quarantined worker refuses controls");
    ULONGLONG overdue = 0, maximum = first;
    int calls = 0;
    while (true) {
        const auto before = GetTickCount64();
        const auto state = player->requestCooperativeRetirement();
        const auto now = GetTickCount64();
        maximum = std::max(maximum, now - before);
        ++calls;
        if (state == BackendRetirement::useShutdown) break;
        if (state == BackendRetirement::overdue && !overdue) overdue = now - start;
        check(now - start <= holdMs + 2000, "worker has not signaled");
        Sleep(10);
    }
    const auto signalled = GetTickCount64() - start;
    player->shutdown();
    check(player->poll().status == Status::stopped, "joined worker reached stopped state");
    player.reset();
    const auto done = GetTickCount64() - start;
    std::printf("hold=%lu request=%llu overdue=%llu signal=%llu joined=%llu max_poll=%llu calls=%d ms\n",
                holdMs, first, overdue, signalled, done, maximum, calls);
    check(maximum < 300 && calls > 25, "poll remained responsive");
    check(signalled + 100 >= holdMs && done - signalled < 300, "join follows confirmed worker exit");
    check(!overdue || overdue >= 8000, "no early overdue notification");
    if (holdMs < 8000) check(!overdue, "short delay completes before the budget");
    if (holdMs > 8000) check(overdue != 0, "overdue is reported while the worker is alive");
    // At the exact deadline the worker may signal before the next sample.
}
}
int main() {
    for (auto hold : {7750u, 8000u, 8250u}) trial(hold);
    std::puts("PASS bounded request and polling, exclusive retirement and confirmed join");
}

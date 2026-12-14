#include "../src/directshow_backend.h"
#include <cstdio>
#include <cstdlib>

namespace {
void check(bool condition, const char* message) {
    if (!condition) { std::fprintf(stderr,"FAIL %s\n",message); std::exit(1); }
}
void failedMessageWait() {
    // The first three simulated message waits fail while the owned thread
    // cannot exit. The fallback must neither release it nor require a window.
    HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    check(release != nullptr, "create join barrier");
    HANDLE worker = CreateThread(nullptr, 0, [](void* barrier) -> DWORD {
        return WaitForSingleObject(barrier, 4000);
    }, release, 0, nullptr);
    check(worker != nullptr, "start join fixture");
    int attempts = 0;
    media::directshow_detail::joinWorker(worker, [&] {
        if (++attempts == 4) SetEvent(release);
        return false;
    });
    DWORD status = STILL_ACTIVE;
    check(attempts >= 4 && WaitForSingleObject(worker, 0) == WAIT_OBJECT_0 &&
          GetExitCodeThread(worker, &status) && status == WAIT_OBJECT_0,
          "failure of the pumped wait requires confirmed native exit");
    CloseHandle(worker);
    CloseHandle(release);
    std::puts("PASS failed message waits retained the worker until native exit");
}
}

int main() {
    failedMessageWait();
    using media::directshow_detail::snapshotLayout;
    BITMAPINFOHEADER dib{};
    dib.biSize=sizeof(dib);
    dib.biWidth=640;
    dib.biHeight=-360;
    dib.biBitCount=32;
    dib.biCompression=BI_RGB;
    constexpr auto bytes=sizeof(dib)+640u*360u*4u;
    const auto layout=snapshotLayout(dib,bytes);
    check(layout && layout->width==640 && layout->height==360 && layout->stride==2560,
          "valid top-down BGRA snapshot");
    check(!snapshotLayout(dib,bytes-1),"truncated snapshot rejected");
    auto invalid=dib;
    invalid.biSize=0;
    check(!snapshotLayout(invalid,bytes),"undersized header rejected");
    invalid=dib;
    invalid.biWidth=LONG_MAX;
    check(!snapshotLayout(invalid,bytes),"overlarge stride rejected");
    invalid=dib;
    invalid.biHeight=LONG_MIN;
    check(!snapshotLayout(invalid,bytes),"overlarge height rejected before negation");
    // Exercise the real graph worker's apartment and lifetime without opening
    // media or creating a video window. Only the stalled native call is injected.
    auto backend=media::makeDirectShow(std::filesystem::current_path());
    check(media::directShowTestFailedStartup(*backend),"nonstandard startup failure closes the native worker");
    media::directShowTestHold(*backend,10000);
    auto deadline=GetTickCount64()+2500;
    while (!media::directShowTestIsHolding(*backend) && GetTickCount64()<deadline) Sleep(1);
    check(media::directShowTestIsHolding(*backend),"worker entered test hold");
    const auto queued = backend->submitSeek(15);
    check(queued && queued.token, "seek queued behind held worker");
    backend->resize(320, 180);
    const auto start=GetTickCount64();
    check(backend->requestCooperativeRetirement()==media::BackendRetirement::pending,
          "cooperative retirement retains the live worker");
    const auto first=GetTickCount64();
    check(first-start<300,"cooperative retirement does not wait for the worker");
    std::uint64_t missed = 0;
    auto cancelled = media::directShowCommandAfter(*backend, 0, missed);
    check(cancelled && !missed && cancelled->token == queued.token &&
          cancelled->outcome == media::directshow_detail::Outcome::cancelled,
          "retirement cancels a pending seek before the worker unblocks");
    auto geometry = media::directShowCommandAfter(*backend, cancelled->sequence, missed);
    check(geometry && !missed && geometry->kind == media::directshow_detail::Kind::resize &&
          geometry->outcome == media::directshow_detail::Outcome::cancelled &&
          !backend->submitSeek(16), "geometry also drained and no commands admitted");
    auto retirement=media::BackendRetirement::pending;
    while (retirement==media::BackendRetirement::pending && GetTickCount64()<start+9500) {
        Sleep(10);
        retirement=backend->requestCooperativeRetirement();
    }
    check(retirement==media::BackendRetirement::overdue,"shutdown budget expires without releasing the live worker");
    const auto overdue=GetTickCount64();
    backend->shutdown();
    check(GetTickCount64()-overdue<300 && backend->poll().status==media::Status::error,
          "shutdown reports quarantine without starting another wait");
    backend.reset();
    const auto elapsed=GetTickCount64()-start;
    check(elapsed>=9900 && elapsed<12000,"destruction joined the quarantined native thread");
    std::printf("PASS DirectShow retirement request %llu ms, overdue at %llu ms, final join at %llu ms\n",
        static_cast<unsigned long long>(first-start),static_cast<unsigned long long>(overdue-start),
        static_cast<unsigned long long>(elapsed));
    return 0;
}

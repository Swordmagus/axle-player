#include "../src/directshow_backend.h"
#include <cstdio>
#include <cstdlib>

namespace {
void check(bool condition, const char* message) {
    if (!condition) { std::fprintf(stderr,"FAIL %s\n",message); std::exit(1); }
}
}

int main() {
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
    const auto start=GetTickCount64();
    backend->shutdown();
    const auto first=GetTickCount64();
    check(first-start>=7800 && first-start<9950 && backend->poll().status==media::Status::error,
          "bounded initial shutdown and quarantine");
    backend->shutdown();
    check(GetTickCount64()-first<300,"shutdown polls retained worker without another eight-second wait");
    backend.reset();
    const auto elapsed=GetTickCount64()-start;
    check(elapsed>=9900 && elapsed<12000,"destruction joined the quarantined native thread");
    std::printf("PASS DirectShow quarantine %llu ms, final join at %llu ms\n",
        static_cast<unsigned long long>(first-start),static_cast<unsigned long long>(elapsed));
    return 0;
}

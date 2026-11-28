// Run in an x64 Visual Studio developer shell with the patched BaseClasses.
// A message-only fixture has no desktop pixels, video graph or GPU dependency.
#include <streams.h>
#include "../fitted-aspect-dispatch.h"
#include <atomic>
#include <cstdio>
#include <thread>

constexpr UINT fitMessage = WM_APP+10;
constexpr UINT graphMessage = WM_APP+11;
struct Fixture {
    CCritSec graphLock;
    FittedAspectDispatch dispatch;
    HANDLE entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE queued = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HWND window{};
    unsigned posts{}, timers{}, fits{}, contended{};
    std::atomic_bool graphServiced{};
    ~Fixture() { if (entered) CloseHandle(entered); if (queued) CloseHandle(queued); }
};

static LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto f = reinterpret_cast<Fixture*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if (f && (msg == fitMessage || (msg == WM_TIMER && wp == fitMessage))) {
        if (msg == WM_TIMER) ++f->timers; else ++f->posts;
        f->dispatch.observe(hwnd, fitMessage, msg == WM_TIMER, [&] {
            SetEvent(f->entered);
            CAutoTryLock guard(&f->graphLock);
            if (!guard) { ++f->contended; return false; }
            ++f->fits;
            return true;
        });
        return 0;
    }
    if (f && msg == graphMessage) return 17;
    if (f && msg == WM_NCDESTROY) f->dispatch.cancel(hwnd,fitMessage);
    return DefWindowProcW(hwnd,msg,wp,lp);
}

int main() {
    Fixture f;
    WNDCLASSW wc{};
    wc.lpfnWndProc=windowProc;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpszClassName=L"MediaPlayer.FittedAspectDispatchTest";
    if (!f.entered || !f.queued || !RegisterClassW(&wc)) return 1;
    f.window=CreateWindowExW(0,wc.lpszClassName,nullptr,0,0,0,0,0,HWND_MESSAGE,nullptr,wc.hInstance,&f);
    if (!f.window) return 2;
    std::thread graph([&] {
        CAutoLock guard(&f.graphLock);
        for (unsigned n=0;n<1024;++n) if (!f.dispatch.schedule(f.window,fitMessage)) return;
        SetEvent(f.queued);
        if (WaitForSingleObject(f.entered,2000)!=WAIT_OBJECT_0) return;
        DWORD_PTR result{};
        f.graphServiced=SendMessageTimeoutW(f.window,graphMessage,0,0,SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,
                                             1000,&result) && result==17;
    });
    WaitForSingleObject(f.queued,2000);
    const auto deadline=GetTickCount64()+4000;
    ULONGLONG parkedUntil{};
    while (GetTickCount64()<deadline) {
        MSG message{};
        while (PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&message);
        if (f.fits && !parkedUntil) parkedUntil=GetTickCount64()+350;
        if (parkedUntil && GetTickCount64()>=parkedUntil) break;
        MsgWaitForMultipleObjectsEx(0,nullptr,25,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
    }
    graph.join();
    DestroyWindow(f.window);
    std::printf("Graph request serviced while lock held=%d posted=%u contended=%u timer=%u fits=%u\n",
                static_cast<int>(f.graphServiced.load()),f.posts,f.contended,f.timers,f.fits);
    return !(f.graphServiced && f.posts==1 && f.contended==1 && f.timers==1 && f.fits==1);
}

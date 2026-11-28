#include "../track-query-dispatch.h"
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>

namespace {
constexpr UINT query=WM_APP+2, graphCall=WM_APP+3;
struct Fixture {
    HWND window{};
    TrackQueryDispatch dispatch;
    std::mutex graph;
    unsigned attempts{}, busy{}, catalogs{}, unavailable{}, graphCalls{};
    DWORD lastSerial{};
    bool forceBusy{};
    void run() {
        dispatch.run(window,query,[this](HWND owner,DWORD serial,bool final) {
            if (owner!=window) return true;
            ++attempts;
            std::unique_lock guard(graph,std::try_to_lock);
            if (!guard || forceBusy) {
                ++busy;
                if (!final) return false;
                ++unavailable;
            } else ++catalogs;
            lastSerial=serial;
            return true;
        });
    }
    void start(DWORD serial) { dispatch.start(window,query,window,serial); run(); }
};
LRESULT CALLBACK handler(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if (msg==WM_NCCREATE) SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto f=reinterpret_cast<Fixture*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if (f && msg==graphCall) { ++f->graphCalls; return 1; }
    if (f && msg==WM_TIMER && wp==query) { f->run(); return 0; }
    if (f && msg==WM_NCDESTROY) f->dispatch.cancel(hwnd,query);
    return DefWindowProcW(hwnd,msg,wp,lp);
}
void pump(ULONGLONG duration) {
    const auto end=GetTickCount64()+duration;
    while(GetTickCount64()<end) {
        MSG m{};
        while (PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&m);
        MsgWaitForMultipleObjectsEx(0,nullptr,10,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
    }
}
}
int main() {
    Fixture f;
    WNDCLASSW cls{};
    cls.hInstance=GetModuleHandleW(nullptr); cls.lpszClassName=L"TrackQueryLockTest"; cls.lpfnWndProc=handler;
    if (!RegisterClassW(&cls)) return 1;
    f.window=CreateWindowExW(0,cls.lpszClassName,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,cls.hInstance,&f);
    if (!f.window) return 2;
    std::atomic_bool held{}, reply{};
    std::thread graph([&] {
        std::lock_guard lock(f.graph);
        held.store(true);
        DWORD_PTR acknowledged{};
        reply=SendMessageTimeoutW(f.window,graphCall,0,0,SMTO_ABORTIFHUNG,1000,&acknowledged) && acknowledged==1;
        Sleep(110);
    });
    while(!held.load()) SwitchToThread();
    f.start(1);
    const bool deferred=f.busy==1 && !f.catalogs && !f.unavailable;
    pump(550);
    graph.join();
    const bool recovered=reply && f.graphCalls==1 && f.catalogs==1 && f.lastSerial==1 && !f.unavailable;
    f.forceBusy=true;
    f.start(2);
    pump(1250);
    const bool expired=f.unavailable==1 && f.lastSerial==2 && f.catalogs==1;
    f.start(3);
    f.forceBusy=false;
    f.start(4);
    pump(110);
    const bool replaced=f.lastSerial==4 && f.catalogs==2 && f.unavailable==1;
    f.forceBusy=true;
    f.start(5); f.dispatch.cancel(f.window,query);
    const auto count=f.attempts;
    pump(100);
    DestroyWindow(f.window);
    std::printf("deferred=%d recovered=%d expired=%d replaced=%d canceled=%d attempts=%u\n",deferred,recovered,expired,replaced,f.attempts==count,f.attempts);
    return !(deferred && recovered && expired && replaced && f.attempts==count);
}

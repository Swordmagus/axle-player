// The worker, proxy and these two deliberately slow peers use message-only
// windows. No media, renderer, visible window or installed settings are used.
#include "../src/vlc_worker.cpp"
#include "../src/isolated_vlc_backend.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>

namespace {
constexpr UINT observeQueue = WM_APP + 3;
void check(bool good, const char* what) {
    if (!good) { std::fprintf(stderr,"FAIL %s\n",what); std::exit(1); }
}
bool transmit(HWND to, HWND from, const wire::Packet& packet) {
    auto bytes=wire::encode(packet);
    COPYDATASTRUCT data{wire::magic,DWORD(bytes.size()),bytes.data()};
    DWORD_PTR accepted{};
    return SendMessageTimeoutW(to,WM_COPYDATA,reinterpret_cast<WPARAM>(from),
        reinterpret_cast<LPARAM>(&data),SMTO_ABORTIFHUNG|SMTO_BLOCK,1800,&accepted) && accepted;
}
template<class Predicate> bool until(Predicate done, DWORD timeout=5000) {
    const auto start=GetTickCount64();
    while (GetTickCount64()-start < timeout) {
        MSG msg{};
        while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
        if (done()) return true;
        Sleep(2);
    }
    return false;
}
HWND endpoint(const wchar_t* name,WNDPROC proc,void* self) {
    WNDCLASSW wc{}; wc.hInstance=GetModuleHandleW(nullptr); wc.lpfnWndProc=proc; wc.lpszClassName=name;
    check(RegisterClassW(&wc)!=0,"register test endpoint");
    auto w=CreateWindowExW(0,name,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,wc.hInstance,self);
    check(w!=nullptr,"create message-only test endpoint");
    return w;
}
struct Receiver {
    HWND worker{};
    unsigned polls{}, closed{};
    static LRESULT CALLBACK proc(HWND w,UINT m,WPARAM wp,LPARAM lp) {
        if (m==WM_NCCREATE) SetWindowLongPtrW(w,GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        if (m!=WM_COPYDATA) return DefWindowProcW(w,m,wp,lp);
        auto& self=*reinterpret_cast<Receiver*>(GetWindowLongPtrW(w,GWLP_USERDATA));
        auto d=reinterpret_cast<COPYDATASTRUCT*>(lp);
        auto packet=wire::decode({static_cast<const std::uint8_t*>(d->lpData),d->cbData});
        if (!packet) return FALSE;
        if (packet->op==wire::Op::hello) self.worker=reinterpret_cast<HWND>(wp);
        if (packet->op==wire::Op::ack) {
            const auto ack=wire::readAck(packet->payload);
            if (ack.command==wire::Op::poll) ++self.polls;
            if (ack.command==wire::Op::close) ++self.closed;
        }
        return TRUE;
    }
};
void stalledParent(bool recover) {
    Receiver receiver;
    auto parent=endpoint(recover ? L"MediaPlayer.Test.StalledReceiver" : L"MediaPlayer.Test.ExpiredReceiver",
                         Receiver::proc,&receiver);
    const wire::Session session{11,22};
    Handle observed(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    Handle exited(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    std::atomic<DWORD> exitCode{ERROR_GEN_FAILURE};
    std::atomic<DWORD> workerThread{};
    std::thread native([&] {
        const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        check(SUCCEEDED(com),"worker COM");
        {
            Worker worker({GetCurrentProcessId(),parent,session,std::filesystem::current_path()},GetCurrentProcess());
            check(worker.start(GetModuleHandleW(nullptr)),"start actual worker");
            workerThread=GetCurrentThreadId();
            MSG message{};
            BOOL read{};
            while ((read=GetMessageW(&message,nullptr,0,0))>0) {
                if (message.message==observeQueue) SetEvent(observed.get());
                else DispatchMessageW(&message);
            }
            if (read==0) exitCode=static_cast<DWORD>(message.wParam);
        }
        CoUninitialize();
        SetEvent(exited.get());
    });
    check(until([&]{return receiver.worker && workerThread.load();}),"worker hello");
    check(transmit(receiver.worker,parent,{session,1,wire::Op::poll,{}}),"poll admitted");
    check(transmit(receiver.worker,parent,{session,1,wire::Op::poll,{}}),"retry admitted");
    check(PostThreadMessageW(workerThread,observeQueue,0,0),"post native queue probe");
    // Withhold all parent window servicing, including sent WM_COPYDATA. The
    // queue probe follows the posted native drain in the worker's FIFO.
    check(WaitForSingleObject(observed.get(),200)==WAIT_OBJECT_0,"native loop ran while parent was unresponsive");
    if (!recover) {
        check(WaitForSingleObject(exited.get(),4200)==WAIT_OBJECT_0 && exitCode.load()==ERROR_TIMEOUT,
              "unanswered reliable replies end the private worker within its send budget");
        native.join();
        DestroyWindow(parent);
        std::puts("PASS permanently stalled parent, bounded reply retries and worker thread exit");
        return;
    }
    Sleep(800);
    check(until([&]{return receiver.polls>0;}),"late poll reply");
    check(transmit(receiver.worker,parent,{session,2,wire::Op::close,{}}),"close admitted");
    check(until([&]{return receiver.closed==1;}),"close ACK delivered");
    native.join();
    check(receiver.polls==1,"retried command executed once");
    DestroyWindow(parent);
    std::puts("PASS stalled parent, independent worker queue, same-ID retry, late ACK, graceful close");
}

// A separate child stands in for a sluggish worker receiver. It sleeps in
// the first WM_COPYDATA longer than two of the proxy's admission budgets.
struct SlowWorker {
    Arguments options;
    std::uint64_t last{};
    unsigned appliedVolume{};
    std::deque<wire::Packet> applied;
    static LRESULT CALLBACK proc(HWND w,UINT m,WPARAM wp,LPARAM lp) {
        if (m==WM_NCCREATE) SetWindowLongPtrW(w,GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto self=reinterpret_cast<SlowWorker*>(GetWindowLongPtrW(w,GWLP_USERDATA));
        if (!self) return DefWindowProcW(w,m,wp,lp);
        if (m==WM_COPYDATA) {
            auto data=reinterpret_cast<COPYDATASTRUCT*>(lp);
            auto packet=wire::decode({static_cast<const std::uint8_t*>(data->lpData),data->cbData});
            if (!packet || packet->session!=self->options.session) return FALSE;
            if (packet->request==self->last) return TRUE;
            if (packet->request<self->last) return FALSE;
            if (!self->last) Sleep(825);
            self->last=packet->request;
            self->applied.push_back(std::move(*packet));
            PostMessageW(w,observeQueue,0,0);
            return TRUE;
        }
        if (m==observeQueue && !self->applied.empty()) {
            auto packet=std::move(self->applied.front()); self->applied.pop_front();
            if (packet.op==wire::Op::volume) ++self->appliedVolume;
            const auto result=packet.op==wire::Op::open ? wire::ackBooleanTrue : wire::ackSuccess;
            transmit(self->options.parentWindow,w,{packet.session,packet.request,wire::Op::ack,
                      wire::ackPayload({packet.op,result})});
            if (packet.op==wire::Op::close) PostQuitMessage(self->appliedVolume==1 ? 0 : 12);
            return 0;
        }
        return DefWindowProcW(w,m,wp,lp);
    }
};
int slowWorker(Arguments options) {
    SlowWorker slow{std::move(options),0,0,{}};
    auto w=endpoint(L"MediaPlayer.Test.SlowWorker",SlowWorker::proc,&slow);
    wire::Writer body; body.u32(GetCurrentProcessId());
    if (!transmit(slow.options.parentWindow,w,{slow.options.session,0,wire::Op::hello,body.take()})) return 11;
    MSG msg{};
    while (GetMessageW(&msg,nullptr,0,0)>0) DispatchMessageW(&msg);
    DestroyWindow(w); return static_cast<int>(msg.wParam);
}
void stalledWorker() {
    Receiver receiver;
    auto parent=endpoint(L"MediaPlayer.Test.ProxyReceiver",Receiver::proc,&receiver);
    wchar_t exe[32768]{};
    check(GetModuleFileNameW(nullptr,exe,32768)>0,"resolve subprocess");
    auto backend=media::makeIsolatedVlc(std::filesystem::current_path(),exe);
    std::wstring error;
    check(backend->open(L"synthetic",parent,parent,error),"proxy start");
    media::IsolatedVlcDiagnostics d;
    check(until([&] {
        media::isolatedVlcDiagnostics(*backend,d);
        return std::any_of(d.recentAcknowledgements.begin(),d.recentAcknowledgements.end(),[](const auto& a){
            return a.command==static_cast<std::uint32_t>(wire::Op::open) && a.result==wire::ackBooleanTrue;
        });
    }),"proxy resumed queued OPEN after delayed command");
    check(d.connected && !d.closing && !d.forcedTermination && !d.protocolRejected,"healthy worker survived");
    backend->shutdown();
    media::isolatedVlcDiagnostics(*backend,d);
    check(d.exitConfirmed && d.processExitCode==0 && !d.forcedTermination,"verified cooperative exit");
    DestroyWindow(parent);
    std::puts("PASS ambiguous command admission survived, queue advanced, exactly-once effect and cooperative exit");
}
}
int wmain(int argc,wchar_t**) {
    if (argc>1) {auto options=arguments(); return options ? slowWorker(std::move(*options)) : 2;}
    const auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    check(SUCCEEDED(com),"test COM");
    stalledParent(true);
    stalledParent(false);
    stalledWorker();
    CoUninitialize();
    return 0;
}

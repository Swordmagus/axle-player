#include "../src/playback_controller.h"
#include "../src/directshow_backend.h"
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <thread>

// Exercise the real isolated transport with a deliberately slow hidden child.
// The replacement has no decoder. This test uses no media or visible window.
namespace {
namespace fs=std::filesystem;
using namespace std::chrono;
struct Handle {
    HANDLE value{};
    explicit Handle(HANDLE handle):value(handle) {}
    ~Handle() { if(value) CloseHandle(value); }
    Handle(Handle const&)=delete;
    Handle& operator=(Handle const&)=delete;
};
void check(bool value,const char* what) { if(!value) throw std::runtime_error(what); }
std::wstring eventName(DWORD pid) { return L"Local\\MediaPlayer.RetirementTest."+std::to_wstring(pid); }
constexpr DWORD normalWorkerExit=61;
int slowWorker() {
    STARTUPINFOW startup{};startup.cb=sizeof(startup);GetStartupInfoW(&startup);
    if ((startup.dwFlags & (STARTF_USESHOWWINDOW|STARTF_FORCEOFFFEEDBACK)) !=
        (STARTF_USESHOWWINDOW|STARTF_FORCEOFFFEEDBACK) || startup.wShowWindow!=SW_HIDE) return 62;
    Handle gate(CreateEventW(nullptr,TRUE,FALSE,eventName(GetCurrentProcessId()).c_str()));
    if(!gate.value) return 63;
    return WaitForSingleObject(gate.value,10000)==WAIT_OBJECT_0 ? normalWorkerExit : 64;
}
struct OwnedWorker {
    Handle process,gate;
    static HANDLE waitGate(DWORD pid) {
        const auto deadline=steady_clock::now()+seconds(2);
        do {
            if(auto gate=OpenEventW(EVENT_MODIFY_STATE,FALSE,eventName(pid).c_str())) return gate;
            Sleep(5);
        } while(steady_clock::now()<deadline);
        throw std::runtime_error("owned worker did not initialize with hidden startup feedback");
    }
    explicit OwnedWorker(DWORD pid):process(OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid)),gate(waitGate(pid)) {
        check(process.value!=nullptr,"open owned worker");
    }
    bool exited() const { return WaitForSingleObject(process.value,0)==WAIT_OBJECT_0; }
    DWORD exitCode() const { DWORD code{};check(GetExitCodeProcess(process.value,&code)!=FALSE,"worker exit code");return code; }
    void release() const { check(SetEvent(gate.value)!=FALSE,"release owned worker"); }
};
std::vector<std::wstring> openedPaths;
HANDLE retiringProcess{};
bool overlapped{};
class Replacement final:public media::Backend {
    media::Snapshot state_;
public:
    const wchar_t* id() const override { return L"mpc"; }
    const wchar_t* name() const override { return id(); }
    bool open(const std::wstring& path,HWND,HWND,std::wstring&) override {
        if(retiringProcess && WaitForSingleObject(retiringProcess,0)!=WAIT_OBJECT_0) overlapped=true;
        state_.status=media::Status::playing;state_.path=path;state_.duration=120;
        openedPaths.push_back(path);return true;
    }
    media::Snapshot poll() override { return state_; }
    void play() override { state_.status=media::Status::playing; }
    void pause() override { state_.status=media::Status::paused; }
    void stop() override { state_.status=media::Status::stopped; }
    void seek(double seconds) override { state_.position=seconds; }
    void volume(int value) override { state_.volume=value; }
    void mute(bool value) override { state_.muted=value; }
    void rate(double value) override { state_.rate=value; }
    std::vector<media::Track> audioTracks() override { return {}; }
    std::vector<media::Track> subtitleTracks() override { return {}; }
    void audioTrack(int) override {}
    void subtitleTrack(int) override {}
    void resize(int,int) override {}
    void settings(HWND) override {}
    void shutdown() override { stop(); }
};
struct Pump {
    unsigned heartbeats{};
    template<class Predicate> void until(Predicate ready,int budgetMs=5000) {
        const auto deadline=steady_clock::now()+milliseconds(budgetMs);
        for(;;) {
            MSG msg{};
            while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
                if(msg.message==WM_TIMER && msg.wParam==1) ++heartbeats;
                DispatchMessageW(&msg);
            }
            if(ready()) return;
            check(steady_clock::now()<deadline,"timed out waiting for worker transition");
            MsgWaitForMultipleObjectsEx(0,nullptr,10,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        }
    }
};
}
namespace media {
std::unique_ptr<Backend> makeMpc(const fs::path&,const fs::path&) { return std::make_unique<Replacement>(); }
std::unique_ptr<Backend> makeVlc(const fs::path&) { throw std::logic_error("unexpected direct VLC route"); }
std::unique_ptr<Backend> makeDirectShow(const fs::path&) { throw std::logic_error("unexpected DirectShow route"); }
}
int wmain(int argc,wchar_t** argv) {
    if(argc>1 && std::wstring_view(argv[1])==L"--vlc-worker") return slowWorker();
    try {
        // The one message-only HWND serves as both caller and dummy video host.
        auto window=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
        check(window!=nullptr,"message-only HWND");check(SetTimer(window,1,20,nullptr)!=0,"heartbeat timer");
        Pump pump;
        std::wstring error;
        media::PlaybackController player(fs::current_path(),fs::absolute(argv[0]));
        auto startWorker=[&] {
            check(player.open(L"first.mkv",window,window,L"vlc",error),"start test worker");
            pump.until([&]{return player.backend() && player.backend()->ownedProcessId()!=0;});
            return OwnedWorker(player.backend()->ownedProcessId());
        };
        {
            auto worker=startWorker();
            // Keep the legacy final-shutdown contract as a control on the same
            // child. Only cooperative UI actions should return before it exits.
            std::jthread signal([&]{Sleep(550);SetEvent(worker.gate.value);});
            auto start=steady_clock::now();
            player.shutdown();
            auto elapsed=duration_cast<milliseconds>(steady_clock::now()-start).count();
            check(elapsed>=450 && elapsed<2000 && !player.backend() &&
                  worker.exited() && worker.exitCode()==normalWorkerExit,"synchronous cleanup control");
            std::printf("synchronousControlMs=%lld\n",static_cast<long long>(elapsed));
        }
        {
            auto worker=startWorker();retiringProcess=worker.process.value;
            player.seek(15);player.pause();player.mute(true);player.rate(1.25);
            auto start=steady_clock::now();
            check(player.switchBackend(L"mpc",error),"queue replacement");
            auto elapsed=duration_cast<microseconds>(steady_clock::now()-start).count();
            check(elapsed<150000 && player.retiring() && player.restoring() && !worker.exited(),"switch blocked on old worker");
            player.volume(42);player.seek(37);
            const auto before=pump.heartbeats;
            pump.until([&]{player.poll();return steady_clock::now()>=start+milliseconds(550);});
            check(pump.heartbeats-before>=5 && openedPaths.empty(),"UI timer starved or replacement started early");
            std::printf("cooperativeSwitchUs=%lld heartbeatsDuring550ms=%u\n",static_cast<long long>(elapsed),pump.heartbeats-before);
            worker.release();
            pump.until([&]{player.poll();return !player.restoring() && !player.retiring();});
            auto state=player.poll();
            check(worker.exited() && worker.exitCode()==normalWorkerExit && !overlapped,"worker exit/hidden feedback");
            check(state.status==media::Status::paused && state.position==37 && state.volume==42 && state.muted && state.rate==1.25,"restore latest intents");
            retiringProcess=nullptr;
        }
        {
            auto worker=startWorker();retiringProcess=worker.process.value;
            check(player.open(L"discarded.mkv",window,window,L"mpc",error),"queue file");
            check(player.open(L"latest.mkv",window,window,L"mpc",error),"replace pending file");
            worker.release();pump.until([&]{player.poll();return !player.restoring();});
            check(!overlapped && openedPaths==std::vector<std::wstring>{L"first.mkv",L"latest.mkv"},"stale queued file started");
            retiringProcess=nullptr;
        }
        {
            auto worker=startWorker();
            check(player.open(L"cancelled.mkv",window,window,L"mpc",error),"queue cancelled file");
            player.stop();check(!player.restoring() && player.poll().status==media::Status::stopped,"stop lost");
            player.play();check(player.restoring(),"replay did not queue latest target");
            player.requestShutdown();check(!player.restoring() && player.retiring(),"close must cancel queued replay");
            auto start=steady_clock::now();const auto before=pump.heartbeats;
            // No release signal: the real transport's 2.5s graceful deadline must
            // terminate only its own child. The parent must still dispatch timers.
            pump.until([&]{player.poll();return !player.backend();},7000);
            auto elapsed=duration_cast<milliseconds>(steady_clock::now()-start).count();
            check(worker.exited() && worker.exitCode()==ERROR_PROCESS_ABORTED && openedPaths.size()==2,"unconfirmed force cleanup or cancelled replacement started");
            check(pump.heartbeats-before>=10 && elapsed<6000,"forced close blocked dispatch");
            std::printf("forcedCloseMs=%lld heartbeatsWhileClosing=%u\n",static_cast<long long>(elapsed),pump.heartbeats-before);
        }
        KillTimer(window,1);DestroyWindow(window);
        std::puts("worker_retirement PASS");return 0;
    } catch(const std::exception& exc) { std::fprintf(stderr,"FAIL: %s\n",exc.what());return 1; }
}

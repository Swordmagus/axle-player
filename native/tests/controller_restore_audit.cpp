#include "../src/playback_controller.h"
#include <functional>
#include <iostream>
#include <stdexcept>

namespace {
struct Engine final : media::Backend {
    media::Snapshot state;
    media::BackendRetirement retirement{media::BackendRetirement::useShutdown};
    bool refuseCleanup{}, delayedPause{}, delayedSeek{};
    double requestedPosition{};
    int plays{}, pauses{}, seeks{};
    std::function<void()> duringShutdown;
    const wchar_t* id() const override { return L"fixture"; }
    const wchar_t* name() const override { return id(); }
    bool open(const std::wstring& path, HWND, HWND, std::wstring&) override {
        state.status=media::Status::playing; state.path=path; state.duration=180;
        return true;
    }
    media::Snapshot poll() override { return state; }
    void play() override { ++plays; state.status=media::Status::playing; }
    void pause() override { ++pauses; if (!delayedPause) state.status=media::Status::paused; }
    void stop() override { state.status=media::Status::stopped; }
    void seek(double target) override {
        ++seeks;
        requestedPosition=target;
        if (!delayedSeek) state.position=target;
    }
    void volume(int value) override { state.volume=value; }
    void mute(bool value) override { state.muted=value; }
    void rate(double value) override { state.rate=value; }
    std::vector<media::Track> audioTracks() override { return {}; }
    std::vector<media::Track> subtitleTracks() override { return {}; }
    void audioTrack(int) override {}
    void subtitleTrack(int) override {}
    void resize(int,int) override {}
    void settings(HWND) override {}
    media::BackendRetirement requestCooperativeRetirement() noexcept override { return retirement; }
    void shutdown() override {
        if (!refuseCleanup) stop();
        if (auto callback=std::exchange(duringShutdown,{})) callback();
    }
};
Engine* latest{};
int enginesCreated{};
auto nextEngine() {
    ++enginesCreated;
    auto engine=std::make_unique<Engine>(); latest=engine.get(); return engine;
}
void require(bool ok,const char* label) { if (!ok) throw std::runtime_error(label); }
}
namespace media {
std::unique_ptr<Backend> makeMpc(const std::filesystem::path&,const std::filesystem::path&) { return nextEngine(); }
std::unique_ptr<Backend> makeDirectShow(const std::filesystem::path&) { return nextEngine(); }
std::unique_ptr<Backend> makeVlc(const std::filesystem::path&) { return nextEngine(); }
}
int main() {
    const HWND owner=CreateWindowExW(0,L"STATIC",L"",0,0,0,1,1,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    if (!owner) return 2;
    int result=0;
    try {
        media::PlaybackController player(std::filesystem::current_path());
        std::wstring error;
        require(player.open(L"clip.mkv",owner,owner,L"mpc",error),"open");
        require(player.poll().title==L"clip.mkv","fallback title after second poll");
        latest->state.position=40; player.pause();
        require(player.switchBackend(L"vlc",error),"paused switch");
        latest->delayedPause=true; player.poll();
        require(latest->pauses==1 && latest->seeks==0,"pause is pending");
        player.play(); player.poll();
        require(latest->plays>0 && latest->seeks==1 && !player.restoring(),"new play supersedes pending pause immediately");
        latest->state.position=61; latest->delayedPause=false; player.pause();
        require(player.switchBackend(L"mpc",error),"second paused switch");
        player.poll(); player.poll();
        require(player.restoring() && latest->seeks==1,"paused seek issued");
        latest->state.position=61.5; player.poll();
        require(!player.restoring(),"half-second decoder landing accepted");
        player.play();
        latest->state.position=82;
        require(player.switchBackend(L"vlc",error),"playing handoff");
        latest->delayedSeek=true;
        player.poll();
        require(latest->seeks==1 && latest->requestedPosition==82,"first playing handoff dispatched saved position");
        latest->state.position=.2;
        player.poll();
        require(player.restoring() && latest->seeks==1,"stale running clock keeps the target without reissuing the seek");
        require(player.switchBackend(L"mpc",error),"switch during asynchronous playing seek");
        player.poll();
        require(latest->seeks==1 && latest->requestedPosition==82,"second playing handoff retained in-flight target");
        require(!player.restoring(),"synchronous playing seek acknowledged");
        require(player.switchBackend(L"vlc",error),"start a second asynchronous handoff");
        latest->delayedSeek=true; player.poll();
        player.seek(106); player.poll();
        require(player.restoring() && latest->seeks==2 && latest->requestedPosition==106,
            "newer seek replaces the outstanding target");
        latest->state.position=106.4; player.poll();
        require(!player.restoring(),"new playing target acknowledged on a fresh poll");
        latest->state.position=118;
        require(player.switchBackend(L"mpc",error),"switch after seek acknowledgement");
        player.poll();
        require(latest->requestedPosition==118,"acknowledged target does not override later progress");
        latest->delayedSeek=true;
        player.seek(142);
        require(player.switchBackend(L"vlc",error),"switch before ordinary running seek lands");
        player.poll();
        require(latest->requestedPosition==142,"ordinary seek survives engine change");
        player.seek(155);
        media::SeekAcknowledgementObservation observed{};
        player.poll(&observed);
        require(observed==media::SeekAcknowledgementObservation::acknowledged,"UI observes the ordinary seek landing");
        latest->state.position=161.4;
        require(player.switchBackend(L"mpc",error),"switch after ordinary clock advances");
        player.poll();
        require(latest->requestedPosition==161.4,"landed seek does not replace a newer clock");
        player.pause(); player.poll();
        latest->delayedSeek=true;
        require(latest->scrub(71,true),"timeline accepted final scrub");
        (void)player.seekAcknowledgement().request(71,180,player.seekContext(GetTickCount64()));
        require(player.switchBackend(L"vlc",error),"switch during paused final scrub");
        player.poll(); player.poll();
        require(latest->requestedPosition==71 && latest->state.status==media::Status::paused,
            "shared timeline target and pause survive backend switch");
        const auto generation=player.generation();
        latest->refuseCleanup=true;
        require(!player.switchBackend(L"mpc",error) && player.generation()==generation,"failed retirement preserves generation");
        latest->refuseCleanup=false;
        require(player.open(L"very-short.wav",owner,owner,L"vlc",error),"open short media");
        latest->state.status=media::Status::ended;
        latest->state.position=latest->state.duration=.04;
        const auto ended=player.poll();
        require(ended.status==media::Status::ended && ended.position==.04 && !player.restoring(),
            "EOF before the first playing observation clears startup restoration");
        player.play();
        require(latest->plays==1 && player.poll().status==media::Status::playing,
            "explicit play restarts media after early EOF");
        const int beforeSwitch=enginesCreated;
        latest->retirement=media::BackendRetirement::pending;
        require(player.switchBackend(L"mpc",error) && player.retiring(),"deferred switch is accepted");
        player.poll();
        require(player.backend()==latest && enginesCreated==beforeSwitch,"old backend retains ownership while closing");
        latest->retirement=media::BackendRetirement::useShutdown;
        player.poll();
        require(!player.retiring() && enginesCreated==beforeSwitch+1,"replacement opens after retirement settles");
        latest->retirement=media::BackendRetirement::pending;
        player.requestShutdown();
        require(player.retiring() && player.backend()==latest,"cooperative close retains the backend");
        latest->retirement=media::BackendRetirement::overdue;
        require(player.poll().status==media::Status::error && player.backend()==latest,
            "late cleanup reports an error while retaining backend ownership");
        latest->retirement=media::BackendRetirement::useShutdown;
        player.poll();
        require(!player.retiring() && !player.backend() && enginesCreated==beforeSwitch+1,
            "cooperative close releases the backend after retirement without a replacement");
        require(player.open(L"reentrant-close.wav",owner,owner,L"mpc",error),"open media for reentrant close");
        player.poll();
        const auto beforeClose=enginesCreated;
        auto* closingEngine=latest;
        bool retainedDuringClose=false;
        closingEngine->duringShutdown=[&] {
            player.requestShutdown();
            player.shutdown();
            retainedDuringClose=player.backend()==closingEngine;
        };
        const bool switched=player.switchBackend(L"vlc",error);
        require(retainedDuringClose,"reentrant close leaves the executing backend alive");
        require(!switched && !player.backend() && enginesCreated==beforeClose,
            "deferred close cancels the replacement");
        require(player.poll().status==media::Status::stopped && !player.backend(),
            "next poll finishes the deferred close");
    } catch (const std::exception& failure) { std::cerr<<failure.what()<<'\n'; result=1; }
    DestroyWindow(owner);
    if (!result) std::cout<<"PASS title retention, pause supersession, decoder tolerance, asynchronous playing handoff, failed cleanup generation, early EOF replay, cooperative retirement and reentrant close\n";
    return result;
}

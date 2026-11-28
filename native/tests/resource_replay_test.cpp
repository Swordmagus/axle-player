#include "../ui_winui/resource_replay.h"
#include <iostream>
#include <limits>
#include <vector>
namespace rr=media::resource_replay;
struct FakeUi {
    rr::Observation observed;
    rr::Command last{rr::Action::close};
    std::vector<rr::Action> actions;
    std::vector<std::string> checkpoints;
    rr::Observation atBackendFailure{};
    rr::Action reject{rr::Action::close};bool rejecting{},holdClose{};
    rr::Submission submit(rr::Command command,rr::Entry const&,std::uint64_t){
        actions.push_back(command.action);last=command;
        if(rejecting&&command.action==reject)return {false,observed.generation};
        switch(command.action){
        case rr::Action::open:case rr::Action::rapidReplace:case rr::Action::failedOpen:
            observed.hasBackend=true;observed.restoring=true;observed.status=rr::Status::opening;
            observed.generation+=command.action==rr::Action::rapidReplace?2:1;observed.position=0;observed.duration=20;
            observed.volume=0;observed.muted=true;observed.backend=command.backend;observed.nativeVideoReady=true;
            observed.ownedProcessId=observed.backend==rr::Backend::mpc?42:0;break;
        case rr::Action::switchBackend:
            ++observed.generation;observed.backend=command.backend;observed.restoring=true;observed.status=rr::Status::opening;
            observed.ownedProcessId=observed.backend==rr::Backend::mpc?42:0;break;
        case rr::Action::stop:++observed.generation;break;
        case rr::Action::close:
            ++observed.generation;if(!holdClose){observed.hasBackend=false;observed.ownedProcessId=0;observed.restoring=false;observed.status=rr::Status::stopped;observed.position=observed.duration=0;}break;
        default:break;
        }
        return {true,observed.generation};
    }
    void checkpoint(char const* label,unsigned,std::uint64_t,rr::Observation const& current){
        checkpoints.emplace_back(label);
        if (std::string_view(label)=="unexpected_backend_error") atBackendFailure=current;
    }
    void acknowledge(rr::Stage stage){
        observed.audioAckPending=false;
        switch(stage){
        case rr::Stage::failedOpening:observed.status=rr::Status::error;observed.hasBackend=false;observed.ownedProcessId=0;break;
        case rr::Stage::opening:observed.position=observed.status==rr::Status::playing?observed.position+.5:.75;observed.status=rr::Status::playing;observed.restoring=false;break;
        case rr::Stage::pausing:observed.status=rr::Status::paused;break;
        case rr::Stage::seeking:observed.position=last.number;break;
        case rr::Stage::zeroVolume:observed.volume=0;break;
        case rr::Stage::unmuting:observed.muted=false;break;
        case rr::Stage::remuting:observed.muted=true;break;
        case rr::Stage::settingVolume:observed.volume=static_cast<int>(last.number);break;
        case rr::Stage::resuming:observed.status=rr::Status::playing;observed.position+=.75;break;
        case rr::Stage::switching:observed.status=rr::Status::playing;observed.restoring=false;observed.position+=.75;break;
        case rr::Stage::seekingEof:observed.position=observed.duration-.4;break;
        case rr::Stage::eof:observed.status=rr::Status::ended;observed.position=observed.duration;break;
        case rr::Stage::replaying:observed.status=rr::Status::playing;observed.position=.75;break;
        case rr::Stage::stopping:observed.status=rr::Status::stopped;observed.position=0;break;
        default:break;
        }
    }
    bool saw(rr::Action action)const{return std::find(actions.begin(),actions.end(),action)!=actions.end();}
    bool marked(char const* label)const{return std::find(checkpoints.begin(),checkpoints.end(),label)!=checkpoints.end();}
};
rr::Config config(){rr::Config c;c.entries={{rr::Backend::vlc,rr::Kind::video,L"C:\\fixture.mp4"},{rr::Backend::mpc,rr::Kind::audio,L"C:\\fixture.wav"}};c.attachDelayMs=0;c.checkpointMs=0;return c;}
int main(){
    struct Check{char const*name;bool pass;};std::vector<Check>checks;
    auto check=[&](char const*name,bool pass){checks.push_back({name,pass});};
    {
        auto c=config();check("valid-bounded-explicit-plan",rr::valid(c));c.cycles=0;check("zero-cycle-plan-rejected",!rr::valid(c));c.cycles=31;check("unbounded-cycle-plan-rejected",!rr::valid(c));
        c=config();c.cycles=1;check("all-selected-conditions-must-be-covered",!rr::valid(c));
        c=config();c.finalSettleMs=100;check("final-settle-cannot-precede-short-settle",!rr::valid(c));
        std::uint64_t n=9;check("numeric-option-rejects-overflow-without-partial-write",!rr::parseUnsigned(L"999999999999999999999999999999999999",30,n)&&n==9);
        check("numeric-option-rejects-signs-and-trailing-text",!rr::parseUnsigned(L"-1",30,n)&&!rr::parseUnsigned(L"2x",30,n));
    }
    {
        auto c=config();rr::Replay run(c);FakeUi ui;run.tick(0,ui.observed,ui);run.tick(1,ui.observed,ui);
        ui.acknowledge(rr::Stage::opening);run.tick(250,ui.observed,ui);run.tick(500,ui.observed,ui);
        check("one-positive-or-frozen-clock-sample-is-not-playing-progress",run.stage()==rr::Stage::opening&&!ui.marked("playing_ack"));
        ui.observed.position+=.5;run.tick(750,ui.observed,ui);
        check("second-advanced-clock-observation-acknowledges-playing",run.stage()==rr::Stage::pausing&&ui.marked("playing_ack"));
    }
    {
        auto c=config();rr::Replay run(c);FakeUi ui;std::uint64_t now=0;
        for(unsigned i=0;i<100&&run.stage()!=rr::Stage::pausedStable;++i){ui.acknowledge(run.stage());run.tick(now,ui.observed,ui);now+=250;}
        ui.observed.position+=1;run.tick(now+500,ui.observed,ui);
        check("clock-movement-while-paused-fails-instead-of-skipping-check",run.reason()=="paused_clock_drift"&&run.stage()==rr::Stage::aborting);
    }
    {
        auto c=config();rr::Replay run(c);FakeUi ui;run.tick(0,ui.observed,ui);run.tick(1,ui.observed,ui);run.tick(1000,ui.observed,ui);
        check("accepted-open-does-not-pass-without-real-playing-observation",run.stage()==rr::Stage::opening&&!run.passed());
        ui.observed.status=rr::Status::playing;ui.observed.position=.75;ui.observed.restoring=false;ui.observed.nativeVideoReady=false;
        run.tick(1250,ui.observed,ui);check("video-entry-requires-arranged-native-host",run.stage()==rr::Stage::opening);
        ui.observed.nativeVideoReady=true;++ui.observed.generation;run.tick(1500,ui.observed,ui);
        check("new-session-observation-cannot-acknowledge-old-open",run.stage()==rr::Stage::aborting&&run.reason()=="session_generation_changed");
        run.tick(1750,ui.observed,ui);check("failed-replay-confirms-cleanup-before-terminal-failure",run.terminal()&&!run.passed()&&!ui.observed.hasBackend&&run.completedCycles()==0);
    }
    {
        auto c=config();c.cycles=1;c.entries.resize(1);rr::Replay run(c);FakeUi ui;std::uint64_t now=0;
        for(unsigned i=0;i<100&&run.stage()!=rr::Stage::unmuting;++i){ui.acknowledge(run.stage());run.tick(now,ui.observed,ui);now+=250;}
        ui.observed.audioAckPending=true;ui.observed.muted=false;run.tick(now,ui.observed,ui);
        check("pending-audio-ack-cannot-count-as-paused-unmute-success",run.stage()==rr::Stage::unmuting&&!ui.marked("paused_unmute_ack"));
        ui.observed.audioAckPending=false;ui.observed.muted=true;run.tick(now+250,ui.observed,ui);
        check("old-mute-value-does-not-acknowledge-new-intent",run.stage()==rr::Stage::unmuting);
        run.tick(now+c.phaseTimeoutMs+250,ui.observed,ui);check("missing-control-acknowledgement-times-out-and-aborts",run.stage()==rr::Stage::aborting&&run.reason()=="phase_timeout");
    }
    {
        auto c=config();c.eofReplay=c.rapidReplace=c.backendSwitch=c.failedOpen=true;rr::Replay run(c);FakeUi ui;std::uint64_t now=0;
        for(unsigned i=0;i<2000&&!run.terminal();++i){ui.acknowledge(run.stage());run.tick(now,ui.observed,ui);now+=250;}
        check("complete-production-phase-machine-requires-both-condition-cycles",run.passed()&&run.completedCycles()==2&&!ui.observed.hasBackend&&ui.observed.ownedProcessId==0);
        check("optional-failed-open-is-observed-and-recovered",ui.saw(rr::Action::failedOpen)&&ui.marked("failed_open_ack"));
        check("rapid-replace-and-live-switch-paths-are-included-explicitly",ui.saw(rr::Action::rapidReplace)&&ui.saw(rr::Action::switchBackend)&&ui.marked("backend_switch_ack"));
        check("eof-and-replay-need-distinct-observed-checkpoints",ui.marked("eof_ack")&&ui.marked("replay_clock_ack"));
        check("stop-close-and-both-settle-checkpoints-are-distinct",ui.marked("stop_ack")&&ui.marked("close_ack")&&ui.marked("after_close_short_settle_ack")&&ui.marked("after_close_final_settle_ack"));
        check("no-pause-seek-or-audio-controls-are-dropped",ui.marked("paused_clock_ack")&&ui.marked("paused_seek_ack")&&ui.marked("paused_unmute_ack")&&ui.marked("paused_remute_ack")&&ui.marked("paused_volume_ack"));
    }
    {
        auto c=config();c.cycles=1;c.entries={{rr::Backend::mpc,rr::Kind::audio,L"C:\\fixture.wav"}};rr::Replay run(c);FakeUi ui;ui.holdClose=true;std::uint64_t now=0;
        for(unsigned i=0;i<1000&&!run.terminal();++i){ui.acknowledge(run.stage());run.tick(now,ui.observed,ui);now+=250;}
        check("retained-MPC-process-never-counts-as-a-closed-cycle",!run.passed()&&run.completedCycles()==0&&ui.observed.hasBackend&&ui.observed.ownedProcessId==42&&run.reason()=="phase_timeout_cleanup_unconfirmed");
    }
    {
        auto c=config();c.attachDelayMs=5000;c.wholeTimeoutMs=1000;rr::Replay run(c);FakeUi ui;run.tick(0,ui.observed,ui);run.tick(1000,ui.observed,ui);
        check("whole-bound-aborts-even-during-attachment-delay",run.reason()=="whole_timeout"&&!ui.saw(rr::Action::open));
    }
    {
        auto c=config();rr::Replay run(c);FakeUi ui;run.tick(0,ui.observed,ui);ui.observed.hasBackend=true;run.tick(1,ui.observed,ui);
        check("before-open-must-confirm-no-active-pipeline",run.reason()=="before_open_not_idle"&&!ui.saw(rr::Action::open));
    }
    {
        auto c=config();rr::Replay run(c);FakeUi ui;ui.rejecting=true;ui.reject=rr::Action::seek;std::uint64_t now=0;
        for(unsigned i=0;i<100&&!run.terminal();++i){ui.acknowledge(run.stage());run.tick(now,ui.observed,ui);now+=250;}
        check("rejected-shared-command-fails-and-closes-instead-of-skipping",run.reason()=="command_rejected"&&run.terminal()&&!run.passed()&&!ui.observed.hasBackend);
    }
    {
        auto c=config(); rr::Replay run(c); FakeUi ui;
        run.tick(0,ui.observed,ui); run.tick(1,ui.observed,ui);
        ui.observed.status=rr::Status::error;
        ui.observed.ownedProcessId=42;
        run.tick(250,ui.observed,ui);
        check("failure-journal-captures-live-session-before-close",
              ui.atBackendFailure.status==rr::Status::error && ui.atBackendFailure.ownedProcessId==42 &&
              ui.atBackendFailure.hasBackend && !ui.observed.hasBackend);
    }
    const bool pass=std::all_of(checks.begin(),checks.end(),[](auto const&c){return c.pass;});
    std::cout<<"{\"pass\":"<<(pass?"true":"false")<<",\"checks\":[";
    for(std::size_t i=0;i<checks.size();++i){if(i)std::cout<<',';std::cout<<"{\"name\":\""<<checks[i].name<<"\",\"pass\":"<<(checks[i].pass?"true":"false")<<'}';}
    std::cout<<"]}\n";return pass?0:1;
}

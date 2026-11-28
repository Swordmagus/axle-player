#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <utility>
#include <stdexcept>

namespace media::resource_replay {
enum class Backend { vlc, mpc };
enum class Kind { video, audio };
enum class Status { stopped, opening, playing, paused, ended, error };
struct Entry { Backend backend{Backend::vlc}; Kind kind{Kind::video}; std::wstring path; };
struct Config {
    std::vector<Entry> entries;
    unsigned cycles{2};
    std::uint64_t attachDelayMs{5000}, checkpointMs{1000}, shortSettleMs{5000}, finalSettleMs{30000};
    std::uint64_t phaseTimeoutMs{20000}, wholeTimeoutMs{300000};
    bool eofReplay{}, rapidReplace{}, backendSwitch{}, failedOpen{};
};
inline bool valid(Config const& c) noexcept {
    if(c.entries.empty() || c.entries.size()>16 || c.cycles<c.entries.size() || c.cycles>30 || c.attachDelayMs>30000 ||
       c.checkpointMs>5000 || c.shortSettleMs>30000 || c.finalSettleMs<c.shortSettleMs || c.finalSettleMs>60000 ||
       c.phaseTimeoutMs<1000 || c.phaseTimeoutMs>60000 || c.wholeTimeoutMs<1000 || c.wholeTimeoutMs>3600000) return false;
    for(auto const&e:c.entries) if(e.path.empty() || e.path.find(L'\0')!=e.path.npos) return false;
    return true;
}
inline bool parseUnsigned(std::wstring_view text,std::uint64_t maximum,std::uint64_t& value) noexcept {
    if(text.empty()) return false;
    std::uint64_t number=0;
    for(auto ch:text){if(ch<L'0'||ch>L'9')return false;const auto digit=static_cast<unsigned>(ch-L'0');if(number>maximum/10||(number==maximum/10&&digit>maximum%10))return false;number=number*10+digit;}
    value=number;
    return true;
}
struct Observation {
    Status status{Status::stopped};
    bool hasBackend{}, restoring{}, nativeVideoReady{}, muted{}, audioAckPending{};
    Backend backend{Backend::vlc};
    std::uint64_t generation{};
    unsigned ownedProcessId{};
    double position{},duration{};
    int volume{};
};
enum class Action { open, rapidReplace, pause, seek, volume, mute, resume, stop, close, switchBackend, failedOpen, replay };
struct Command { Action action; double number{}; bool boolean{}; Backend backend{Backend::vlc}; };
struct Submission { bool accepted{};std::uint64_t generation{}; };
enum class Stage {
    attachDelay,beforeFailedOpen,failedOpening,failedClosing,beforeOpen,opening,pausing,pausedStable,seeking,
    zeroVolume,unmuting,remuting,settingVolume,resuming,switching,seekingEof,eof,replaying,stopping,closing,
    shortSettle,finalSettle,aborting,complete,failed
};
inline char const* name(Stage s) noexcept {
    switch(s){
    case Stage::attachDelay:return "attach_delay";case Stage::beforeFailedOpen:return "before_failed_open";
    case Stage::failedOpening:return "failed_open_pending";case Stage::failedClosing:return "failed_close_pending";
    case Stage::beforeOpen:return "before_open";case Stage::opening:return "open_pending";
    case Stage::pausing:return "pause_pending";case Stage::pausedStable:return "paused_stability";
    case Stage::seeking:return "paused_seek_pending";case Stage::zeroVolume:return "paused_zero_volume_pending";
    case Stage::unmuting:return "paused_unmute_pending";case Stage::remuting:return "paused_remute_pending";
    case Stage::settingVolume:return "paused_volume_pending";case Stage::resuming:return "resume_pending";
    case Stage::switching:return "backend_switch_pending";case Stage::seekingEof:return "seek_eof_pending";
    case Stage::eof:return "eof_pending";case Stage::replaying:return "replay_pending";
    case Stage::stopping:return "stop_pending";case Stage::closing:return "close_pending";
    case Stage::shortSettle:return "after_close_short_settle";case Stage::finalSettle:return "after_close_final_settle";
    case Stage::aborting:return "abort_cleanup_pending";case Stage::complete:return "complete";case Stage::failed:return "failed";
    }return "unknown";
}
// Production-used scalar phase machine. Operations submits to the real UI/controller
// and records checkpoints; tests inject observations and the same Operations contract.
class Replay {
    Config config_;Stage stage_{Stage::attachDelay};
    bool started_{},failed_{},failureProbeDone_{};
    std::uint64_t startedAt_{},phaseAt_{},closedAt_{},expectedGeneration_{};
    unsigned completed_{};Backend backend_{Backend::vlc};
    double pausedAt_{},seekTarget_{},resumeAt_{},switchAt_{},openingPosition_{-1};int volumeTarget_{37};
    std::string reason_;
    static std::uint64_t elapsed(std::uint64_t now,std::uint64_t start) { return now>=start ? now-start : 0; }
    template<class Ops>void enter(Stage stage,std::uint64_t now,Observation const&o,Ops&ops){stage_=stage;phaseAt_=now;ops.checkpoint(name(stage),std::min(completed_+1,config_.cycles),now,o);}
    template<class Ops>void mark(char const* label,std::uint64_t now,Observation const&o,Ops&ops){ops.checkpoint(label,std::min(completed_+1,config_.cycles),now,o);}
    template<class Ops>void fail(char const* reason,std::uint64_t now,Observation const&o,Ops&ops){
        if (failed_) return;
        failed_=true;
        reason_=reason;
        // Keep the backend, PID and error available to the diagnostic journal.
        mark(reason,now,o,ops);
        ops.submit({Action::close},entry(),expectedGeneration_);enter(Stage::aborting,now,o,ops);
    }
    template<class Ops>bool send(Command command,Stage next,std::uint64_t now,Observation const&o,Ops&ops){
        const auto submission=ops.submit(command,entry(),expectedGeneration_);
        if(!submission.accepted){fail("command_rejected",now,o,ops);return false;}
        expectedGeneration_=submission.generation;enter(next,now,o,ops);return true;
    }
    bool playing(Observation const&o) const noexcept{return o.status==Status::playing&&!o.restoring&&o.hasBackend&&o.backend==backend_;}
    template<class Ops>void afterResume(std::uint64_t now,Observation const&o,Ops&ops){
        if(config_.eofReplay)send({Action::seek,std::max(0.,o.duration-.4)},Stage::seekingEof,now,o,ops);
        else send({Action::stop},Stage::stopping,now,o,ops);
    }
public:
    explicit Replay(Config config):config_(std::move(config)){if(!valid(config_))throw std::invalid_argument("Invalid bounded replay configuration.");}
    Config const&config()const noexcept{return config_;}Stage stage()const noexcept{return stage_;}
    Entry const&entry()const{return config_.entries[completed_%config_.entries.size()];}
    unsigned completedCycles()const noexcept{return completed_;}
    bool terminal()const noexcept{return stage_==Stage::complete||stage_==Stage::failed;}
    bool passed()const noexcept{return stage_==Stage::complete&&!failed_;}
    std::string const&reason()const noexcept{return reason_;}
    template<class Ops>void abort(char const* reason,std::uint64_t now,Observation const&o,Ops&ops){fail(reason,now,o,ops);}
    template<class Ops>void tick(std::uint64_t now,Observation const&o,Ops&ops){
        if(terminal())return;
        if(!started_){started_=true;startedAt_=phaseAt_=now;backend_=entry().backend;expectedGeneration_=o.generation;ops.checkpoint(name(stage_),1,now,o);}
        if(stage_==Stage::aborting){
            if(!o.hasBackend&&o.ownedProcessId==0){enter(Stage::failed,now,o,ops);return;}
            if(elapsed(now,phaseAt_)>=config_.phaseTimeoutMs){reason_+="_cleanup_unconfirmed";enter(Stage::failed,now,o,ops);}return;
        }
        if(elapsed(now,startedAt_)>=config_.wholeTimeoutMs){fail("whole_timeout",now,o,ops);return;}
        const bool delay=stage_==Stage::attachDelay||stage_==Stage::beforeOpen||stage_==Stage::beforeFailedOpen||stage_==Stage::shortSettle||stage_==Stage::finalSettle;
        if(!delay&&elapsed(now,phaseAt_)>=config_.phaseTimeoutMs){fail("phase_timeout",now,o,ops);return;}
        const bool cleanup=stage_==Stage::closing||stage_==Stage::failedClosing;
        if(o.status==Status::error&&stage_!=Stage::failedOpening&&!cleanup){fail("unexpected_backend_error",now,o,ops);return;}
        if(!delay&&!cleanup&&stage_!=Stage::failedOpening&&o.generation!=expectedGeneration_){fail("session_generation_changed",now,o,ops);return;}
        if(!std::isfinite(o.position)||!std::isfinite(o.duration)){fail("invalid_clock",now,o,ops);return;}
        switch(stage_){
        case Stage::attachDelay:
            if (elapsed(now,phaseAt_)>=config_.attachDelayMs) {
                enter(config_.failedOpen&&!failureProbeDone_?Stage::beforeFailedOpen:Stage::beforeOpen,now,o,ops);
            }
            break;
        case Stage::beforeFailedOpen:
            if (elapsed(now,phaseAt_)>=config_.checkpointMs) {
                send({Action::failedOpen,0,false,backend_},Stage::failedOpening,now,o,ops);
            }
            break;
        case Stage::failedOpening:
            if(o.status==Status::error&&!o.hasBackend&&o.ownedProcessId==0){mark("failed_open_ack",now,o,ops);send({Action::close},Stage::failedClosing,now,o,ops);}break;
        case Stage::failedClosing:
            if(!o.hasBackend&&o.ownedProcessId==0){failureProbeDone_=true;enter(Stage::beforeOpen,now,o,ops);}break;
        case Stage::beforeOpen:
            if(elapsed(now,phaseAt_)>=config_.checkpointMs){
                if(o.hasBackend||o.ownedProcessId){fail("before_open_not_idle",now,o,ops);break;}
                backend_=entry().backend;
                openingPosition_=-1;
                send({config_.rapidReplace?Action::rapidReplace:Action::open,0,false,backend_},Stage::opening,now,o,ops);
            }break;
        case Stage::opening:
            if(playing(o)&&o.position>.25&&o.duration>=3&&o.volume==0&&o.muted&&!o.audioAckPending&&
                (entry().kind==Kind::audio||o.nativeVideoReady)){
                if(openingPosition_<0){openingPosition_=o.position;mark("playing_first_observation",now,o,ops);}
                else if(o.position>openingPosition_+.25){mark("playing_ack",now,o,ops);send({Action::pause},Stage::pausing,now,o,ops);}
            }break;
        case Stage::pausing:
            if(o.status==Status::paused){pausedAt_=o.position;mark("pause_ack",now,o,ops);enter(Stage::pausedStable,now,o,ops);}break;
        case Stage::pausedStable:
            if(elapsed(now,phaseAt_)>=500){
                if(o.status!=Status::paused||std::abs(o.position-pausedAt_)>.2){fail("paused_clock_drift",now,o,ops);break;}
                seekTarget_=std::min(2.,o.duration*.4);if(std::abs(seekTarget_-o.position)<.4)seekTarget_=o.duration*.65;
                mark("paused_clock_ack",now,o,ops);send({Action::seek,seekTarget_},Stage::seeking,now,o,ops);
            }break;
        case Stage::seeking:
            if(o.status==Status::paused&&std::abs(o.position-seekTarget_)<.5){mark("paused_seek_ack",now,o,ops);send({Action::volume,0},Stage::zeroVolume,now,o,ops);}break;
        case Stage::zeroVolume:
            if(o.status==Status::paused&&o.volume==0&&!o.audioAckPending){mark("paused_zero_volume_ack",now,o,ops);send({Action::mute,0,false},Stage::unmuting,now,o,ops);}break;
        case Stage::unmuting:
            if(o.status==Status::paused&&!o.muted&&o.volume==0&&!o.audioAckPending){mark("paused_unmute_ack",now,o,ops);send({Action::mute,0,true},Stage::remuting,now,o,ops);}break;
        case Stage::remuting:
            if(o.status==Status::paused&&o.muted&&!o.audioAckPending){volumeTarget_=completed_%2?43:37;mark("paused_remute_ack",now,o,ops);send({Action::volume,double(volumeTarget_)},Stage::settingVolume,now,o,ops);}break;
        case Stage::settingVolume:
            if(o.status==Status::paused&&o.volume==volumeTarget_&&o.muted&&!o.audioAckPending){resumeAt_=o.position;mark("paused_volume_ack",now,o,ops);send({Action::resume},Stage::resuming,now,o,ops);}break;
        case Stage::resuming:
            if(playing(o)&&o.position>resumeAt_+.25){
                mark("resume_clock_ack",now,o,ops);
                if(config_.backendSwitch){switchAt_=o.position;backend_=backend_==Backend::vlc?Backend::mpc:Backend::vlc;send({Action::switchBackend,0,false,backend_},Stage::switching,now,o,ops);}
                else afterResume(now,o,ops);
            }break;
        case Stage::switching:
            if(playing(o)&&o.position>=switchAt_-.5&&o.position>switchAt_+.2&&o.muted&&o.volume==volumeTarget_){mark("backend_switch_ack",now,o,ops);afterResume(now,o,ops);}break;
        case Stage::seekingEof:
            if(o.status==Status::ended||(playing(o)&&o.position>=o.duration-.8)){mark("seek_eof_ack",now,o,ops);enter(Stage::eof,now,o,ops);}break;
        case Stage::eof:
            if(o.status==Status::ended){mark("eof_ack",now,o,ops);send({Action::replay},Stage::replaying,now,o,ops);}break;
        case Stage::replaying:
            if(playing(o)&&o.position>.25&&o.position<std::min(2.,o.duration-.5)){mark("replay_clock_ack",now,o,ops);send({Action::stop},Stage::stopping,now,o,ops);}break;
        case Stage::stopping:
            if(o.status==Status::stopped&&!o.restoring){mark("stop_ack",now,o,ops);send({Action::close},Stage::closing,now,o,ops);}break;
        case Stage::closing:
            if(!o.hasBackend&&o.ownedProcessId==0){closedAt_=now;mark("close_ack",now,o,ops);enter(Stage::shortSettle,now,o,ops);}break;
        case Stage::shortSettle:
            if(o.hasBackend||o.ownedProcessId){fail("backend_returned_after_close",now,o,ops);break;}
            if(elapsed(now,closedAt_)>=config_.shortSettleMs){mark("after_close_short_settle_ack",now,o,ops);
                if(completed_+1==config_.cycles)enter(Stage::finalSettle,now,o,ops);
                else{++completed_;enter(Stage::beforeOpen,now,o,ops);}}
            break;
        case Stage::finalSettle:
            if(o.hasBackend||o.ownedProcessId){fail("backend_returned_after_close",now,o,ops);break;}
            if(elapsed(now,closedAt_)>=config_.finalSettleMs){mark("after_close_final_settle_ack",now,o,ops);++completed_;enter(Stage::complete,now,o,ops);}break;
        case Stage::aborting:case Stage::complete:case Stage::failed:break;
        }
    }
};
}

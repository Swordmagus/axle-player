#include "isolated_vlc_backend.h"
#include "vlc_worker_protocol.h"
#include "../ui_winui/resource_checkpoint_io.h"
#include <objbase.h>
#include <wincodec.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

// Explicit-fixture, opt-in native integration test. The coordinator alone runs
// this executable. It neither reads installed-player settings nor changes them.
namespace {
namespace fs = std::filesystem;
namespace wire = media::vlc_worker;
struct Handle {
    HANDLE value{};
    Handle()=default; explicit Handle(HANDLE h):value(h){}
    ~Handle(){if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
    Handle(Handle const&)=delete;Handle& operator=(Handle const&)=delete;
    void reset(HANDLE h=nullptr){if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);value=h;}
};
template<class T> struct Com {
    T* value{};~Com(){if(value)value->Release();}T** out(){return &value;}T* operator->(){return value;}
};
std::string utf8(std::wstring const& text){
    if(text.empty())return {};
    int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),int(text.size()),nullptr,0,nullptr,nullptr);
    if(!n)throw std::runtime_error("Invalid UTF-16 evidence string.");
    std::string result(n,'\0');
    if(!WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),int(text.size()),result.data(),n,nullptr,nullptr))
        throw std::runtime_error("Evidence UTF-8 conversion failed.");
    return result;
}
std::string json(std::string const& text){
    std::string out="\"";constexpr char hex[]="0123456789abcdef";
    for(unsigned char ch:text){if(ch=='"'||ch=='\\'){out+='\\';out+=char(ch);}
        else if(ch<32){out+="\\u00";out+=hex[ch>>4];out+=hex[ch&15];}else out+=char(ch);}
    return out+'"';
}
void pump(){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){
    if(m.message!=WM_QUIT){TranslateMessage(&m);DispatchMessageW(&m);}}}
bool wait(std::function<bool()> const& predicate,DWORD ms){
    const auto start=GetTickCount64();
    do{pump();if(predicate())return true;MsgWaitForMultipleObjectsEx(0,nullptr,25,QS_ALLINPUT,MWMO_INPUTAVAILABLE);}
    while(GetTickCount64()-start<ms);
    pump();return predicate();
}
std::uint64_t fileTime(FILETIME const& t){return (std::uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;}
std::wstring imagePath(HANDLE process){std::wstring path(32768,L'\0');DWORD n=DWORD(path.size());
    if(!QueryFullProcessImageNameW(process,0,path.data(),&n))throw std::runtime_error("Cannot query owned worker image.");
    path.resize(n);return path;}
std::uint64_t processStart(HANDLE process){FILETIME c{},e{},k{},u{};
    if(!GetProcessTimes(process,&c,&e,&k,&u))throw std::runtime_error("Cannot query owned worker creation time.");return fileTime(c);}
bool readablePng(fs::path const& path,UINT& width,UINT& height){
    Com<IWICImagingFactory> factory;Com<IWICBitmapDecoder> decoder;Com<IWICBitmapFrameDecode> frame;
    Com<IWICFormatConverter> converter;
    if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_IWICImagingFactory,
        reinterpret_cast<void**>(factory.out())))||FAILED(factory->CreateDecoderFromFilename(path.c_str(),nullptr,
        GENERIC_READ,WICDecodeMetadataCacheOnLoad,decoder.out()))||FAILED(decoder->GetFrame(0,frame.out()))||
        FAILED(frame->GetSize(&width,&height))||!width||!height||width>16384||height>16384||
        FAILED(factory->CreateFormatConverter(converter.out()))||FAILED(converter->Initialize(frame.value,
        GUID_WICPixelFormat32bppBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom)))return false;
    // Decode every scanline, with a fixed memory bound. This checks file completion
    // and decodability, without claiming video pixels, colour, or HDR accuracy.
    std::vector<BYTE> row(std::size_t(width)*4);
    for(UINT y=0;y<height;++y){WICRect rect{0,int(y),int(width),1};
        if(FAILED(converter->CopyPixels(&rect,width*4,DWORD(row.size()),row.data())))return false;}
    return true;
}
struct Options{fs::path runtime,worker,video,audio,subtitle,output;std::optional<double> chapter;bool crash{};};
Options parse(int argc,wchar_t** argv){
    Options o;std::map<std::wstring,std::wstring> values;
    for(int i=1;i<argc;++i){std::wstring key=argv[i];
        if(key==L"--crash-owned-worker"){if(o.crash)throw std::runtime_error("Duplicate crash flag.");o.crash=true;continue;}
        if(i+1==argc||!values.emplace(key,argv[++i]).second)throw std::runtime_error("Missing/duplicate argument.");}
    auto path=[&](wchar_t const* key){auto found=values.find(key);if(found==values.end())throw std::runtime_error("Required path argument missing.");
        auto result=fs::absolute(found->second);values.erase(found);return result;};
    o.runtime=path(L"--runtime");o.worker=path(L"--worker");o.video=path(L"--video");o.audio=path(L"--audio");
    o.subtitle=path(L"--subtitle");o.output=path(L"--output-directory");
    if(auto it=values.find(L"--chapter-next-seconds");it!=values.end()){
        std::size_t used{};o.chapter=std::stod(it->second,&used);
        if(used!=it->second.size()||!std::isfinite(*o.chapter)||*o.chapter<=1)throw std::runtime_error("Invalid next chapter position.");values.erase(it);}
    if(!values.empty())throw std::runtime_error("Unknown argument.");
    for(auto const& file:{o.worker,o.video,o.audio,o.subtitle})if(!fs::is_regular_file(file))throw std::runtime_error("Explicit input file missing.");
    if(fs::file_size(o.video)>512ull*1024*1024||fs::file_size(o.audio)>512ull*1024*1024||fs::file_size(o.subtitle)>2ull*1024*1024)
        throw std::runtime_error("Use bounded controlled fixtures (video/audio <=512MiB, subtitle <=2MiB).");
    if(!fs::is_directory(o.runtime)||fs::exists(o.output))throw std::runtime_error("Runtime missing or output directory already exists.");
    fs::create_directories(o.output);return o;
}
struct Check{std::string name,status,evidence;std::optional<media::IsolatedVlcAcknowledgement> ack;media::Snapshot state;};
struct SessionRecord{std::string name;DWORD pid{},exitCode{};std::uint64_t created{},a{},b{};std::wstring image;
    bool exitConfirmed{},forced{};};
struct DpiState{bool setAccepted{},matchesPMv2{};DWORD setError{};};
struct EvidenceIoFailure{char const* stage{};DWORD win32Error{},cleanupError{};int nativeError{};};
class Suite {
    static constexpr UINT pollWakeup=WM_APP+0x3c2;
    Options options_;HWND owner_{},video_{};std::unique_ptr<media::Backend> backend_;Handle process_;
    std::vector<Check> checks_;std::vector<SessionRecord> sessions_;media::Snapshot state_,uiState_;
    std::string failure_;bool cleanup_{true},retained_{};std::uint64_t started_{GetTickCount64()};DpiState dpi_;
    std::array<EvidenceIoFailure,16> evidenceIoFailures_{};
    std::size_t evidenceIoFailureCount_{};std::uint64_t evidenceIoFailureTotal_{};
    static LRESULT CALLBACK windowProc(HWND h,UINT m,WPARAM w,LPARAM l){
        if(m==WM_NCCREATE)SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
        auto self=reinterpret_cast<Suite*>(GetWindowLongPtrW(h,GWLP_USERDATA));
        if(m==WM_COPYDATA&&self&&self->backend_&&l){try{
            if(self->backend_->copyData(reinterpret_cast<HWND>(w),*reinterpret_cast<COPYDATASTRUCT const*>(l)))
                return PostMessageW(h,pollWakeup,0,0)?TRUE:FALSE;
            return FALSE;
        }catch(...){return FALSE;}}
        if(m==pollWakeup&&self&&self->backend_){try{self->uiState_=self->backend_->poll();}catch(...){}return 0;}
        return DefWindowProcW(h,m,w,l);
    }
    [[noreturn]] void failEvidence(char const* stage,DWORD win32Error=0,DWORD cleanupError=0,int nativeError=0){
        ++evidenceIoFailureTotal_;
        if(evidenceIoFailureCount_<evidenceIoFailures_.size())
            evidenceIoFailures_[evidenceIoFailureCount_++]={stage,win32Error,cleanupError,nativeError};
        const auto detail=std::string("stage=")+stage+" win32Error="+std::to_string(win32Error)+
            " cleanupError="+std::to_string(cleanupError)+" errno="+std::to_string(nativeError);
        // Preserve the exact current failure even if no later report can be
        // published. Every failure remains fatal; replacement is never retried.
        std::cerr<<"EVIDENCE_IO_FAIL "<<detail<<std::endl;
        throw std::runtime_error("Native evidence I/O failed: "+detail);
    }
    void save(bool final=false){
        errno=0;
        const auto tmp=options_.output/L"native-results.json.tmp";std::ofstream out(tmp,std::ios::binary|std::ios::trunc);
        if(!out)failEvidence("report_open",0,0,errno);
        errno=0;
        unsigned failures{},unknown{};for(auto const& c:checks_){failures+=c.status=="FAIL";unknown+=c.status=="NOT_OBSERVED";}
        out<<"{\"schemaVersion\":1,\"scope\":\"actual isolated LibVLC adapter IPC/state/track/file/lifetime integration; hidden owned HWNDs\","
            <<"\"physicalColor\":\"NOT_ASSESSED\",\"HDR\":\"NOT_ASSESSED\",\"DolbyVision\":\"NOT_ASSESSED\",\"Atmos\":\"NOT_ASSESSED\","
            <<"\"performance\":\"NOT_ASSESSED\",\"screenPixels\":\"NOT_ASSESSED\",\"testPid\":"<<GetCurrentProcessId()
            <<",\"final\":"<<(final?"true":"false")<<",\"pass\":"<<(final&&failure_.empty()&&!failures&&cleanup_&&!retained_&&!evidenceIoFailureTotal_?"true":"false")
            <<",\"cleanupConfirmed\":"<<(cleanup_?"true":"false")<<",\"ownershipRetained\":"<<(retained_?"true":"false")
            <<",\"processDpi\":{\"requested\":\"PMv2\",\"setAccepted\":"<<(dpi_.setAccepted?"true":"false")
            <<",\"contextMatches\":"<<(dpi_.matchesPMv2?"true":"false")<<",\"setError\":"<<dpi_.setError<<'}'
            <<",\"unobservedChecks\":"<<unknown<<",\"completeNativeObservation\":"<<(!unknown&&final&&failure_.empty()&&!evidenceIoFailureTotal_?"true":"false")
            <<",\"elapsedMs\":"<<GetTickCount64()-started_<<",\"failure\":"<<json(failure_)
            <<",\"evidenceIoFailureCount\":"<<evidenceIoFailureTotal_
            <<",\"evidenceIoFailuresTruncated\":"<<(evidenceIoFailureTotal_>evidenceIoFailureCount_?"true":"false")
            <<",\"evidenceIoFailures\":[";
        for(std::size_t i=0;i<evidenceIoFailureCount_;++i){
            if(i)out<<',';auto const& error=evidenceIoFailures_[i];
            out<<"{\"stage\":"<<json(error.stage)<<",\"win32Error\":"<<error.win32Error
                <<",\"cleanupError\":"<<error.cleanupError<<",\"errno\":"<<error.nativeError<<'}';
        }
        out<<"],\"checks\":[";
        bool first=true;for(auto const& c:checks_){if(!std::exchange(first,false))out<<',';
            out<<"{\"name\":"<<json(c.name)<<",\"status\":"<<json(c.status)<<",\"evidence\":"<<json(c.evidence)
                <<",\"position\":"<<c.state.position<<",\"duration\":"<<c.state.duration<<",\"rate\":"<<c.state.rate
                <<",\"volume\":"<<c.state.volume<<",\"muted\":"<<(c.state.muted?"true":"false");
            if(c.ack)out<<",\"ackRequest\":"<<c.ack->request<<",\"ackCommand\":"<<c.ack->command<<",\"ackResult\":"<<c.ack->result;
            out<<'}';}
        out<<"],\"sessions\":[";first=true;for(auto const& s:sessions_){if(!std::exchange(first,false))out<<',';
            out<<"{\"name\":"<<json(s.name)<<",\"pid\":"<<s.pid<<",\"creationFileTime\":"<<s.created
                <<",\"image\":"<<json(utf8(s.image))<<",\"sessionA\":"<<s.a<<",\"sessionB\":"<<s.b
                <<",\"exitConfirmed\":"<<(s.exitConfirmed?"true":"false")<<",\"exitCode\":"<<s.exitCode
                <<",\"forcedTermination\":"<<(s.forced?"true":"false")<<'}';}
        out<<"]}\n";out.flush();if(!out)failEvidence("report_write_flush",0,0,errno);
        errno=0;out.close();if(!out)failEvidence("report_close",0,0,errno);
        const auto replacement=media::resource_checkpoint_io::replace(tmp,options_.output/L"native-results.json");
        if(!replacement.success)
            failEvidence(media::resource_checkpoint_io::name(replacement.stage),replacement.win32Error,replacement.cleanupError);
    }
    void record(std::string name,bool ok,std::string evidence,std::optional<media::IsolatedVlcAcknowledgement> ack={}){
        checks_.push_back({std::move(name),ok?"PASS":"FAIL",std::move(evidence),ack,state_});save();
        std::cerr<<checks_.back().status<<' '<<checks_.back().name<<' '<<checks_.back().evidence<<std::endl;
        if(!ok)throw std::runtime_error(checks_.back().name+": "+checks_.back().evidence);
    }
    void unobserved(std::string name,std::string evidence){checks_.push_back({std::move(name),"NOT_OBSERVED",std::move(evidence),{},state_});save();}
    media::IsolatedVlcDiagnostics diagnostics(){media::IsolatedVlcDiagnostics d;
        if(!backend_||!media::isolatedVlcDiagnostics(*backend_,d))throw std::runtime_error("Missing isolated-backend diagnostics.");return d;}
    void barrier(){if(!wait([&]{auto d=diagnostics();state_=backend_->poll();return d.queued==0&&d.outstanding==0;},5000))
        throw std::runtime_error("Command queue did not drain before independent operation.");}
    std::uint64_t watermark(){barrier();std::uint64_t n{};for(auto const& a:diagnostics().recentAcknowledgements)n=std::max(n,a.request);return n;}
    media::IsolatedVlcAcknowledgement ack(wire::Op op,std::uint64_t after){
        std::optional<media::IsolatedVlcAcknowledgement> found;
        bool ok=wait([&]{auto d=diagnostics();state_=backend_->poll();for(auto const& a:d.recentAcknowledgements){
            if(a.request>after&&a.command==std::uint32_t(op))found=a;}return found.has_value();},5000);
        if(!ok)throw std::runtime_error("No new exact-command native ACK within 5s.");return *found;
    }
    void observed(std::string name,std::function<bool(media::Snapshot const&)> const& predicate,DWORD ms=5000){
        bool ok=wait([&]{state_=backend_->poll();return predicate(state_);},ms);
        record(std::move(name),ok,"actual worker-published Snapshot predicate; status="+std::to_string(int(state_.status))+" error="+utf8(state_.error));
    }
    void invoked(std::string name,wire::Op op,std::function<void()> const& call){auto before=watermark();call();auto a=ack(op,before);
        record(std::move(name),a.result==wire::ackSuccess,"void ACK proves adapter invocation only",a);}
    void dormantWake(std::string name,wire::Op op,std::function<void()> const& call,
        std::function<bool(media::Snapshot const&)> const& predicate,bool required){
        // All setup polls finish before the quiet interval. Thereafter only the
        // authenticated posted-message handler may poll until this phase ends.
        barrier();uiState_=state_=backend_->poll();
        auto settle=GetTickCount64();wait([&]{return GetTickCount64()-settle>=1500;},1800);
        const auto quiet=diagnostics().uiWakeups;const auto quietAt=GetTickCount64();
        wait([&]{return GetTickCount64()-quietAt>=3000;},3300);
        record(name+"-paused-dormant",diagnostics().uiWakeups==quiet,"3s paused interval: diagnostics only, no forced backend.poll; posted notifications remain serviced");
        std::uint64_t before{};for(auto const& a:diagnostics().recentAcknowledgements)before=std::max(before,a.request);
        const auto wakes=diagnostics().uiWakeups;call();uiState_=state_=backend_->poll(); // One ordinary immediate command poll.
        const bool immediate=predicate(uiState_);
        std::optional<media::IsolatedVlcAcknowledgement> replied;
        bool observed=wait([&]{auto d=diagnostics();for(auto const& a:d.recentAcknowledgements)
            if(a.request>before&&a.command==std::uint32_t(op))replied=a;
            return replied&&(immediate||d.uiWakeups>wakes)&&predicate(uiState_);},5000);
        state_=uiState_;
        record(name+"-native-ack",replied&&replied->result==wire::ackSuccess,"new exact-command ACK, with no forced ACK polling of backend state",replied);
        if(required||observed)record(name+(immediate?"-immediate-native-observation":"-posted-observation"),observed,
            immediate?"one ordinary immediate command poll already observed native result; later wakeup unnecessary and not claimed":
                "authenticated controller.copyData -> posted wakeup -> raw Snapshot; no recurring test poll");
        else unobserved(name+"-posted-observation","native invocation ACK present, but fixture/native clock did not expose an observable state change within5s");
    }
    void selected(bool subtitles,int id){
        bool ok=wait([&]{state_=backend_->poll();auto tracks=subtitles?backend_->subtitleTracks():backend_->audioTracks();
            return std::any_of(tracks.begin(),tracks.end(),[&](auto const& t){return t.id==id&&t.selected;});},5000);
        record(subtitles?"subtitle-selected-readback":"audio-selected-readback",ok,"actual adapter track list selected signed ID="+std::to_string(id));
    }
    void bindProcess(){
        if(!wait([&]{return diagnostics().processId!=0;},5000))throw std::runtime_error("Owned worker PID was not published.");
        auto d=diagnostics();process_.reset(OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_TERMINATE,FALSE,d.processId));
        record("worker-process-created",process_.value&&WaitForSingleObject(process_.value,0)==WAIT_TIMEOUT,"actual live process handle for published PID");
        auto& s=sessions_.back();s.pid=d.processId;s.created=processStart(process_.value);s.image=imagePath(process_.value);s.a=d.sessionA;s.b=d.sessionB;
        record("worker-process-identity",fs::equivalent(s.image,options_.worker)&&s.created&&(s.a||s.b),"worker image path + creation FILETIME + session nonce");
    }
    bool neverLaunched(media::IsolatedVlcDiagnostics const& d)const{
        return !d.processId&&!d.submitted&&!d.queued&&!d.outstanding&&backend_->ownedProcessId()==0&&
            backend_->poll().status==media::Status::stopped;
    }
    void open(fs::path const& path,std::string scenario,bool steady=true){
        if(backend_)throw std::runtime_error("Previous backend has not completed ownership release.");
        for(auto const& s:sessions_)if(!s.exitConfirmed)throw std::runtime_error("Worker overlap prohibited by prior session record.");
        backend_=media::makeIsolatedVlc(options_.runtime,options_.worker);cleanup_=false;
        SessionRecord session;session.name=std::move(scenario);sessions_.push_back(std::move(session));
        backend_->volume(0);backend_->mute(true);backend_->rate(1);
        auto c=backend_->capabilities();record("capabilities-declared",c.externalSubtitles&&c.videoSnapshot&&c.frameStep&&c.chapters&&c.timingDelays&&!c.nativeSettings,
            "declaration only; individual native outcomes are checked below");
        std::wstring error;record("open-proxy-admission",backend_->open(path.wstring(),video_,owner_,error),"asynchronous admission only; "+utf8(error));
        bindProcess();
        if(steady){observed("open-native-playing",[](auto const& s){return s.status==media::Status::playing&&s.duration>10&&s.position>.15&&s.volume==0&&s.muted;},15000);
            auto d=diagnostics();record("worker-handshake",d.connected&&d.sessionA==sessions_.back().a&&d.sessionB==sessions_.back().b,"actual connected session matches process record");barrier();}
    }
    bool close(){
        if(!backend_)return true;
        if(neverLaunched(diagnostics())){
            if(!sessions_.empty())sessions_.back().exitConfirmed=true;
            process_.reset();backend_.reset();cleanup_=true;retained_=false;
            record("no-worker-launched",true,"factory-only backend: zero PID/submitted/queued/outstanding and raw Stopped; no phantom process is retained");return true;
        }
        backend_->shutdown();
        const bool done=wait([&]{state_=backend_->poll();auto d=diagnostics();return d.exitConfirmed&&(!process_.value||WaitForSingleObject(process_.value,0)==WAIT_OBJECT_0);},6000);
        auto d=diagnostics();auto& s=sessions_.back();s.exitConfirmed=done;s.exitCode=d.processExitCode;s.forced=d.forcedTermination;
        cleanup_=done;retained_=!done;
        if(!done){save(true);return false;}
        if(process_.value){DWORD code{};if(!GetExitCodeProcess(process_.value,&code))throw std::runtime_error("Cannot read exited owned worker code.");
            if(code!=s.exitCode)throw std::runtime_error("Actual worker exit code differs from diagnostic exit code.");}
        const bool released=d.exitConfirmed&&backend_->ownedProcessId()==0;
        const bool deliberateCrash=s.name=="explicit-owned-worker-crash";
        const bool expectedCode=s.exitCode==(deliberateCrash?DWORD(0x4d50):DWORD(0));
        const bool graceful=!s.forced&&expectedCode;
        const auto exitCode=s.exitCode;
        process_.reset();backend_.reset();
        record("worker-exit-confirmed",released,"proxy actual exit + retained process handle signaled before replacement");
        record(deliberateCrash?"explicit-crash-exit-code":"normal-close-graceful-exit",graceful,
            "actual code="+std::to_string(exitCode)+"; forced termination is never accepted as normal Close");return true;
    }
    void ensureClose(){if(!close())throw std::runtime_error("Owned worker cleanup exceeded bound; ownership retained, no replacement.");}
    void pause(){invoked("pause-invoked",wire::Op::pause,[&]{backend_->pause();});observed("pause-state",[](auto const& s){return s.status==media::Status::paused;});}
    void seek(double target){invoked("seek-invoked",wire::Op::seek,[&]{backend_->seek(target);});
        observed("seek-clock",[=](auto const& s){return s.status==media::Status::paused&&std::abs(s.position-target)<.6;});}
    bool fittedOutput(int width,int height,RECT& result) const {
        HWND main=GetWindow(video_,GW_CHILD);
        HWND picture=main?GetWindow(main,GW_CHILD):nullptr;
        DWORD pid{};
        wchar_t name[128]{};
        if(!picture || !GetWindowThreadProcessId(picture,&pid) || pid!=backend_->ownedProcessId() ||
            !GetClassNameW(picture,name,128) || !std::wstring_view(name).starts_with(L"VLC video output ")) return false;
        RECT client{},rect{};
        if(!GetClientRect(main,&client) || client.right!=width || client.bottom!=height || !GetWindowRect(picture,&rect)) return false;
        SetLastError(ERROR_SUCCESS);
        if(!MapWindowPoints(HWND_DESKTOP,video_,reinterpret_cast<POINT*>(&rect),2) && GetLastError()!=ERROR_SUCCESS) return false;
        if(IsRectEmpty(&rect) || rect.left<0 || rect.top<0 || rect.right>width || rect.bottom>height ||
            std::abs(rect.left-(width-rect.right))>1 || std::abs(rect.top-(height-rect.bottom))>1 ||
            (rect.right-rect.left!=width && rect.bottom-rect.top!=height)) return false;
        result=rect;
        return true;
    }
    void verifyLargeResize(){
        RECT baseline{};
        const bool ready=wait([&]{return fittedOutput(480,270,baseline);},2000);
        record("owned-output-initial-fit",ready,"worker-owned picture HWND in host-client coordinates");
        auto resizeTo=[&](int w,int h){
            if(!SetWindowPos(video_,nullptr,0,0,w,h,SWP_NOACTIVATE|SWP_NOZORDER)) return false;
            backend_->resize(w,h);
            return true;
        };
        RECT narrow{};
        const bool shrunk=resizeTo(535,116) && wait([&]{return fittedOutput(535,116,narrow);},1500);
        const long long bw=baseline.right-baseline.left,bh=baseline.bottom-baseline.top;
        const long long nw=narrow.right-narrow.left,nh=narrow.bottom-narrow.top;
        const bool sameAspect=ready && shrunk && std::abs(bw*nh-bh*nw)<=std::max(bw,bh)+std::max(nw,nh);
        record("owned-output-short-viewport-fit",sameAspect,"visible centered rectangle "+
            std::to_string(nw)+"x"+std::to_string(nh)+" inside the 535x116 host, measured on the worker-owned HWND");
        RECT restored{};
        const bool grown=resizeTo(480,270) && wait([&]{return fittedOutput(480,270,restored);},1500);
        record("owned-output-restored-fit",ready && grown && EqualRect(&restored,&baseline),
            "same fitted picture rectangle after returning to the original viewport");
    }
    void videoControls(){
        pause();const auto pausedAt=state_.position;const auto hold=GetTickCount64();
        wait([&]{state_=backend_->poll();return GetTickCount64()-hold>=700;},1000);
        record("paused-clock-stable",state_.status==media::Status::paused&&std::abs(state_.position-pausedAt)<.2,"raw paused clock across 700ms");seek(3);
        record("owned-video-window-resize",SetWindowPos(video_,nullptr,0,0,480,270,SWP_NOACTIVATE|SWP_NOZORDER)!=FALSE,"owned test video HWND only");
        const auto beforeResize = watermark();
        for(int width = 420; width <= 480; ++width) backend_->resize(width, 270);
        barrier();
        const auto settled = diagnostics();
        const bool resizeSent = std::any_of(settled.recentAcknowledgements.begin(), settled.recentAcknowledgements.end(),
            [beforeResize](auto const& a) { return a.request > beforeResize && a.command == std::uint32_t(wire::Op::resize); });
        record("resize-keeps-worker-command-channel-free", !resizeSent, "61 layout notifications on the paused graph");
        RECT bounds{};record("owned-host-client-readback",GetClientRect(video_,&bounds)&&bounds.right==480&&bounds.bottom==270,"native host client dimensions only, renderer framing not assessed");
        verifyLargeResize();
        invoked("volume-invoked",wire::Op::volume,[&]{backend_->volume(37);});observed("volume-readback",[](auto const& s){return s.volume==37;});
        invoked("mute-off-invoked",wire::Op::mute,[&]{backend_->mute(false);});observed("mute-off-readback",[](auto const& s){return !s.muted;});
        invoked("mute-on-invoked",wire::Op::mute,[&]{backend_->mute(true);});observed("mute-on-readback",[](auto const& s){return s.muted;});
        invoked("rate-invoked",wire::Op::rate,[&]{backend_->rate(1.25);});observed("rate-readback",[](auto const& s){return std::abs(s.rate-1.25)<.01;});
        invoked("rate-reset-invoked",wire::Op::rate,[&]{backend_->rate(1);});observed("rate-reset-readback",[](auto const& s){return std::abs(s.rate-1)<.01;});
        std::vector<media::Track> audio,subs;
        bool tracks=wait([&]{audio=backend_->audioTracks();subs=backend_->subtitleTracks();
            return std::count_if(audio.begin(),audio.end(),[](auto const& t){return t.id>=0;})>=2&&
                std::count_if(subs.begin(),subs.end(),[](auto const& t){return t.id>=0;})>=1;},5000);
        record("multitrack-fixture",tracks,"explicit fixture must expose at least 2 nonnegative audio and 1 embedded subtitle IDs; external subtitle adds another");
        for(auto const& t:audio)if(t.id>=0){invoked("audio-select-invoked",wire::Op::audioTrack,[&]{backend_->audioTrack(t.id);});selected(false,t.id);}
        if(std::any_of(audio.begin(),audio.end(),[](auto const& t){return t.id==-1;})){
            invoked("audio-off-signed-id",wire::Op::audioTrack,[&]{backend_->audioTrack(-1);});selected(false,-1);
            int id=std::find_if(audio.begin(),audio.end(),[](auto const& t){return t.id>=0;})->id;
            invoked("audio-restore-invoked",wire::Op::audioTrack,[&]{backend_->audioTrack(id);});selected(false,id);
        }else unobserved("audio-off-readback","native track list does not expose ID -1; no disable success is inferred");
        for(auto const& t:subs)if(t.id>=0){invoked("subtitle-select-invoked",wire::Op::subtitleTrack,[&]{backend_->subtitleTrack(t.id);});selected(true,t.id);}
        invoked("subtitle-off-signed-id",wire::Op::subtitleTrack,[&]{backend_->subtitleTrack(-1);});selected(true,-1);
        auto before=watermark();const bool added=backend_->addSubtitle(options_.subtitle.wstring());auto a=ack(wire::Op::addSubtitle,before);
        record("external-subtitle-native-result",added&&a.result==wire::ackBooleanTrue,"actual addSubtitle boolean + exact ACK; renders not assessed",a);
        const auto oldCount=std::count_if(subs.begin(),subs.end(),[](auto const& t){return t.id>=0;});
        record("external-subtitle-track-added",wait([&]{auto current=backend_->subtitleTracks();return std::count_if(current.begin(),current.end(),[](auto const& t){return t.id>=0;})>oldCount;},5000),"new nonnegative native track ID after adding explicit SRT");
        const auto missing=options_.output/L"missing-subtitle.srt";before=watermark();const bool bad=backend_->addSubtitle(missing.wstring());a=ack(wire::Op::addSubtitle,before);
        record("missing-subtitle-native-false",!bad&&a.result==wire::ackBooleanFalse,"actual optional failure, not fabricated success",a);
        observed("optional-failure-keeps-playback",[](auto const& s){return s.status==media::Status::paused;});
        const auto png=options_.output/L"snapshot-\u6e2c\u8a66-\u00e9.png";before=watermark();const bool shot=backend_->snapshot(png.wstring());a=ack(wire::Op::snapshot,before);
        record("snapshot-native-result",shot&&a.result==wire::ackBooleanTrue,"actual native snapshot bool + exact ACK; file completion checked separately",a);
        UINT width{},height{};const bool pngComplete=wait([&]{return readablePng(png,width,height);},7000);
        record("snapshot-png-file-complete",pngComplete,"all PNG scanlines decode, dimensions="+std::to_string(width)+"x"+std::to_string(height));
        for(auto [target,delay]:{std::pair{media::timing::Target::audio,std::int64_t(125000)},
            std::pair{media::timing::Target::subtitles,std::int64_t(-75000)},std::pair{media::timing::Target::audio,std::int64_t(0)},
            std::pair{media::timing::Target::subtitles,std::int64_t(0)}}){
            before=watermark();const auto result=backend_->setTimingDelay(target,delay);a=ack(wire::Op::timing,before);
            record("timing-native-outcome",(result==media::timing::Outcome::accepted||result==media::timing::Outcome::submitted)&&a.result==int(media::timing::Outcome::accepted),
                "target="+std::to_string(int(target))+" signed microseconds="+std::to_string(delay)+" callerOutcome="+std::to_string(int(result))+"; no timing getter/audible sync proof",a);
        }
        seek(0);invoked("chapter-next-invoked",wire::Op::chapter,[&]{backend_->chapter(1);});
        if(options_.chapter)observed("chapter-next-native-clock",[&](auto const& s){return std::abs(s.position-*options_.chapter)<.75;});
        else unobserved("chapter-next-native-clock","no explicit expected next chapter timestamp supplied; invocation only");
        invoked("chapter-previous-invoked",wire::Op::chapter,[&]{backend_->chapter(-1);});
        if(options_.chapter)observed("chapter-previous-native-clock",[](auto const& s){return s.position<.75;});
        else unobserved("chapter-previous-native-clock","no explicit fixture chapter contract supplied; invocation only");
        seek(2);invoked("resume-invoked",wire::Op::play,[&]{backend_->play();});
        observed("resume-native-clock",[](auto const& s){return s.status==media::Status::playing&&s.position>2.3;});
        invoked("stop-invoked",wire::Op::stop,[&]{backend_->stop();});observed("stop-native-state",[](auto const& s){return s.status==media::Status::stopped&&s.position<.2;});
        record("stop-preserves-owned-worker",backend_->ownedProcessId()==sessions_.back().pid&&WaitForSingleObject(process_.value,0)==WAIT_TIMEOUT,"Stop preserves this session; only Close owns worker teardown");
        invoked("stop-play-invoked",wire::Op::play,[&]{backend_->play();});observed("stop-play-native-clock",[](auto const& s){return s.status==media::Status::playing&&s.position>.25;},10000);
        pause();seek(2);
        dormantWake("dormant-play",wire::Op::play,[&]{backend_->play();},[](auto const& s){return s.status==media::Status::playing&&s.position>=1.8;},true);
        pause();seek(0);
        dormantWake("dormant-chapter",wire::Op::chapter,[&]{backend_->chapter(1);},[&](auto const& s){
            return options_.chapter&&std::abs(s.position-*options_.chapter)<.75;},options_.chapter.has_value());
    }
    void frameInteraction(){
        // Keep this opt-in interaction in its own final session. A raw clock
        // limitation after frame stepping must remain visible without hiding
        // independent chapter, transport, audio, failure and crash outcomes.
        pause();seek(3);
        const auto frameAt=state_.position;
        invoked("frame-step-invoked",wire::Op::nextFrame,[&]{backend_->nextFrame();});
        if(wait([&]{state_=backend_->poll();return state_.status==media::Status::paused&&state_.position>frameAt+.001&&state_.position<frameAt+1.5;},2500))
            record("frame-step-native-clock",true,"raw paused clock advanced once after frame command; decoded frame pixels not assessed");
        else unobserved("frame-step-native-clock","ACK proved invocation, but one-frame clock change was not exposed within 2.5s; no frame-delivery success inferred");
        const auto dormantFrameAt=state_.position;
        dormantWake("dormant-frame",wire::Op::nextFrame,[&]{backend_->nextFrame();},[=](auto const& s){
            return s.status==media::Status::paused&&s.position>dormantFrameAt+.001&&s.position<dormantFrameAt+1.5;},false);
        // Preserve the original strict seek-zero check and its failure. No
        // optimistic target, widened tolerance or clock substitution is used.
        seek(0);
    }
public:
    explicit Suite(Options options,DpiState dpi):options_(std::move(options)),dpi_(dpi){
        if(!dpi_.matchesPMv2)throw std::runtime_error("Owned test process must be PMv2 before creating HWNDs.");
        WNDCLASSW wc{};wc.lpfnWndProc=windowProc;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"MediaPlayer.IsolatedVlc.Integration.v1";
        if(!RegisterClassW(&wc)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)throw std::runtime_error("Cannot register owned test window.");
        owner_=CreateWindowExW(0,wc.lpszClassName,L"Isolated VLC integration",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,0,0,640,400,nullptr,nullptr,wc.hInstance,this);
        video_=owner_?CreateWindowExW(0,L"STATIC",L"",WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN,0,0,640,360,owner_,nullptr,wc.hInstance,nullptr):nullptr;
        if(!owner_||!video_)throw std::runtime_error("Cannot create owned hidden video/controller HWNDs.");
        record("test-process-pmv2",dpi_.matchesPMv2,"SetProcessDpiAwarenessContext(PMv2) before window creation; result="+
            std::to_string(dpi_.setAccepted)+" error="+std::to_string(dpi_.setError));
    }
    ~Suite(){
        // Keep HWNDs alive if evidence publication itself throws. Never let a
        // partially reported exception destroy native host windows first.
        if(backend_){media::IsolatedVlcDiagnostics initial;const bool noProcess=media::isolatedVlcDiagnostics(*backend_,initial)&&neverLaunched(initial);
            if(!noProcess){backend_->shutdown();while(!wait([&]{media::IsolatedVlcDiagnostics d;
                return media::isolatedVlcDiagnostics(*backend_,d)&&d.exitConfirmed;},1000)){}}
            backend_.reset();}
        if(video_)DestroyWindow(video_);if(owner_)DestroyWindow(owner_);
    }
    int run(){
        try{
            const auto unicode=options_.output/(L"ordinary-\u6e2c\u8a66-\u00e9-\U0001F3AC"+options_.video.extension().wstring());
            record("unicode-fixture-copy",fs::copy_file(options_.video,unicode,fs::copy_options::none),"explicit video copied only under fresh test evidence directory");
            open(unicode,"unicode-multitrack-video");videoControls();ensureClose();
            open(options_.audio,"ordinary-audio");pause();seek(2);invoked("audio-resume-invoked",wire::Op::play,[&]{backend_->play();});
            observed("ordinary-audio-clock",[](auto const& s){return s.status==media::Status::playing&&s.position>2.25;});ensureClose();
            open(options_.video,"immediate-open-close",false);ensureClose();
            const auto missing=options_.output/L"missing-media.mkv";open(missing,"invalid-source",false);
            observed("invalid-source-native-error",[](auto const& s){return s.status==media::Status::error&&!s.error.empty();},15000);
            bool rejected=false;for(auto const& a:diagnostics().recentAcknowledgements)
                if(a.command==std::uint32_t(wire::Op::open)&&a.result==wire::ackBooleanFalse)rejected=true;
            record("invalid-source-open-native-false",rejected,"actual unchanged adapter Open false ACK, independent of proxy admission");ensureClose();
            if(options_.crash){
                open(options_.video,"explicit-owned-worker-crash");pause();barrier();uiState_=state_=backend_->poll();
                // After setup, only the authenticated posted controller handler
                // may poll. In particular, the crash wait cannot manufacture a
                // terminal notification by repeatedly reading the proxy cache.
                const auto settleAt=GetTickCount64();wait([&]{return GetTickCount64()-settleAt>=1500;},1800);
                const auto quiet=diagnostics().uiWakeups;const auto quietAt=GetTickCount64();
                wait([&]{return GetTickCount64()-quietAt>=3000;},3300);
                record("crash-paused-dormant",diagnostics().uiWakeups==quiet,"3s diagnostics-only quiet paused interval; no forced backend.poll");
                auto d=diagnostics();BOOL inJob{};
                record("crash-target-owned-and-job-scoped",d.processId==sessions_.back().pid&&backend_->ownedProcessId()==d.processId&&
                    d.sessionA==sessions_.back().a&&d.sessionB==sessions_.back().b&&processStart(process_.value)==sessions_.back().created&&
                    fs::equivalent(imagePath(process_.value),options_.worker)&&IsProcessInJob(process_.value,nullptr,&inJob)&&inJob,
                    "only exact live PID+creation+session+image in a job may be deliberately terminated");
                const auto beforeCrashWake=diagnostics().uiWakeups;
                record("explicit-owned-worker-crash-request",TerminateProcess(process_.value,0x4d50)!=FALSE,"explicit test flag; terminate exact retained owned process handle only");
                const bool notified=wait([&]{return diagnostics().uiWakeups>beforeCrashWake&&uiState_.status==media::Status::error;},7000);
                state_=uiState_;
                record("worker-crash-posted-terminal-error",notified,"dormant Paused -> authenticated copyData -> posted handler -> Error; no forced terminal-state poll");
                record("crashed-owned-process-signaled",WaitForSingleObject(process_.value,0)==WAIT_OBJECT_0,"retained exact owned process handle is independently signaled");
                ensureClose();
                open(options_.video,"recovery-after-owned-crash");ensureClose();
            }else unobserved("owned-worker-crash","not requested; no crash/recovery claim");
            open(options_.video,"frame-step-interaction");frameInteraction();ensureClose();
        }catch(std::exception const& error){failure_=error.what();std::cerr<<"INTEGRATION_FAIL "<<failure_<<std::endl;
            try{if(backend_&&!close())retained_=true;}catch(std::exception const& cleanupError){
                // A report publication fault after close() confirmed exit and
                // released the backend is not a retained native process.
                if(backend_){cleanup_=false;retained_=true;}
                failure_+="; cleanup: "+std::string(cleanupError.what());}}
        save(true);
        // A cleanup failure is not permission to destroy the video HWND or abandon
        // the proxy's owned thread/process. Evidence is flushed first. The driver
        // records a retained test PID and never force-kills it or starts another.
        if(retained_){std::cerr<<"OWNERSHIP_RETAINED testPid="<<GetCurrentProcessId()<<std::endl;
            while(!wait([&]{return diagnostics().exitConfirmed&&(!process_.value||WaitForSingleObject(process_.value,0)==WAIT_OBJECT_0);},1000)){}
            retained_=false;try{close();}catch(...){}save(true);}
        return failure_.empty()&&!evidenceIoFailureTotal_?0:1;
    }
};
}
int wmain(int argc,wchar_t** argv){
    DpiState dpi;dpi.setAccepted=SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)!=FALSE;
    dpi.setError=dpi.setAccepted?ERROR_SUCCESS:GetLastError();
    dpi.matchesPMv2=AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(),DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)!=FALSE;
    const auto initialized=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    if(FAILED(initialized)){std::cerr<<"COM initialization failed\n";return 2;}
    struct Uninitialize{~Uninitialize(){CoUninitialize();}} uninitialize;
    try{Suite suite(parse(argc,argv),dpi);return suite.run();}
    catch(std::exception const& error){std::cerr<<"INTEGRATION_SETUP_FAIL "<<error.what()<<std::endl;return 2;}
}

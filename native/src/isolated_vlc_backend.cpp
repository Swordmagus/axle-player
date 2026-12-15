#include "isolated_vlc_backend.h"
#include "audio_reference.h"
#include "backend_debug.h"
#include "backend_runtime.h"
#include "ffi_guard.h"
#include "vlc_composition_contract.h"
#include "vlc_worker_protocol.h"
#include "vlc_worker_request_queue.h"
#include "win32_handle.h"
#include <objbase.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <utility>

namespace media {
namespace {
namespace wire=vlc_worker;
// Reserve one outstanding slot for graceful Close, including after a command
// times out and must retain its identity for a possible late native reply.
constexpr std::size_t outstandingBound=127, acknowledgementBound=64;
constexpr DWORD sendBudgetMs=350, startupBudgetMs=10000, gracefulCloseMs=2500,
    forcedCloseMs=1000, shutdownBudgetMs=gracefulCloseMs+forcedCloseMs+200,
    booleanAcknowledgementMs=750;
std::wstring quote(std::wstring_view value) {
    std::wstring out=L"\"";std::size_t slashes=0;
    for(auto ch:value) {
        if(ch==L'\\'){++slashes;continue;}
        out.append(ch==L'\"'?slashes*2+1:slashes,L'\\');slashes=0;out+=ch;
    }
    out.append(slashes*2,L'\\');out+=L'\"';return out;
}
bool windowOwned(HWND window,DWORD pid) {
    DWORD actual{};return IsWindow(window) && GetWindowThreadProcessId(window,&actual) && actual==pid;
}
bool validText(std::wstring_view value) {return !value.empty() && value.find(L'\0')==value.npos;}

// Diagnostic readback only. VLC owns both renderer windows.
struct ResizeSample {
    LARGE_INTEGER start{}, end{};
    FILETIME utc{};
    RECT ownerWindow{}, hostClient{}, mainWindow{}, pictureWindow{};
    DWORD workerPid{};
    int requestedWidth{}, requestedHeight{};
    bool accepted{}, haveOwner{}, haveMain{}, havePicture{};
};

static ResizeSample sampleResize(HWND host, DWORD workerPid, int width, int height) {
    ResizeSample s{};
    QueryPerformanceCounter(&s.start);
    GetSystemTimePreciseAsFileTime(&s.utc);
    s.requestedWidth=width; s.requestedHeight=height; s.workerPid=workerPid;
    s.accepted=host && GetClientRect(host,&s.hostClient) && width>0 && height>0 &&
        width==s.hostClient.right && height==s.hostClient.bottom;
    if (host) s.haveOwner=GetWindowRect(GetAncestor(host,GA_ROOT),&s.ownerWindow);
    HWND main=host?GetWindow(host,GW_CHILD):nullptr;
    wchar_t mainClass[128]{}, outputClass[128]{};
    constexpr std::wstring_view mainPrefix=L"VLC video main ", outputPrefix=L"VLC video output ";
    if (main && !GetWindow(main,GW_HWNDNEXT) && windowOwned(main,workerPid) &&
        GetClassNameW(main,mainClass,128) && std::wstring_view(mainClass).starts_with(mainPrefix)) {
        s.haveMain=GetWindowRect(main,&s.mainWindow);
        HWND picture=GetWindow(main,GW_CHILD);
        if (picture && !GetWindow(picture,GW_HWNDNEXT) && windowOwned(picture,workerPid) &&
            GetClassNameW(picture,outputClass,128) && std::wstring_view(outputClass).starts_with(outputPrefix) &&
            std::wstring_view(mainClass).substr(mainPrefix.size())==std::wstring_view(outputClass).substr(outputPrefix.size()))
            s.havePicture=GetWindowRect(picture,&s.pictureWindow);
    }
    QueryPerformanceCounter(&s.end);
    return s;
}

// Only accepted host sizes wake the renderer. A replacement output or a
// restore to the same size still needs its own redraw.
class AcceptedVlcSize {
    SIZE size_{};
    HWND output_{};
public:
    void notify(HWND host, HANDLE event, int width, int height) {
        if (width <= 0 || height <= 0) {
            size_ = {};
            output_ = nullptr;
            return;
        }
        RECT client{};
        if (!event || !GetClientRect(host, &client) ||
            client.right != width || client.bottom != height) return;
        HWND output = GetWindow(host, GW_CHILD);
        if (width == size_.cx && height == size_.cy && output == output_) return;
        // The vout thread coordinates its own window and GPU resize from this
        // wake. Posting a second resize directly to the child can overtake it.
        if (SetEvent(event)) {
            size_ = {width, height};
            output_ = output;
        }
    }
};

// Builds a restricted primary token for the untrusted VLC worker (BUG-002):
// strips privileges via DISABLE_MAX_PRIVILEGE (retaining SeChangeNotifyPrivilege
// and user SID read access to local media files and Medium IL for WM_COPYDATA),
// and strips Administrators if the parent happens to run elevated (LUA_TOKEN).
win32::UniqueHandle createRestrictedWorkerToken() noexcept {
    win32::UniqueHandle processToken;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY,
                          processToken.put())) {
        return {};
    }
    DWORD flags = DISABLE_MAX_PRIVILEGE;
    TOKEN_ELEVATION elevation{};
    DWORD returned = 0;
    if (GetTokenInformation(processToken.get(), TokenElevation, &elevation, sizeof(elevation), &returned) &&
        elevation.TokenIsElevated) {
        flags |= LUA_TOKEN;
    }
    win32::UniqueHandle restricted;
    if (!CreateRestrictedToken(processToken.get(), flags, 0, nullptr, 0, nullptr, 0, nullptr, restricted.put())) {
        if ((flags & LUA_TOKEN) != 0) {
            if (!CreateRestrictedToken(processToken.get(), DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr, 0, nullptr, restricted.put())) {
                return {};
            }
        } else {
            return {};
        }
    }
    return restricted;
}

bool configureWorkerJobSandbox(HANDLE job) noexcept {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
        JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
        JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        return false;
    }
    // Restrict dangerous global UI operations while keeping HWND embedding and
    // WM_COPYDATA/DirectComposition functional.
    JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
    ui.UIRestrictionsClass =
        JOB_OBJECT_UILIMIT_EXITWINDOWS |
        JOB_OBJECT_UILIMIT_READCLIPBOARD |
        JOB_OBJECT_UILIMIT_WRITECLIPBOARD |
        JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS |
        JOB_OBJECT_UILIMIT_DISPLAYSETTINGS;
    (void)SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof(ui));
    return true;
}

class ResizeTrace {
    static constexpr std::size_t capacity=2048;
    std::filesystem::path filename_;
    std::array<ResizeSample,capacity> samples_{};
    std::size_t count_{};
public:
    explicit ResizeTrace(std::filesystem::path filename):filename_(std::move(filename)) {}
    static std::unique_ptr<ResizeTrace> fromEnvironment() noexcept {
        try {
            constexpr auto var=L"MEDIA_PLAYER_VLC_RESIZE_TRACE_DIR";
            const DWORD size=GetEnvironmentVariableW(var,nullptr,0);
            if (size<2 || size>32767) return {};
            std::wstring directory(size,L'\0');
            if (GetEnvironmentVariableW(var,directory.data(),size)!=size-1) return {};
            directory.resize(size-1);
            std::filesystem::path root(directory);
            if (!root.is_absolute() || !std::filesystem::is_directory(root)) return {};
            LARGE_INTEGER stamp{};
            QueryPerformanceCounter(&stamp);
            return std::make_unique<ResizeTrace>(root/(L"vlc-resize-"+std::to_wstring(GetCurrentProcessId())+
                L"-"+std::to_wstring(stamp.QuadPart)+L".csv"));
        } catch (...) {
            ffi::classifyCurrentException("IsolatedVlc::ResizeTrace::fromEnvironment");
            return {};
        }
    }
    void record(HWND host,DWORD pid,int width,int height) {
        samples_[count_++%capacity]=sampleResize(host,pid,width,height);
    }
    ~ResizeTrace() {
        if (!count_) return;
        win32::UniqueHandle file(CreateFileW(filename_.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
        if (!file) return;
        auto write=[&](const char* bytes,std::size_t length){
            DWORD written{};
            return WriteFile(file.get(),bytes,static_cast<DWORD>(length),&written,nullptr) && written==length;
        };
        constexpr char header[]="sequence,qpc_start,qpc_end,qpc_frequency,utc_filetime,worker_pid,requested_w,requested_h,"
            "accepted,host_client_w,host_client_h,owner_valid,owner_l,owner_t,owner_r,owner_b,"
            "main_valid,main_l,main_t,main_r,main_b,picture_valid,picture_l,picture_t,picture_r,picture_b\n";
        LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
        bool ok=write(header,sizeof(header)-1);
        for (auto i=count_>capacity?count_-capacity:0;ok && i<count_;++i) {
            const auto& s=samples_[i%capacity];
            auto utc=(static_cast<unsigned long long>(s.utc.dwHighDateTime)<<32)|s.utc.dwLowDateTime;
            char line[512];
            const int n=std::snprintf(line,sizeof(line),"%zu,%lld,%lld,%lld,%llu,%lu,%d,%d,%d,%ld,%ld,"
                "%d,%ld,%ld,%ld,%ld,%d,%ld,%ld,%ld,%ld,%d,%ld,%ld,%ld,%ld\n",
                i,s.start.QuadPart,s.end.QuadPart,frequency.QuadPart,utc,s.workerPid,s.requestedWidth,s.requestedHeight,
                s.accepted,s.hostClient.right,s.hostClient.bottom,s.haveOwner,s.ownerWindow.left,s.ownerWindow.top,
                s.ownerWindow.right,s.ownerWindow.bottom,s.haveMain,s.mainWindow.left,s.mainWindow.top,s.mainWindow.right,
                s.mainWindow.bottom,s.havePicture,s.pictureWindow.left,s.pictureWindow.top,s.pictureWindow.right,s.pictureWindow.bottom);
            ok=n>0 && std::size_t(n)<sizeof(line) && write(line,std::size_t(n));
        }
    }
};

class IsolatedVlcBackend final:public Backend {
    std::filesystem::path runtime_,executable_;
    mutable std::mutex mutex_;
    Snapshot state_;
    std::vector<Track> audio_,subtitles_;
    bool navigationSupported_ = false;
    unsigned navigationVersion_ = 0;
    int interactiveMenu_ = -1;
    wire::NavigationRequests navigationRequests_;
    struct EqualizerRequest {
        std::uint64_t id{}, deadline{};
        bool dispatchStarted{};
        std::promise<SubmissionResult> completion;
    };
    bool equalizerSupported_{};
    // The Open intent becomes immutable before the IPC thread starts.
    // Only renderer evidence received from this worker can set flags.
    bool rendererRequested_{};
    std::uint32_t rendererFlags_{};
    std::optional<EqualizerRequest> equalizerRequest_;
    std::uint64_t retiredEqualizer_{};
    wire::RequestQueue queue_;
    wire::AckTracker outstanding_;
    std::unordered_set<std::uint64_t> dispatched_;
    std::array<std::optional<std::uint64_t>,3> optionalInFlight_{};
    std::array<std::optional<wire::AckRecord>,3> optionalResults_{};
    IsolatedVlcDiagnostics diagnostics_;
    std::jthread thread_;
    win32::UniqueHandle wake_, finished_, acknowledged_;
    std::atomic<bool> closing_{false};
    std::unique_ptr<ResizeTrace> resizeTrace_=ResizeTrace::fromEnvironment();
    win32::UniqueHandle resizeEvent_;
    win32::UniqueHandle surface_, surfaceReady_, surfaceExtent_; // Private parent copies.
    HANDLE childSurface_{}, childReady_{}, childExtent_{}; // Values in the owned worker.
    AcceptedVlcSize acceptedSize_;
    std::atomic<bool> shutdownRequested_{false};
    std::atomic<HWND> endpoint_{nullptr};
    wire::Session session_{};
    HWND video_=nullptr;
    HWND controller_=nullptr;
    ULONGLONG retireStarted_{};
    int desiredVolume_=70;
    bool desiredMute_=false,opened_=false;
    double desiredRate_=1;
    // The following handles/window are used only by the IPC thread.
    win32::UniqueHandle process_, job_;
    HWND worker_=nullptr;
    DWORD pid_{};
    ULONGLONG launched_{},closeAt_{};
    ULONGLONG nextTerminationRetry_{};
    bool closeSent_=false,terminationSent_=false,jobAssigned_=false;
    bool notificationPending_=false;
    ULONGLONG nextNotificationAt_{};

    static bool tracksEqual(std::vector<Track> const& a,std::vector<Track> const& b) {
        return a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),[](Track const& x,Track const& y){
            return x.id==y.id && x.name==y.name && x.selected==y.selected;
        });
    }
    static bool meaningfulStatusChange(Snapshot const& before,Snapshot const& after) {
        return before.status!=after.status || before.path!=after.path || before.title!=after.title ||
            before.error!=after.error || before.duration!=after.duration || before.volume!=after.volume ||
            before.muted!=after.muted || before.rate!=after.rate ||
            (before.position!=after.position && (before.status!=Status::playing || after.status!=Status::playing));
    }

    static std::optional<std::size_t> optionalIndex(wire::Op op) {
        if(op==wire::Op::addSubtitle)return 0;
        if(op==wire::Op::snapshot)return 1;
        if(op==wire::Op::timing)return 2;
        return std::nullopt;
    }
    void resolveUnknownLocked(std::uint64_t request,wire::Ack ack) {
        if(auto index=optionalIndex(ack.command);index && optionalInFlight_[*index]==request) {
            optionalInFlight_[*index].reset();
            optionalResults_[*index]=wire::AckRecord{request,ack.command,ack.result};
        }
        for(auto& unknown:diagnostics_.outcomeUnknown)if(unknown.request==request) {
            unknown.acknowledged=true;unknown.result=ack.result;
        }
    }
    bool retireNavigationLocked(std::uint64_t id) {
        const bool removed=queue_.erase(id);
        outstanding_.abandon(id);
        dispatched_.erase(id);
        return removed;
    }
    void finishEqualizerLocked(std::uint64_t id, SubmissionResult result) {
        if (!equalizerRequest_ || equalizerRequest_->id != id) return;
        equalizerRequest_->completion.set_value(result);
        retiredEqualizer_ = id;
        equalizerRequest_.reset();
    }
    void expireEqualizerLocked(std::uint64_t now) {
        if (!equalizerRequest_ || now < equalizerRequest_->deadline) return;
        const auto id = equalizerRequest_->id;
        queue_.erase(id);
        outstanding_.abandon(id);
        dispatched_.erase(id);
        finishEqualizerLocked(id, equalizerRequest_->dispatchStarted ?
            SubmissionResult::unknown : SubmissionResult::rejected);
    }
    void expireNavigationLocked(std::uint64_t now) {
        navigationRequests_.expire(now,[this](auto id){return retireNavigationLocked(id);});
    }

    static LRESULT CALLBACK windowProc(HWND window,UINT message,WPARAM wp,LPARAM lp) {
        auto self=reinterpret_cast<IsolatedVlcBackend*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE) {
            self=static_cast<IsolatedVlcBackend*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(message==WM_COPYDATA && self) return self->receive(reinterpret_cast<HWND>(wp),reinterpret_cast<COPYDATASTRUCT*>(lp));
        return DefWindowProcW(window,message,wp,lp);
    }
    void rejectProtocol() {std::lock_guard lock(mutex_);++diagnostics_.protocolRejected;}
    diagnostic::Origin workerErrorOrigin() const {
        // The legacy worker error packet has no category. Check the same
        // app-local requirements as VlcBackend::open on this IPC thread.
        // Neither decoder messages nor the media path influence routing.
        for (const auto* component : {L"libvlc.dll", L"libvlccore.dll", L"plugins"}) {
            const auto path = runtime_ / component;
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                const auto code = GetLastError();
                if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)
                    return MEDIA_ORIGIN(runtimeMissing).with(diagnostic::Code::win32, code);
            }
        }
        return MEDIA_ORIGIN(workerReported);
    }
    LRESULT receive(HWND sender,const COPYDATASTRUCT* data) noexcept {
        try {
            if(!data || data->dwData!=wire::magic || !data->lpData || data->cbData>wire::maxPacketBytes ||
                !pid_ || !windowOwned(sender,pid_) || !process_ || WaitForSingleObject(process_.get(),0)!=WAIT_TIMEOUT) {
                rejectProtocol();return FALSE;
            }
            auto packet=wire::decode({static_cast<const std::uint8_t*>(data->lpData),data->cbData});
            if(!packet || packet->session!=session_) {rejectProtocol();return FALSE;}
            if(packet->op==wire::Op::hello) {
                wire::Reader in(packet->payload);auto pid=in.u32();in.done();
                if(pid!=pid_ || packet->request!=0 || (worker_ && worker_!=sender)) {rejectProtocol();return FALSE;}
                worker_=sender;std::lock_guard lock(mutex_);diagnostics_.connected=true;return TRUE;
            }
            if(sender!=worker_) {rejectProtocol();return FALSE;}
            if (packet->op == wire::Op::rendererStatus) {
                const auto flags = wire::readRendererStatus(*packet, session_, rendererRequested_);
                bool changed = false;
                {
                    std::lock_guard lock(mutex_);
                    if (!opened_ || closing_.load() || !diagnostics_.connected) return FALSE;
                    // Malformed evidence from this session invalidates any earlier
                    // confirmation. Foreign senders/sessions were rejected above.
                    const auto next = flags.value_or(0);
                    if (rendererFlags_ != next) { notificationPending_ = true; changed = true; }
                    rendererFlags_ = next;
                    if (!flags) { ++diagnostics_.protocolRejected; return FALSE; }
                }
                if (changed) notifyStateChanged();
                return TRUE;
            }
            if (packet->op == wire::Op::equalizerAvailable && !packet->request) {
                wire::Reader in(packet->payload);
                const auto version = in.u32();
                in.done();
                if (version != wire::equalizerVersion) return FALSE;
                bool changed = false;
                {
                    std::lock_guard lock(mutex_);
                    if (closing_.load()) return FALSE;
                    if (!equalizerSupported_) { notificationPending_ = true; changed = true; }
                    equalizerSupported_ = true;
                }
                if (changed) notifyStateChanged();
                return TRUE;
            }
            if (packet->op == wire::Op::navigationAvailable && !packet->request &&
                  (packet->payload.empty() || (packet->payload.size()==1 &&
                   (packet->payload[0]>=1 && packet->payload[0]<=3)))) {
                std::lock_guard lock(mutex_);
                navigationSupported_ = true;
                navigationVersion_ = packet->payload.empty() ? 0 : packet->payload.front();
                return TRUE;
            }
            if (packet->op == wire::Op::navigation) {
                std::lock_guard lock(mutex_);
                if (!navigationRequests_.awaitsRead(packet->request) ||
                    !outstanding_.pending(packet->request, wire::Op::getNavigation))
                    return navigationRequests_.retired(packet->request,wire::Op::getNavigation);
                auto choices = wire::readNavigation(packet->payload);
                interactiveMenu_ = choices.interactiveMenu;
                navigationRequests_.publishRead(packet->request,std::move(choices));
                return TRUE;
            }
            if(packet->op==wire::Op::status) {
                auto observed=wire::readStatus(packet->payload);
                if (observed.status==Status::error) observed.origin=workerErrorOrigin();
                bool changed = false;
                {
                    std::lock_guard lock(mutex_);
                    if(!closing_.load()) {
                        if (observed.origin) diagnosticSink_.publish(observed.origin);
                        const bool delta = meaningfulStatusChange(state_,observed);
                        notificationPending_=notificationPending_ || delta;
                        changed = delta;
                        state_=std::move(observed);
                    }
                }
                if (changed) notifyStateChanged();
                return TRUE;
            }
            if(packet->op==wire::Op::tracks) {
                auto [subtitles,tracks]=wire::readTracks(packet->payload);
                bool changed = false;
                {
                    std::lock_guard lock(mutex_);
                    if(!closing_.load()) {
                        auto& previous=subtitles?subtitles_:audio_;
                        const bool delta = !tracksEqual(previous,tracks);
                        notificationPending_=notificationPending_ || delta;
                        changed = delta;
                        previous=std::move(tracks);
                    }
                }
                if (changed) notifyStateChanged();
                return TRUE;
            }
            if(packet->op==wire::Op::ack) {
                auto ack=wire::readAck(packet->payload);
                bool openRejected = false;
                {
                    std::lock_guard lock(mutex_);
                    if (ack.command == wire::Op::setEqualizer && packet->request &&
                        packet->request <= retiredEqualizer_) return TRUE;
                    if (navigationRequests_.retired(packet->request,ack.command) &&
                        !outstanding_.pending(packet->request,ack.command)) return TRUE;
                    if (auto prior=outstanding_.find(packet->request))
                        return prior->op==ack.command && prior->result==ack.result;
                    if(!outstanding_.apply(packet->request,ack)) {++diagnostics_.protocolRejected;return FALSE;}
                    ++diagnostics_.acknowledged;
                    if (ack.command == wire::Op::setEqualizer)
                        finishEqualizerLocked(packet->request, wire::equalizerOutcome(ack.result));
                    if (ack.command==wire::Op::getNavigation) navigationRequests_.finishRead(packet->request);
                    if (ack.command==wire::Op::chooseNavigation)
                        navigationRequests_.finishSelection(packet->request,ack.result==wire::ackBooleanTrue ?
                            NavigationSubmission::submitted : NavigationSubmission::rejected);
                    dispatched_.erase(packet->request);resolveUnknownLocked(packet->request,ack);
                    auto& recent=diagnostics_.recentAcknowledgements;
                    if(recent.size()==acknowledgementBound) recent.erase(recent.begin());
                    recent.push_back({packet->request,static_cast<std::uint32_t>(ack.command),ack.result});
                    if(ack.command==wire::Op::open && ack.result!=wire::ackBooleanTrue && !closing_.load()) {
                        state_.status=Status::error;
                        if (!state_.origin) state_.origin=MEDIA_ORIGIN(sourceRejected);
                        diagnosticSink_.publish(state_.origin);
                        if (state_.error.empty()) state_.error=L"The isolated VLC worker rejected the media source.";
                        openRejected = true;
                    }
                    if (!closing_.load() && ack.result==wire::ackBooleanFalse &&
                        (ack.command==wire::Op::chooseNavigation || ack.command==wire::Op::setEqualizer)) {
                        auto origin=MEDIA_ORIGIN(transportRejected).warning(diagnostic::Cause::transportRejected);
                        diagnosticSink_.publish(origin);
                    }
                    SetEvent(acknowledged_.get());
                }
                if (openRejected) notifyStateChanged();
                return TRUE;
            }
            if(packet->op==wire::Op::error) {
                wire::Reader in(packet->payload);auto error=in.string();in.done();
                const auto origin=workerErrorOrigin();
                bool notify = false;
                {
                    std::lock_guard lock(mutex_);
                    if (!closing_.load()) {
                        state_.status=Status::error;
                        state_.origin=origin;
                        diagnosticSink_.publish(state_.origin);
                        state_.error=std::move(error);
                        notificationPending_=true;
                        notify = true;
                    }
                }
                if (notify) notifyStateChanged();
                return TRUE;
            }
            rejectProtocol();return FALSE;
        } catch(...) {
            ffi::classifyCurrentException("IsolatedVlcBackend::receive");
            debugCaughtBackendException("VLC proxy response: ");
            ffi::guardVoid("IsolatedVlcBackend::rejectProtocol", [this] { rejectProtocol(); });
            return FALSE;
        }
    }
    std::optional<std::uint64_t> submit(wire::Op operation,std::vector<std::uint8_t> payload={},bool optional=false) {
        std::lock_guard lock(mutex_);
        return submitLocked(operation, std::move(payload), optional);
    }
    bool promoteReleaseLocked() {
        if(!queue_.hasDeferredRelease()) return true;
        if(queue_.count()+outstanding_.count()>=outstandingBound || !queue_.promoteRelease()) return false;
        ++diagnostics_.submitted;
        SetEvent(wake_.get());
        return true;
    }
    std::optional<std::uint64_t> submitLocked(wire::Op operation,std::vector<std::uint8_t> payload,bool optional,
                                              std::optional<bool> scrubFinal=std::nullopt) {
        if(!opened_ || closing_.load() || !promoteReleaseLocked()) {++diagnostics_.rejected;return {};}
        if (scrubFinal)
            if (auto id=queue_.replacePreview(session_,payload,*scrubFinal)) return id;
        auto index=optionalIndex(operation);
        if(optional && (!index || optionalInFlight_[*index])) {++diagnostics_.rejected;return std::nullopt;}
        if(queue_.count()+outstanding_.count()>=outstandingBound) {
            ++diagnostics_.rejected;return std::nullopt;
        }
        auto request=scrubFinal ? queue_.enqueueScrub(session_,std::move(payload),*scrubFinal)
                               : queue_.enqueue(session_,operation,std::move(payload));
        if(!request) {++diagnostics_.rejected;return std::nullopt;}
        if(optional){optionalInFlight_[*index]=request;optionalResults_[*index].reset();}
        ++diagnostics_.submitted;
        SetEvent(wake_.get());return request;
    }
    bool enqueue(wire::Op operation,std::vector<std::uint8_t> payload={}) {
        return submit(operation,std::move(payload)).has_value();
    }
    static CommandAdmission admission(std::optional<std::uint64_t> request) {
        return request ? CommandAdmission{Admission::queued,0,*request} : CommandAdmission{};
    }
    std::optional<wire::AckRecord> optionalResultLocked(std::uint64_t request,wire::Op operation) {
        if(auto index=optionalIndex(operation);index && optionalResults_[*index] &&
            optionalResults_[*index]->request==request)return optionalResults_[*index];
        return outstanding_.find(request);
    }
    std::optional<wire::AckRecord> waitOptional(std::uint64_t request,wire::Op operation) {
        const auto deadline=GetTickCount64()+booleanAcknowledgementMs;
        for(;;) {
            {std::lock_guard lock(mutex_);if(auto result=optionalResultLocked(request,operation))return result;}
            if(closing_.load() || WaitForSingleObject(finished_.get(),0)==WAIT_OBJECT_0) break;
            auto now=GetTickCount64();if(now>=deadline)break;
            HANDLE waits[]{acknowledged_.get(),finished_.get()};
            MsgWaitForMultipleObjectsEx(2,waits,static_cast<DWORD>(std::min<ULONGLONG>(25,deadline-now)),QS_SENDMESSAGE,MWMO_INPUTAVAILABLE);
            // A native operation may synchronously communicate with its parent
            // HWND. Service sent messages, without running queued UI commands.
            MSG message{};PeekMessageW(&message,nullptr,0,0,PM_NOREMOVE);
        }
        std::lock_guard lock(mutex_);
        if(auto result=optionalResultLocked(request,operation))return result;
        ++diagnostics_.operationTimeouts;
        if(queue_.erase(request)) {
            // Definitely still queued: removing while holding the transport's
            // mutex prevents dispatch, so this specific request is cancelled.
            if(auto index=optionalIndex(operation))optionalInFlight_[*index].reset();
        } else {
            // In-flight or delivered timeout is explicitly outcomeUnknown.
            // Keep request/session ownership and prohibit automatic same-op
            // retries until actual acknowledgement or verified worker exit.
            auto& unknown=diagnostics_.outcomeUnknown;
            if(unknown.size()>=acknowledgementBound) {
                auto resolved=std::find_if(unknown.begin(),unknown.end(),[](auto const& value){return value.acknowledged || value.workerExited;});
                // The optional command slots still retain unresolved IDs.
                // This diagnostic history does not govern delivery or retries.
                unknown.erase(resolved!=unknown.end() ? resolved : unknown.begin());
            }
            unknown.push_back({request,static_cast<std::uint32_t>(operation),false,diagnostics_.exitConfirmed,0});
        }
        return std::nullopt;
    }
    bool booleanOperation(wire::Op operation,std::wstring_view path) {
        if(!validText(path))return false;
        wire::Writer out;out.string(path);auto request=submit(operation,out.take(),true);
        if(!request)return false;
        auto result=waitOptional(*request,operation);
        return result && result->op==operation && result->result==wire::ackBooleanTrue;
    }
    void failure(std::wstring error, diagnostic::Origin origin) noexcept {
        ffi::guardVoid("IsolatedVlcBackend::failure", [&] {
            {
                std::lock_guard lock(mutex_);
                state_.status=Status::error;
                state_.origin=origin;
                diagnosticSink_.publish(state_.origin);
                state_.error=std::move(error);
                notificationPending_=true;
            }
            notifyStateChanged();
        });
    }
    enum class Delivery { accepted, refused, unknown };
    Delivery send(wire::Packet const& packet, bool retry=false) {
        if(!worker_ || !windowOwned(worker_,pid_)) return Delivery::refused;
        auto bytes = [&] {
            if (packet.op != wire::Op::open || (!childSurface_ && !rendererRequested_))
                return wire::encode(packet);
            auto extended = packet;
            const auto options = wire::openOptionsPayload({
                reinterpret_cast<UINT_PTR>(childSurface_), reinterpret_cast<UINT_PTR>(childReady_),
                reinterpret_cast<UINT_PTR>(childExtent_), rendererRequested_});
            extended.payload.insert(extended.payload.end(), options.begin(), options.end());
            return wire::encode(extended);
        }();
        COPYDATASTRUCT data{wire::magic,static_cast<DWORD>(bytes.size()),bytes.data()};
        {
            std::lock_guard lock(mutex_);
            const bool equalizer = packet.op == wire::Op::setEqualizer;
            if (equalizer && (closing_.load() || !equalizerRequest_ ||
                equalizerRequest_->id != packet.request || GetTickCount64() >= equalizerRequest_->deadline)) return Delivery::refused;
            if (retry) {
                if (outstanding_.find(packet.request)) { ++diagnostics_.dispatched; return Delivery::accepted; }
                if (!outstanding_.pending(packet.request,packet.op)) return Delivery::refused;
            } else if (!outstanding_.noteSent(packet.request,packet.op)) return Delivery::refused;
            if (equalizer) equalizerRequest_->dispatchStarted = true;
        }
        DWORD_PTR accepted=0;
        auto sent=SendMessageTimeoutW(worker_,WM_COPYDATA,reinterpret_cast<WPARAM>(endpoint_.load()),
            reinterpret_cast<LPARAM>(&data),SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,sendBudgetMs,&accepted);
        if(!sent || !accepted) {
            std::lock_guard lock(mutex_);
            if(outstanding_.find(packet.request)) {++diagnostics_.dispatched;return Delivery::accepted;}
            // A timeout does not cancel native execution. Preserve the pending
            // request until an actual late reply or verified process exit.
            // Only an explicit receiver rejection proves it was not admitted.
            if(sent && !accepted)outstanding_.abandon(packet.request);
            return sent ? Delivery::refused : Delivery::unknown;
        }
        std::lock_guard lock(mutex_);++diagnostics_.dispatched;
        if(outstanding_.pending(packet.request,packet.op))dispatched_.insert(packet.request);
        return Delivery::accepted;
    }
    void pump() {
        MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) {
            if(message.message!=WM_QUIT) {TranslateMessage(&message);DispatchMessageW(&message);}
        }
    }
    void notifyController() {
        // The private IPC thread publishes cache changes through the existing
        // controller copyData->posted poll route. No proxy mutex is held while
        // waiting on the UI thread. Stable paused snapshots/track lists do not
        // wake a dormant UI; failed delivery remains coalesced for a later try.
        const auto now=GetTickCount64();
        {std::lock_guard lock(mutex_);
            expireNavigationLocked(now);
            if(!notificationPending_ || shutdownRequested_.load() || now<nextNotificationAt_)return;
        }
        if(!windowOwned(controller_,GetCurrentProcessId()))return;
        nextNotificationAt_=now+250;
        auto bytes=wire::encode({session_,0,wire::Op::poll,{}});
        COPYDATASTRUCT data{wire::magic,static_cast<DWORD>(bytes.size()),bytes.data()};
        {std::lock_guard lock(mutex_);++diagnostics_.notificationAttempts;}
        DWORD_PTR accepted{};
        const auto delivered=SendMessageTimeoutW(controller_,WM_COPYDATA,reinterpret_cast<WPARAM>(endpoint_.load()),
            reinterpret_cast<LPARAM>(&data),SMTO_ABORTIFHUNG,50,&accepted);
        if(delivered && accepted) {
            std::lock_guard lock(mutex_);++diagnostics_.notificationsDelivered;
        }
        notifyStateChanged();
    }
    void publishTerminalError() {
        // A UI can be dormant or temporarily inside a native modal loop. Keep
        // the endpoint reachable until its real cache poll observes the final
        // error, or explicit shutdown/window destruction makes display moot.
        // Delivery acknowledgement alone is insufficient: root tick may have
        // deliberately returned before polling during that modal interaction.
        while(!shutdownRequested_.load() && windowOwned(controller_,GetCurrentProcessId())) {
            {std::lock_guard lock(mutex_);if(!notificationPending_)break;}
            notifyController();pump();
            HANDLE wakeHandle = wake_.get();
            MsgWaitForMultipleObjectsEx(1,&wakeHandle,50,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        }
    }
    bool launch() {
        if(closing_.load()) return false;
        std::wstring line=quote(executable_.wstring())+L" --vlc-worker --parent-pid "+std::to_wstring(GetCurrentProcessId())+
            L" --ipc-window "+std::to_wstring(reinterpret_cast<UINT_PTR>(endpoint_.load()))+
            L" --session-a "+std::to_wstring(session_.a)+L" --session-b "+std::to_wstring(session_.b)+
            L" --runtime "+quote(runtime_.wstring());
        STARTUPINFOW startup{};
        startup.cb=sizeof(startup);
        startup.dwFlags=STARTF_USESHOWWINDOW|STARTF_FORCEOFFFEEDBACK;
        startup.wShowWindow=SW_HIDE;
        PROCESS_INFORMATION child{};
        win32::UniqueEnvironmentBlock inherited(GetEnvironmentStringsW());
        if (!inherited) {
            const auto code = GetLastError();
            failure(L"Cannot prepare the isolated VLC environment.",
                    MEDIA_ORIGIN(workerTransport).with(diagnostic::Code::win32, code));
            return false;
        }
        auto environment = backend_runtime::vlcChildEnvironment(inherited.get());
        inherited.reset();

        // Launch the untrusted VLC worker under a restricted token with all
        // privileges stripped (BUG-002), while retaining user read access to
        // local media files and Medium IL for WM_COPYDATA.
        const DWORD creationFlags = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT;
        BOOL started = FALSE;
        if (auto restrictedToken = createRestrictedWorkerToken()) {
            started = CreateProcessAsUserW(
                restrictedToken.get(), executable_.c_str(), line.data(), nullptr, nullptr, FALSE,
                creationFlags, environment.data(), executable_.parent_path().c_str(), &startup, &child);
            if (!started) {
                const DWORD restrictedErr = GetLastError();
                if (restrictedErr == ERROR_PRIVILEGE_NOT_HELD || restrictedErr == ERROR_ACCESS_DENIED) {
                    started = CreateProcessW(
                        executable_.c_str(), line.data(), nullptr, nullptr, FALSE,
                        creationFlags, environment.data(), executable_.parent_path().c_str(), &startup, &child);
                }
            }
        } else {
            started = CreateProcessW(
                executable_.c_str(), line.data(), nullptr, nullptr, FALSE,
                creationFlags, environment.data(), executable_.parent_path().c_str(), &startup, &child);
        }
        if(!started) {
            const auto code=GetLastError();
            failure(L"Cannot launch the isolated VLC worker ("+std::to_wstring(code)+L").",MEDIA_ORIGIN(workerLaunch).with(diagnostic::Code::win32,code));return false;
        }
        process_.reset(child.hProcess);
        win32::UniqueHandle childThread(child.hThread);
        pid_=child.dwProcessId;
        job_.reset(CreateJobObjectW(nullptr,nullptr));
        jobAssigned_=job_ && configureWorkerJobSandbox(job_.get()) && AssignProcessToJobObject(job_.get(),process_.get());
        {std::lock_guard lock(mutex_);diagnostics_.processId=pid_;}
        if(!jobAssigned_) {
            const auto code=GetLastError();terminationSent_=TerminateProcess(process_.get(),ERROR_PROCESS_ABORTED)!=FALSE;
            failure(L"Cannot establish exclusive VLC worker job ownership ("+std::to_wstring(code)+L").",MEDIA_ORIGIN(workerTransport).with(diagnostic::Code::win32,code));
            closing_.store(true);closeAt_=GetTickCount64();return true;
        }
        if (surface_ && (!DuplicateHandle(GetCurrentProcess(),surface_.get(),process_.get(),&childSurface_,0,FALSE,DUPLICATE_SAME_ACCESS) ||
                         !DuplicateHandle(GetCurrentProcess(),surfaceReady_.get(),process_.get(),&childReady_,EVENT_MODIFY_STATE,FALSE,0) ||
                         !DuplicateHandle(GetCurrentProcess(),surfaceExtent_.get(),process_.get(),&childExtent_,FILE_MAP_WRITE,FALSE,0))) {
            terminationSent_=TerminateProcess(process_.get(),ERROR_PROCESS_ABORTED)!=FALSE;
            failure(L"Cannot transfer the private video composition surface to the VLC worker.",MEDIA_ORIGIN(workerLaunch));
            closing_.store(true);closeAt_=GetTickCount64();return true;
        }
        auto resumed=ResumeThread(childThread.get());
        childThread.reset();
        if(resumed==DWORD(-1)) {
            failure(L"Cannot resume the owned VLC worker.",MEDIA_ORIGIN(workerLaunch));
            closing_.store(true);
            closeAt_=GetTickCount64();
            terminateOwnedWorker(closeAt_);
        }
        launched_=GetTickCount64();return true;
    }
    bool recordWorkerExit() {
        DWORD exitCode{};
        const bool hasExitCode=GetExitCodeProcess(process_.get(),&exitCode)!=FALSE;
        bool error = false;
        {
            std::lock_guard lock(mutex_);
            diagnostics_.exitConfirmed=true;
            diagnostics_.processExitCode=exitCode;
            diagnostics_.connected=false;
            rendererFlags_ = 0;
            optionalInFlight_={};
            for(auto& unknown:diagnostics_.outcomeUnknown) unknown.workerExited=true;
            if(!closing_.load()) {
                state_.status=Status::error;
                const auto origin=MEDIA_ORIGIN(workerExit);
                state_.origin=hasExitCode ? origin.with(diagnostic::Code::processExit,exitCode) : origin;
                diagnosticSink_.publish(state_.origin);
                state_.error=L"The isolated VLC worker exited ("+std::to_wstring(exitCode)+L").";
            } else if(state_.status!=Status::error) {
                state_.status=Status::stopped;
                state_.position=0;
                state_.error.clear();
            }
            error=state_.status==Status::error;
            if(error) notificationPending_=true;
        }
        notifyStateChanged();
        return error;
    }
    void terminateOwnedWorker(ULONGLONG now) {
        if(terminationSent_ || now<nextTerminationRetry_) return;
        // Only this exclusively assigned owned job may be terminated.
        terminationSent_=jobAssigned_ ? TerminateJobObject(job_.get(),ERROR_PROCESS_ABORTED)!=FALSE
                                      : TerminateProcess(process_.get(),ERROR_PROCESS_ABORTED)!=FALSE;
        if(terminationSent_) {
            std::lock_guard lock(mutex_);
            diagnostics_.forcedTermination=true;
        } else {
            if(!nextTerminationRetry_) failure(L"The owned VLC worker could not finish cleanup; ownership is retained.",MEDIA_ORIGIN(retirement));
            nextTerminationRetry_=now+1000;
        }
    }
    void retainFaultedWorker(std::stop_token finalDestruction) {
        // Stay reachable for normal retirement and keep the kernel job/handle
        // until exit is observed. In final destruction the closed job is the
        // last resort. Never spin on an invalid or unsignalled process handle.
        while(process_ && !finalDestruction.stop_requested()) {
            if(WaitForSingleObject(process_.get(),0)==WAIT_OBJECT_0) {
                if(recordWorkerExit()) publishTerminalError();
                return;
            }
            terminateOwnedWorker(GetTickCount64());
            pump();
            HANDLE wakeHandle = wake_.get();
            if(MsgWaitForMultipleObjectsEx(1,&wakeHandle,50,QS_ALLINPUT,MWMO_INPUTAVAILABLE)==WAIT_FAILED)
                win32::waitBackoff(4, 5, 50);
        }
    }
    void run(std::stop_token finalDestruction) noexcept {
        const auto finish=[&] {
            if(auto window=endpoint_.exchange(nullptr))DestroyWindow(window);
            process_.reset();
            job_.reset();
            {std::lock_guard lock(mutex_);diagnostics_.connected=false;outstanding_.cancel(false);queue_.clear();dispatched_.clear();
                expireEqualizerLocked(UINT64_MAX); equalizerSupported_ = false;
                rendererFlags_ = 0;
                expireNavigationLocked(UINT64_MAX); navigationSupported_ = false;
                navigationVersion_ = 0; interactiveMenu_ = -1;
                // No process was launched, or run() observed its actual exit.
                if(!diagnostics_.processId)diagnostics_.exitConfirmed=true;}
            SetEvent(finished_.get());
            notifyStateChanged();
        };
        try {
            WNDCLASSW type{};type.lpfnWndProc=windowProc;type.hInstance=GetModuleHandleW(nullptr);
            type.lpszClassName=L"MediaPlayer.IsolatedVlc.Ipc.v1";
            if(!RegisterClassW(&type) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) {failure(L"Cannot register the VLC IPC window.",MEDIA_ORIGIN(initialization).with(diagnostic::Code::win32,GetLastError()));finish();return;}
            endpoint_.store(CreateWindowExW(0,type.lpszClassName,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,type.hInstance,this));
            if(!endpoint_.load()) {failure(L"Cannot create the VLC IPC window.",MEDIA_ORIGIN(initialization).with(diagnostic::Code::win32,GetLastError()));finish();return;}
            if(!launch()) {
                if(closing_.load()) {std::lock_guard lock(mutex_);state_.status=Status::stopped;diagnostics_.exitConfirmed=true;}
                finish();return;
            }
            std::optional<wire::Packet> retry;
            while(!finalDestruction.stop_requested()) {
                pump();
                DWORD waited=WaitForSingleObject(process_.get(),0);
                if(waited==WAIT_OBJECT_0) {
                    if(recordWorkerExit()) publishTerminalError();
                    break;
                }
                if(waited==WAIT_FAILED) {
                    failure(L"The owned VLC worker process wait failed.",MEDIA_ORIGIN(workerTransport));
                    closing_.store(true);
                    retainFaultedWorker(finalDestruction);
                    break;
                }
                auto now=GetTickCount64();
                if(!closing_.load() && !worker_ && now-launched_>=startupBudgetMs) {
                    failure(L"The isolated VLC worker did not connect within the startup budget.",MEDIA_ORIGIN(workerTimeout));closing_.store(true);
                }
                if(closing_.load()) {
                    {std::lock_guard lock(mutex_);diagnostics_.closing=true;expireEqualizerLocked(UINT64_MAX);}
                    if(!closeAt_)closeAt_=now;
                    if(worker_ && !closeSent_) {
                        closeSent_=true;
                        std::optional<wire::Packet> closePacket;
                        {std::lock_guard lock(mutex_);queue_.clear();
                            if(queue_.enqueue(session_,wire::Op::close))closePacket=queue_.pop();}
                        if(closePacket)send(*closePacket);
                    }
                    if(now-closeAt_>=gracefulCloseMs) terminateOwnedWorker(now);
                } else if(worker_) {
                    // Bounded batch keeps the message pump and close/probe path responsive.
                    for(unsigned i=0;i<8 && !closing_.load();++i) {
                        wire::Packet packet;
                        const bool retrying=retry.has_value();
                        {
                            std::lock_guard lock(mutex_);
                            if (equalizerRequest_) expireEqualizerLocked(GetTickCount64());
                            promoteReleaseLocked();
                            auto next = retrying ? std::exchange(retry,std::nullopt) : queue_.pop();
                            if (!next) break;
                            packet = std::move(*next);
                        }
                        const auto delivery=send(packet,retrying);
                        if(delivery==Delivery::unknown) {
                            // WM_COPYDATA timeout is ambiguous. Keep the same ID at
                            // the head until ACK/admission, retirement, or close.
                            // The worker recognizes a retry without running it twice.
                            retry.emplace(std::move(packet));
                            break;
                        }
                        if(delivery!=Delivery::accepted) {
                            if (packet.op == wire::Op::setEqualizer) {
                                std::lock_guard lock(mutex_);
                                // An ambiguous send keeps its ACK slot until the deadline.
                                // An explicit refusal or failure before send cannot apply.
                                if (!outstanding_.pending(packet.request, packet.op))
                                    finishEqualizerLocked(packet.request, SubmissionResult::rejected);
                                break;
                            }
                            if (packet.op==wire::Op::getNavigation || packet.op==wire::Op::chooseNavigation) {
                                std::lock_guard lock(mutex_);
                                // An optional menu probe cannot interrupt normal decoding.
                                const bool mayHaveDispatched=outstanding_.pending(packet.request,packet.op);
                                retireNavigationLocked(packet.request);
                                if (packet.op==wire::Op::getNavigation) navigationRequests_.finishRead(packet.request);
                                else navigationRequests_.finishSelection(packet.request, mayHaveDispatched ?
                                    NavigationSubmission::unknown : NavigationSubmission::rejected);
                                break;
                            }
                            if (const auto index=optionalIndex(packet.op)) {
                                std::lock_guard lock(mutex_);
                                optionalResults_[*index]=wire::AckRecord{packet.request, packet.op,
                                    packet.op==wire::Op::timing ? static_cast<std::int32_t>(timing::Outcome::failed) : wire::ackBooleanFalse};
                                optionalInFlight_[*index].reset();
                                SetEvent(acknowledged_.get());
                                break;
                            }
                            if (packet.op==wire::Op::open) failure(L"The VLC worker rejected the open request.",MEDIA_ORIGIN(sourceRejected));
                            {std::lock_guard lock(mutex_);++diagnostics_.rejected;}
                            break;
                        }
                        pump();
                    }
                }
                notifyController();
                HANDLE waits[]{wake_.get(),process_.get()};
                MsgWaitForMultipleObjectsEx(2,waits,50,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
            }
        } catch(...) {
            ffi::classifyCurrentException("IsolatedVlcBackend::run");
            debugCaughtBackendException("VLC transport: ");
            failure(L"An isolated VLC transport error occurred.",MEDIA_ORIGIN(workerTransport));
            closing_.store(true);
            {std::lock_guard lock(mutex_);diagnostics_.closing=true;expireEqualizerLocked(UINT64_MAX);}
            retainFaultedWorker(finalDestruction);
        }
        finish();
    }
public:
    IsolatedVlcBackend(std::filesystem::path runtime,std::filesystem::path executable)
        :runtime_(std::move(runtime)),executable_(std::move(executable)),
         wake_(CreateEventW(nullptr,FALSE,FALSE,nullptr)),
         finished_(CreateEventW(nullptr,TRUE,TRUE,nullptr)),
         acknowledged_(CreateEventW(nullptr,FALSE,FALSE,nullptr)) {
        if(!wake_ || !finished_ || !acknowledged_) {
            throw std::runtime_error("Cannot create VLC transport events.");
        }
    }
    ~IsolatedVlcBackend() override {
        shutdown();
        if(thread_.joinable()) {
            thread_.request_stop();
            SetEvent(wake_.get());
            thread_.join();
        }
    }
    const wchar_t* id()const override{return L"vlc";}
    const wchar_t* name()const override{return L"VLC · isolated native worker";}
    Capabilities capabilities()const override{return {true,true,true,true,true,false};}
    bool prepareRtx(bool enable) override {
        std::lock_guard lock(mutex_);
        if (opened_ || closing_.load()) return false;
        rendererRequested_ = enable;
        return true;
    }
    std::uint32_t rtxStatus() const override {
        std::lock_guard lock(mutex_);
        if (!opened_ || closing_.load() || !diagnostics_.connected ||
            (state_.status != Status::playing && state_.status != Status::paused)) return 0;
        return rendererFlags_;
    }
    bool open(const std::wstring& path,HWND video,HWND controller,std::wstring& error) override {
        error.clear();
        openingOrigin_={};
        std::lock_guard lock(mutex_);
        if(opened_ || closing_.load()){error=L"This VLC worker session cannot be reopened.";return false;}
        if (!backend_runtime::localPath(runtime_) || !backend_runtime::localPath(executable_)) {
            openingOrigin_=MEDIA_ORIGIN(workerTransport);
            error=L"The VLC worker and runtime require absolute local paths.";
            return false;
        }
        if(!validText(path) || !windowOwned(video,GetCurrentProcessId()) || !windowOwned(controller,GetCurrentProcessId())) {
            error=L"A source and parent-owned video/controller windows are required.";return false;
        }
        std::error_code ec;
        if(!std::filesystem::is_regular_file(executable_,ec) || ec) {openingOrigin_=MEDIA_ORIGIN(runtimeMissing);
            if (ec && ec.category()==std::system_category()) openingOrigin_=openingOrigin_.with(diagnostic::Code::win32,ec.value());
            error=L"The app-local VLC worker executable is missing.";return false;}
        auto ownerAcl = win32::OwnerSidSecurityAttributes::forKernelObject(false);
        if (!ownerAcl) {error=L"Cannot create a private VLC resize security descriptor.";return false;}
        for (unsigned attempt=0; attempt<3; ++attempt) {
            GUID nonce{};
            if (FAILED(CoCreateGuid(&nonce))) break;
            static_assert(sizeof(nonce)==sizeof(session_));
            std::memcpy(&session_,&nonce,sizeof(session_));
            resizeEvent_.reset(CreateEventW(ownerAcl->get(),FALSE,FALSE,wire::resizeEventName(session_).c_str()));
            if (!resizeEvent_ || GetLastError()!=ERROR_ALREADY_EXISTS) break;
            resizeEvent_.reset();
        }
        if (!resizeEvent_) {error=L"Cannot create a private VLC resize signal.";return false;}
        const HANDLE surface=GetPropW(video,vlc_composition::surfaceProperty);
        const HANDLE ready=GetPropW(video,vlc_composition::readyProperty);
        const HANDLE extent=GetPropW(video,vlc_composition::extentProperty);
        if ((surface || ready || extent) && (!surface || !ready || !extent ||
                !DuplicateHandle(GetCurrentProcess(),surface,GetCurrentProcess(),surface_.put(),0,FALSE,DUPLICATE_SAME_ACCESS) ||
                !DuplicateHandle(GetCurrentProcess(),ready,GetCurrentProcess(),surfaceReady_.put(),EVENT_MODIFY_STATE | SYNCHRONIZE,FALSE,0) ||
                !DuplicateHandle(GetCurrentProcess(),extent,GetCurrentProcess(),surfaceExtent_.put(),FILE_MAP_WRITE,FALSE,0))) {
            surface_.reset();
            surfaceReady_.reset();
            surfaceExtent_.reset();
            resizeEvent_.reset();
            error=L"Cannot retain the requested private VLC video composition target.";return false;
        }
        try {
            diagnostics_.exitConfirmed=false;
            diagnostics_.sessionA=session_.a;diagnostics_.sessionB=session_.b;
            video_=video;controller_=controller;
            state_.status=Status::opening;state_.path=path;
            state_.title=std::filesystem::path(path).filename().wstring();
            if(state_.title.empty()) state_.title=path;
            state_.error.clear();
            opened_=true;
            // Match the ordinary controller: seed the unchanged adapter's
            // desired controls before Open starts its asynchronous decoder.
            wire::Writer volume;volume.i32(desiredVolume_);
            wire::Writer mute;mute.boolean(desiredMute_);
            wire::Writer rate;rate.f64(desiredRate_);
            wire::Writer init;init.u64(reinterpret_cast<UINT_PTR>(video_)).u32(GetCurrentProcessId()).string(path);
            // Child handles are duplicated later, but reserve their exact wire
            // footprint here so an oversized source fails before worker launch.
            const auto extensionBytes = wire::openOptionsSize(static_cast<bool>(surface_), rendererRequested_);
            if (init.bytes().size() > wire::maxPayloadBytes - extensionBytes)
                throw std::runtime_error("VLC open parameters exceed the worker payload bound.");
            if(!submitLocked(wire::Op::volume,volume.take(),false) ||
               !submitLocked(wire::Op::mute,mute.take(),false) ||
               !submitLocked(wire::Op::rate,rate.take(),false) ||
               !submitLocked(wire::Op::open,init.take(),false))
                throw std::runtime_error("Cannot admit initial VLC worker commands.");
            ResetEvent(finished_.get());
            thread_=std::jthread([this](std::stop_token stop){run(stop);});
            return true;
        } catch(...) {
            ffi::classifyCurrentException("IsolatedVlcBackend::open");
            debugCaughtBackendException("VLC session initialization: ");
            opened_=false;
            video_=controller_=nullptr;
            queue_.clear();
            surface_.reset();
            surfaceReady_.reset();
            surfaceExtent_.reset();
            resizeEvent_.reset();
            diagnostics_.exitConfirmed=true;
            SetEvent(finished_.get());
            state_.status=Status::error;
            openingOrigin_=MEDIA_ORIGIN(initialization);
            state_.error=error=L"Cannot initialize the isolated VLC session.";
            return false;
        }
    }
    Snapshot poll()override {std::lock_guard lock(mutex_);auto result=state_;notificationPending_=false;SetEvent(wake_.get());
        if(closing_.load() && !diagnostics_.exitConfirmed){result.status=Status::opening;result.error=L"The owned VLC worker is finishing cleanup.";}return result;}
    bool copyData(HWND sender,COPYDATASTRUCT const& data)override {
        if(sender!=endpoint_.load() || !windowOwned(sender,GetCurrentProcessId()) ||
            data.dwData!=wire::magic || !data.lpData || data.cbData!=wire::headerBytes)return false;
        auto packet=wire::decode({static_cast<std::uint8_t const*>(data.lpData),data.cbData});
        std::lock_guard lock(mutex_);
        if(!packet || packet->session!=session_ || packet->request!=0 ||
            packet->op!=wire::Op::poll || !packet->payload.empty())return false;
        ++diagnostics_.uiWakeups;return true;
    }
    CommandAdmission submitTransport(bool paused) override {
        std::lock_guard lock(mutex_);
        if (!opened_ || closing_.load()) return {};
        const auto id = submitLocked(paused ? wire::Op::pause : wire::Op::play, {}, false);
        if (!id && (queue_.hasDeferredRelease() || queue_.count() >= wire::RequestQueue::capacity ||
                    queue_.count() + outstanding_.count() >= outstandingBound)) return {Admission::busy};
        return admission(id);
    }
    bool submitPaused(bool paused) override { return submitTransport(paused); }
    void play() override { submitPaused(false); }
    void pause() override { submitPaused(true); }
    CommandAdmission submitStop() override { return admission(submit(wire::Op::stop)); }
    void stop() override { submitStop(); }
    CommandAdmission submitSeek(double value) override {
        if(!std::isfinite(value)) return {};
        wire::Writer out; out.f64(std::max(0.0,value));
        return admission(submit(wire::Op::seek,out.take()));
    }
    void seek(double value) override { submitSeek(value); }
    CommandAdmission submitScrub(double seconds,bool final) override {
        if(!std::isfinite(seconds)) return {};
        wire::Writer out; out.f64(std::max(0.,seconds));
        std::lock_guard lock(mutex_);
        if(!opened_ || closing_.load()) return {};
        auto payload=out.take();
        if(final && queue_.hasDeferredRelease() && !promoteReleaseLocked()) {
            ++diagnostics_.rejected;
            return {Admission::busy};
        }
        if(final && (queue_.count()>=wire::RequestQueue::capacity+1 ||
                    queue_.count()+outstanding_.count()>=outstandingBound)) {
            const auto sealed=queue_.replacePreview(session_,payload,true);
            if(!sealed && !queue_.deferRelease(session_,std::move(payload)))
                return {Admission::busy};
            SetEvent(wake_.get());
            return sealed ? admission(sealed) : CommandAdmission{Admission::deferred};
        }
        const auto id=submitLocked(wire::Op::seek,std::move(payload),false,final);
        if(!id && (queue_.hasDeferredRelease() || queue_.count()>=wire::RequestQueue::capacity+unsigned(final) ||
                   queue_.count()+outstanding_.count()>=outstandingBound)) return {Admission::busy};
        return admission(id);
    }
    bool scrub(double seconds,bool final) override { return submitScrub(seconds,final); }
    CommandAdmission submitVolume(int value) override {
        std::lock_guard lock(mutex_);
        value=audio_reference::percent(value);
        if(!opened_) {state_.volume=desiredVolume_=value;return {Admission::applied};}
        wire::Writer out;out.i32(value);
        const auto result=admission(submitLocked(wire::Op::volume,out.take(),false));
        if(result) desiredVolume_=value;
        return result;
    }
    void volume(int value) override { submitVolume(value); }
    CommandAdmission submitMute(bool value) override {
        std::lock_guard lock(mutex_);
        if(!opened_) {state_.muted=desiredMute_=value;return {Admission::applied};}
        wire::Writer out;out.boolean(value);
        const auto result=admission(submitLocked(wire::Op::mute,out.take(),false));
        if(result) desiredMute_=value;
        return result;
    }
    void mute(bool value) override { submitMute(value); }
    CommandAdmission submitRate(double value) override {
        if(!validPlaybackRate(value)) return {};
        std::lock_guard lock(mutex_);
        if(!opened_) {state_.rate=desiredRate_=value;return {Admission::applied};}
        wire::Writer out;out.f64(value);
        const auto result=admission(submitLocked(wire::Op::rate,out.take(),false));
        if(result) desiredRate_=value;
        return result;
    }
    void rate(double value) override { submitRate(value); }
    std::vector<Track> audioTracks()override{std::lock_guard lock(mutex_);return audio_;}
    std::vector<Track> subtitleTracks()override{std::lock_guard lock(mutex_);return subtitles_;}
    CommandAdmission submitAudioTrack(int id) override {
        wire::Writer out;out.i32(id);return admission(submit(wire::Op::audioTrack,out.take()));
    }
    CommandAdmission submitSubtitleTrack(int id) override {
        wire::Writer out;out.i32(id);return admission(submit(wire::Op::subtitleTrack,out.take()));
    }
    void audioTrack(int id) override { submitAudioTrack(id); }
    void subtitleTrack(int id) override { submitSubtitleTrack(id); }
    void resize(int width, int height) override {
        std::lock_guard lock(mutex_);
        if(closing_.load()) return;
        // A renderer may decline the offer and create an ordinary child instead.
        if (surfaceReady_ && WaitForSingleObject(surfaceReady_.get(),0)==WAIT_OBJECT_0) return;
        acceptedSize_.notify(video_,resizeEvent_.get(),width,height);
        if(resizeTrace_ && video_)
            resizeTrace_->record(video_,diagnostics_.exitConfirmed ? 0 : diagnostics_.processId,width,height);
    }
    bool addSubtitle(const std::wstring& path)override{return booleanOperation(wire::Op::addSubtitle,path);}
    bool snapshot(const std::wstring& path)override{return booleanOperation(wire::Op::snapshot,path);}
    CommandAdmission submitNextFrame() override { return admission(submit(wire::Op::nextFrame)); }
    CommandAdmission submitChapter(int direction) override {
        wire::Writer out;out.i32(direction);return admission(submit(wire::Op::chapter,out.take()));
    }
    void nextFrame() override { submitNextFrame(); }
    void chapter(int direction) override { submitChapter(direction); }
    bool equalizerSupported() const override {
        std::lock_guard lock(mutex_);
        return equalizerSupported_ && diagnostics_.connected && !closing_.load();
    }
    std::shared_future<SubmissionResult> applyEqualizer(EqualizerSettings const& settings) override {
        if (!settings.valid()) return {};
        std::lock_guard lock(mutex_);
        if (!equalizerSupported_ || !diagnostics_.connected || closing_.load() || equalizerRequest_) return {};

        // Create the result channel before admitting the command. The IPC
        // thread cannot pop it until the matching promise is installed.
        EqualizerRequest pending;
        auto future = pending.completion.get_future().share();
        auto request = submitLocked(wire::Op::setEqualizer, wire::equalizerPayload(settings), false);
        if (!request) return {};
        pending.id = *request;
        pending.deadline = GetTickCount64() + 2000;
        equalizerRequest_.emplace(std::move(pending));
        return future;
    }
    std::shared_future<NavigationChoices> requestNavigation() override {
        std::lock_guard lock(mutex_);
        if (!navigationSupported_ || closing_) return {};
        const auto now=GetTickCount64();
        expireNavigationLocked(now);
        if (auto pending=navigationRequests_.pendingRead(); pending.valid()) return pending;
        wire::Writer options;
        if (navigationVersion_>=1) options.boolean(true);
        if (navigationVersion_>=2) options.boolean(true);
        auto request = submitLocked(wire::Op::getNavigation, options.take(), false);
        if (!request) return {};
        return navigationRequests_.beginRead(*request,now);
    }
    bool selectNavigation(NavigationKind kind, int id, int title) override {
        return submitNavigation(kind,id,title).valid();
    }
    std::shared_future<NavigationSubmission> submitNavigation(NavigationKind kind, int id, int title) override {
        std::lock_guard lock(mutex_);
        if (!navigationSupported_ || closing_.load()) return {};
        if (kind==NavigationKind::discMenu) {
            const bool bluray = state_.path.starts_with(L"bluray:///");
            if (navigationVersion_ < (bluray ? 3u : 1u) ||
                !navigation::discActionAllowed(id, title, interactiveMenu_, bluray)) return {};
        }
        wire::Writer out;
        out.u32(static_cast<unsigned>(kind)).i32(id).i32(title);
        auto request=submitLocked(wire::Op::chooseNavigation,out.take(),false);
        return request ? navigationRequests_.beginSelection(*request,GetTickCount64()) : std::shared_future<NavigationSubmission>{};
    }
    void audioDelay(long long value)override{setTimingDelay(timing::Target::audio,value);}
    void subtitleDelay(long long value)override{setTimingDelay(timing::Target::subtitles,value);}
    timing::Outcome setTimingDelay(timing::Target target,std::int64_t value)override {
        if(!timing::validTarget(target))return timing::Outcome::unknownCommand;
        if(!timing::validMicroseconds(value))return timing::Outcome::invalidArgument;
        {std::lock_guard lock(mutex_);if(closing_.load() || (state_.status!=Status::playing && state_.status!=Status::paused))return timing::Outcome::unavailable;}
        wire::Writer out;out.u32(static_cast<std::uint32_t>(target)).i64(value);
        auto request=submit(wire::Op::timing,out.take(),true);if(!request)return timing::Outcome::busy;
        if(auto result=waitOptional(*request,wire::Op::timing)) {
            if(result->result>static_cast<std::int32_t>(timing::Outcome::ready) && result->result<=static_cast<std::int32_t>(timing::Outcome::unknownCommand))
                return static_cast<timing::Outcome>(result->result);
            return timing::Outcome::failed;
        }
        std::lock_guard lock(mutex_);
        // submitted requires actual receiver acceptance; queue admission alone
        // never creates a timing success or submission report.
        if(dispatched_.contains(*request))return timing::Outcome::submitted;
        return optionalInFlight_[2]?timing::Outcome::failed:timing::Outcome::busy;
    }
    void settings(HWND owner)override {
        MessageBoxW(owner,L"Isolated app-local LibVLC playback\n\nAutomatic hardware decoding and Direct3D 11 output use the unchanged VLC adapter.\nInstalled VLC preferences are ignored.\n\nAudio, subtitles, speed, snapshots and timing controls are available in the player's menus.\nHDR presentation depends on the source, Windows mode and display. Dolby Vision output has not been established.",L"VLC playback",MB_OK|MB_ICONINFORMATION);
    }
    WorkerRetirement requestRetirement() noexcept {
        std::lock_guard lock(mutex_);
        if (!opened_) return WorkerRetirement::useShutdown;
        const auto now=GetTickCount64();
        if (!shutdownRequested_.exchange(true)) {
            retireStarted_=now;
            closing_.store(true);
            rendererFlags_ = 0;
            diagnostics_.closing=true;
            SetEvent(wake_.get());
        }
        if (WaitForSingleObject(finished_.get(),0)==WAIT_OBJECT_0) return WorkerRetirement::useShutdown;
        return now-retireStarted_>=shutdownBudgetMs ? WorkerRetirement::overdue : WorkerRetirement::pending;
    }
    void shutdown()override {
        requestRetirement();
        ULONGLONG deadline{};
        {
            std::lock_guard lock(mutex_);
            if(!opened_) return;
            deadline=retireStarted_+shutdownBudgetMs;
        }
        HANDLE finishedHandle = finished_.get();
        for(;;) {
            auto observed=WaitForSingleObject(finishedHandle,0);if(observed==WAIT_OBJECT_0)break;
            auto now=GetTickCount64();if(now>=deadline)break;
            // Service only sent messages required by cross-process native HWND
            // teardown. Do not execute queued input/commands during Close.
            auto remaining=static_cast<DWORD>(std::min<ULONGLONG>(25,deadline-now));
            MsgWaitForMultipleObjectsEx(1,&finishedHandle,remaining,QS_SENDMESSAGE,MWMO_INPUTAVAILABLE);
            MSG message{};PeekMessageW(&message,nullptr,0,0,PM_NOREMOVE);
        }
        if(WaitForSingleObject(finishedHandle,0)==WAIT_OBJECT_0) {
            std::lock_guard lock(mutex_);
            if(diagnostics_.exitConfirmed){state_.status=Status::stopped;state_.position=0;state_.error.clear();}
        }
    }
    DWORD ownedProcessId()const override{std::lock_guard lock(mutex_);return diagnostics_.exitConfirmed?0:diagnostics_.processId;}
    IsolatedVlcDiagnostics diagnostics()const{std::lock_guard lock(mutex_);auto result=diagnostics_;result.queued=queue_.count();result.outstanding=outstanding_.count();return result;}
};
}
std::unique_ptr<Backend> makeIsolatedVlc(const std::filesystem::path& runtime,const std::filesystem::path& workerExecutable) {
    return std::make_unique<IsolatedVlcBackend>(runtime,workerExecutable);
}
WorkerRetirement retireIsolatedVlc(Backend& backend) noexcept {
    auto* worker=dynamic_cast<IsolatedVlcBackend*>(&backend);
    return worker ? worker->requestRetirement() : WorkerRetirement::useShutdown;
}
bool isolatedVlcDiagnostics(const Backend& backend,IsolatedVlcDiagnostics& result) {
    auto isolated=dynamic_cast<const IsolatedVlcBackend*>(&backend);if(!isolated)return false;result=isolated->diagnostics();return true;
}
}

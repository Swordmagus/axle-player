#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "mpc_backend.h"
#include "audio_reference.h"
#include "ffi_guard.h"
#include "mpc_backend_composition.h"
#include "mpc_picture_clock.h"
#include "mpc_video_tracks.h"
#include "mpc_viewport_schedule.h"
#include "win32_handle.h"
#include <dwmapi.h>
#include <objbase.h>
#include "owned_process_cleanup.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

namespace media {
namespace {
static_assert(WAIT_OBJECT_0==0 && WAIT_TIMEOUT==258 && WAIT_FAILED==0xffffffffu && ERROR_INVALID_DATA==13);
owned_cleanup::WaitObservation observeProcess(HANDLE process) {
    const DWORD status=WaitForSingleObject(process,0);
    return owned_cleanup::classifyProcessWait(status,GetLastError());
}
constexpr DWORD CONNECT=0x50000000, STATE=0x50000001, PLAYMODE=0x50000002,
    NOWPLAYING=0x50000003, SUBTITLETRACKS=0x50000004, AUDIOTRACKS=0x50000005,
    POSITION=0x50000007, SEEKED=0x50000008, ENDSTREAM=0x50000009,
    DISCONNECT=0x5000000B, CURRENT_AUDIO=0x5000000C, CURRENT_SUBTITLE=0x5000000D,
    CURRENT_VOLUME=0x5000000E, CURRENT_MUTE=0x5000000F;
constexpr DWORD OPEN=0xA0000000, STOP=0xA0000001, PLAY=0xA0000004, PAUSE=0xA0000005,
    SET_POSITION=0xA0002000, AUDIO_DELAY=0xA0002001, SUBTITLE_DELAY=0xA0002002,
    SET_AUDIO=0xA0002004, SET_SUBTITLE=0xA0002005, GET_SUBTITLES=0xA0003000,
    GET_AUDIO=0xA0003001, GET_NOWPLAYING=0xA0003002, GET_POSITION=0xA0003004,
    GET_VOLUME=0xA0003009, GET_MUTE=0xA000300A, SET_VOLUME=0xA0003010,
    SET_MUTE=0xA0003011, CLOSE_APP=0xA0004006, SET_RATE=0xA0004008;
constexpr DWORD maximumCopyDataBytes=1024*1024;

std::wstring decimal(double number) {
    std::wostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::fixed << std::setprecision(3) << number;
    return stream.str();
}
double number(const std::wstring& text) {
    std::wistringstream stream(text);
    stream.imbue(std::locale::classic());
    double result=0;
    return stream >> result && std::isfinite(result) ? result : 0;
}
struct MpcProfileChoices {
    bool hardwareSet=false;
    bool useDefaultAudio=true;
    bool updaterConfigured=false;
};
MpcProfileChoices profileChoices(const std::wstring& text) {
    MpcProfileChoices choices;
    std::wistringstream lines(text);
    std::wstring section,line;
    constexpr std::wstring_view audioKey=L"audiorenderertype=";
    constexpr std::wstring_view updaterKey=L"updaterautocheck=";
    while (std::getline(lines,line)) {
        if (!line.empty() && line.back()==L'\r') line.pop_back();
        std::transform(line.begin(),line.end(),line.begin(),std::towlower);
        if (line.starts_with(L"[")) {
            const auto end=line.find(L']');
            if (end!=std::wstring::npos) section=line.substr(1,end-1);
        } else if (section==L"settings" && line.starts_with(audioKey)) {
            // MPC's portable profile uses the last entry and preserves nonempty values verbatim.
            choices.useDefaultAudio=line.size()==audioKey.size();
        } else if (section==L"settings" && line.starts_with(updaterKey)) {
            std::wistringstream value(line.substr(updaterKey.size()));
            int choice=-1;
            choices.updaterConfigured=(value>>choice) && (choice==0 || choice==1);
        } else if (section==L"internal filters\\lavvideo\\hwaccel" && line.starts_with(L"hwaccel=")) {
            choices.hardwareSet=true;
        }
    }
    return choices;
}
std::wstring quote(const std::wstring& argument) {
    std::wstring result=L"\"";
    size_t backslashes=0;
    for (wchar_t character:argument) {
        if (character==L'\\') { ++backslashes; continue; }
        if (character==L'\"') result.append(backslashes*2+1,L'\\');
        else result.append(backslashes,L'\\');
        backslashes=0;
        result+=character;
    }
    result.append(backslashes*2,L'\\');
    result+=L'\"';
    return result;
}
std::vector<std::wstring> fields(const std::wstring& text) {
    std::vector<std::wstring> result(1);
    for (size_t index=0;index<text.size();++index) {
        if (text[index]==L'\\' && index+1<text.size() && text[index+1]==L'|') {
            result.back()+=L'|'; ++index;
        } else if (text[index]==L'|') result.emplace_back();
        else result.back()+=text[index];
    }
    return result;
}
std::vector<Track> tracks(const std::wstring& text,bool subtitles) {
    auto items=fields(text);
    std::vector<Track> result;
    if (items.size()<2) {
        if (subtitles) result.push_back({-1,L"Off",true});
        return result;
    }
    const auto trackIndex=number(items.back());
    const int selected=trackIndex>=double((std::numeric_limits<int>::min)()) &&
        trackIndex<=double((std::numeric_limits<int>::max)()) ? static_cast<int>(trackIndex) : INT_MAX;
    if (subtitles) result.push_back({-1,L"Off",selected==-1});
    for (size_t index=0;index+1<items.size();++index)
        result.push_back({static_cast<int>(index),items[index],static_cast<int>(index)==selected});
    return result;
}
std::wstring windowsError(const wchar_t* context,DWORD code=GetLastError()) {
    win32::UniqueLocalMem<wchar_t> message;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER|FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,code,0,reinterpret_cast<wchar_t*>(message.put()),0,nullptr);
    std::wstring result=std::wstring(context)+L" ("+std::to_wstring(code)+L")";
    if (message) { result+=L": "; result+=message.get(); }
    return result;
}

bool writeWindowStyle(HWND window,int index,LONG_PTR value) {
    SetLastError(ERROR_SUCCESS);
    return SetWindowLongPtrW(window,index,value)!=0 || GetLastError()==ERROR_SUCCESS;
}

bool mapRect(HWND from,HWND to,RECT& rect) {
    SetLastError(ERROR_SUCCESS);
    return MapWindowPoints(from,to,reinterpret_cast<POINT*>(&rect),2)!=0 || GetLastError()==ERROR_SUCCESS;
}

std::array<RECT,4> projectionRegions(const RECT& viewport,const RECT& caption) {
    RECT cut{};
    if (!IntersectRect(&cut,&viewport,&caption)) return {viewport};
    return {RECT{viewport.left,cut.bottom,viewport.right,viewport.bottom},
            RECT{viewport.left,viewport.top,viewport.right,cut.top},
            RECT{viewport.left,cut.top,cut.left,cut.bottom},
            RECT{cut.right,cut.top,viewport.right,cut.bottom}};
}

RECT projectionCrop(const RECT& region,const RECT& viewport,const RECT& source) {
    if (IsRectEmpty(&region) || IsRectEmpty(&source) || IsRectEmpty(&viewport)) return {};
    auto x=[&](LONG edge){return source.left+MulDiv(edge-viewport.left,source.right-source.left,viewport.right-viewport.left);};
    auto y=[&](LONG edge){return source.top+MulDiv(edge-viewport.top,source.bottom-source.top,viewport.bottom-viewport.top);};
    return {x(region.left),y(region.top),x(region.right),y(region.bottom)};
}

RECT fitSource(const RECT& viewport,const RECT& source) {
    if (IsRectEmpty(&viewport) || IsRectEmpty(&source)) return {};
    const LONG w=viewport.right-viewport.left,h=viewport.bottom-viewport.top;
    const LONG sw=source.right-source.left,sh=source.bottom-source.top;
    LONG width=w,height=h;
    if (std::int64_t{sw}*h>std::int64_t{w}*sh) height=std::clamp<LONG>(MulDiv(w,sh,sw),1,h);
    else width=std::clamp<LONG>(MulDiv(h,sw,sh),1,w);
    const LONG x=viewport.left+(w-width)/2,y=viewport.top+(h-height)/2;
    return {x,y,x+width,y+height};
}

bool sendCopyData(HWND player,HWND controller,DWORD command,const std::wstring& payload,UINT timeout) {
    if (!player || !IsWindow(player) || !controller || payload.size()>=maximumCopyDataBytes/sizeof(wchar_t)) return false;
    COPYDATASTRUCT data{};
    data.dwData=command;
    data.cbData=static_cast<DWORD>((payload.size()+1)*sizeof(wchar_t));
    data.lpData=const_cast<wchar_t*>(payload.c_str());
    DWORD_PTR result=0;
    return SendMessageTimeoutW(player,WM_COPYDATA,reinterpret_cast<WPARAM>(controller),
        reinterpret_cast<LPARAM>(&data),SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,timeout,&result)!=0;
}

// MPC synchronously calls the shell back while serving a getter. A slow graph
// must not hold up the shell's event loop. Queue the latest desired settings
// ahead of readbacks. The shell thread alone consumes replies and updates state.
constexpr UINT sourceLayoutCompleteMessage=WM_APP+1; // private presentation owner only
class MpcStatusChannel {
#ifdef MEDIA_MPC_LAYOUT_TEST
    friend struct MpcLayoutAudit;
#endif
public:
    struct LayoutResult { std::uint64_t revision=0; DWORD error=0; };
private:
    using CommandMask=unsigned;
    static constexpr std::array<DWORD,10> commands{
        SET_VOLUME, SET_MUTE, SET_AUDIO, SET_SUBTITLE,
        GET_NOWPLAYING, GET_POSITION, GET_VOLUME, GET_MUTE, GET_AUDIO, GET_SUBTITLES};
    HWND player_,controller_;
    DWORD pid_;
    std::mutex mutex_;
    std::condition_variable wake_;
    CommandMask pending_=0;
    std::array<std::wstring,commands.size()> payloads_;
    RECT layoutBounds_{};
    HWND layoutOwner_{};
    UINT layoutFlags_=0;
    std::uint64_t layoutRevision_=0;
    LayoutResult completedLayout_{};
    bool stopped_=false;
    std::atomic<std::uint64_t> seekEpoch_{1},positionEpoch_{0};
    win32::UniqueHandle scrubIdle_{CreateEventW(nullptr,TRUE,TRUE,nullptr)};
    std::optional<std::wstring> scrubTarget_;
    std::thread thread_;

    DWORD positionSource(const RECT& bounds,UINT flags,std::unique_lock<std::mutex>& lock) {
        DWORD owner=0;
        RECT before{};
        if (!GetWindowThreadProcessId(player_,&owner) || owner!=pid_ || !GetWindowRect(player_,&before))
            return ERROR_INVALID_WINDOW_HANDLE;
        lock.unlock();
        const BOOL queued=SetWindowPos(player_,nullptr,bounds.left,bounds.top,bounds.right-bounds.left,
                bounds.bottom-bounds.top,flags|SWP_NOACTIVATE|SWP_NOZORDER|SWP_ASYNCWINDOWPOS);
        const auto error=queued ? ERROR_SUCCESS : GetLastError();
        lock.lock();
        if (!queued) return error ? error : ERROR_GEN_FAILURE;
        // The asynchronous call only queues the request on MPC's UI thread.
        // Read back the native geometry before a seek or projection uses it.
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(350);
        while (!stopped_) {
            RECT actual{},client{};
            if (!GetWindowThreadProcessId(player_,&owner) || owner!=pid_ || !GetWindowRect(player_,&actual))
                return ERROR_INVALID_WINDOW_HANDLE;
            const bool accepted=EqualRect(&actual,&bounds) || !EqualRect(&actual,&before);
            const bool visible=!(flags&SWP_SHOWWINDOW) || IsWindowVisible(player_);
            const bool clientReady=!(flags&SWP_FRAMECHANGED) ||
                (GetClientRect(player_,&client) && client.right==actual.right-actual.left &&
                    client.bottom==actual.bottom-actual.top);
            if (accepted && visible && clientReady) return ERROR_SUCCESS;
            const auto now=std::chrono::steady_clock::now();
            if (now>=deadline) return ERROR_TIMEOUT;
            wake_.wait_until(lock,std::min(deadline,now+std::chrono::milliseconds(4)),[&] {
                return stopped_;
            });
        }
        return ERROR_CANCELLED;
    }

    void applyPendingLayout(std::unique_lock<std::mutex>& lock) {
        if (completedLayout_.revision==layoutRevision_) return;
        const RECT bounds=layoutBounds_;
        const HWND notify=layoutOwner_;
        const UINT flags=std::exchange(layoutFlags_,0u);
        const auto revision=layoutRevision_;
        const auto error=positionSource(bounds,flags,lock);
        if (error) layoutFlags_|=flags; // One-shot frame/show flags belong to the next accepted layout.
        completedLayout_={revision,error};
        if (!stopped_ && notify && !error) PostMessageW(notify,sourceLayoutCompleteMessage,0,0);
    }

    void run() {
        std::unique_lock lock(mutex_);
        while (!stopped_) {
            wake_.wait(lock,[&]{ return stopped_ || scrubTarget_ || pending_ || completedLayout_.revision!=layoutRevision_; });
            if (stopped_) return;
            if (scrubTarget_) {
                // Apply any accepted window size before the seek can block in MPC's IPC handler.
                applyPendingLayout(lock);
                if (stopped_) return;
                auto target=std::exchange(scrubTarget_,std::nullopt);
                lock.unlock();
                DWORD owner{};
                if (GetWindowThreadProcessId(player_,&owner) && owner==pid_)
                    sendCopyData(player_,controller_,SET_POSITION,*target,350);
                lock.lock();
                if (stopped_) return;
                if (!scrubTarget_) {
                    if (scrubIdle_) SetEvent(scrubIdle_.get());
                    auto index=std::find(commands.begin(),commands.end(),GET_POSITION)-commands.begin();
                    pending_|=1u<<index;
                }
            }
            applyPendingLayout(lock);
            // Consume the requested set once. New requests during a slow
            // reply can schedule at most one further copy of each getter.
            const CommandMask due=std::exchange(pending_,0u);
            auto batch=std::move(payloads_);
            const auto epoch=seekEpoch_.load();
            for (size_t i=0;i<commands.size() && !stopped_;++i) {
                if (!(due & (1u<<i))) continue;
                // A Snap or restore may arrive during the previous synchronous
                // reply. Apply the latest source bounds before another IPC wait.
                applyPendingLayout(lock);
                if (stopped_) break;
                if (scrubTarget_) {
                    // Yield before the next synchronous getter. Keep newer requests
                    // and restore only the unserved settings from this batch.
                    for (size_t j=i;j<commands.size();++j) {
                        const auto bit=1u<<j;
                        if ((due&bit) && !(pending_&bit)) {
                            pending_|=bit;
                            payloads_[j]=std::move(batch[j]);
                        }
                    }
                    break;
                }
                if (commands[i]==GET_POSITION) {
                    if (epoch!=seekEpoch_.load()) continue;
                    positionEpoch_.store(epoch);
                }
                lock.unlock();
                DWORD owner=0;
                if (GetWindowThreadProcessId(player_,&owner) && owner==pid_)
                    sendCopyData(player_,controller_,commands[i],batch[i],200);
                lock.lock();
            }
        }
    }
public:
    MpcStatusChannel(HWND player,HWND controller,DWORD pid)
        :player_(player),controller_(controller),pid_(pid),thread_([this]{run();}) {}
    std::uint64_t position(const RECT& bounds,UINT flags,HWND notify=nullptr) {
        std::lock_guard lock(mutex_);
        if (stopped_) return 0;
        layoutBounds_=bounds;
        layoutOwner_=notify;
        layoutFlags_|=flags;
        ++layoutRevision_;
        wake_.notify_one();
        return layoutRevision_;
    }
    LayoutResult completedLayout() {
        std::lock_guard lock(mutex_);
        return completedLayout_;
    }
    bool scrub(std::wstring target) {
        std::lock_guard lock(mutex_);
        if (!scrubIdle_ || stopped_) return false;
        ++seekEpoch_;
        scrubTarget_=std::move(target);
        ResetEvent(scrubIdle_.get());
        wake_.notify_one();
        return true;
    }
    bool scrubbing() const { return scrubIdle_ && WaitForSingleObject(scrubIdle_.get(),0)==WAIT_TIMEOUT; }
    bool finishScrub() const {
        // MPC synchronously sends clock notifications to the UI. Deliver sent
        // messages while an explicit subsequent transport command fences a seek.
        const auto deadline=GetTickCount64()+850;
        const auto idle=scrubIdle_.get();
        while (scrubbing()) {
            const auto now=GetTickCount64();
            if (now>=deadline) return false;
            const DWORD result=MsgWaitForMultipleObjectsEx(1,&idle,DWORD(deadline-now),
                QS_SENDMESSAGE,MWMO_INPUTAVAILABLE);
            if (result==WAIT_OBJECT_0) return true;
            if (result!=WAIT_OBJECT_0+1) return false;
            MSG message{};
            PeekMessageW(&message,nullptr,0,0,PM_NOREMOVE|PM_QS_SENDMESSAGE);
        }
        return true;
    }
    void invalidatePosition() { ++seekEpoch_; }
    bool currentPosition() const {
        const auto issued=positionEpoch_.load();
        return !scrubbing() && (!issued || issued==seekEpoch_.load());
    }
    void request(DWORD command,std::wstring payload={}) {
        const auto it=std::find(commands.begin(),commands.end(),command);
        if (it==commands.end()) return;
        {
            std::lock_guard lock(mutex_);
            if (stopped_) return;
            const auto i=static_cast<size_t>(it-commands.begin());
            payloads_[i]=std::move(payload);
            pending_|=1u<<i;
        }
        wake_.notify_one();
    }
    void stop() {
        {
            std::lock_guard lock(mutex_);
            stopped_=true;
            scrubTarget_.reset();
            if (scrubIdle_) SetEvent(scrubIdle_.get());
            pending_=0;
        }
        wake_.notify_one();
    }
    ~MpcStatusChannel() {
        stop();
        thread_.join();
    }
};

class MpcProjectionTrace {
    win32::UniqueHandle file_;
    LARGE_INTEGER frequency_{};
    std::array<ULONGLONG,5> lastSample_{};
    unsigned count_=0;
public:
    static std::unique_ptr<MpcProjectionTrace> fromEnvironment() noexcept {
        return ffi::guard("MpcProjectionTrace::fromEnvironment", [&]() -> std::unique_ptr<MpcProjectionTrace> {
            constexpr auto var=L"MEDIA_PLAYER_MPC_PROJECTION_TRACE_DIR";
            const DWORD length=GetEnvironmentVariableW(var,nullptr,0);
            if (!length || length>32768) return {};
            std::wstring value(length,0);
            if (GetEnvironmentVariableW(var,value.data(),length)!=length-1) return {};
            value.resize(length-1);
            const std::filesystem::path directory(value);
            if (!directory.is_absolute() || !std::filesystem::is_directory(directory)) return {};
            auto trace=std::make_unique<MpcProjectionTrace>();
            LARGE_INTEGER start{};
            if (!QueryPerformanceCounter(&start) || !QueryPerformanceFrequency(&trace->frequency_)) return {};
            const auto path=directory/(L"mpc-projection-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(start.QuadPart)+L".jsonl");
            trace->file_.reset(CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
            if (!trace->file_) return {};
            return trace;
        }, std::unique_ptr<MpcProjectionTrace>{});
    }
    ~MpcProjectionTrace() = default;
    void sample(size_t slot,HWND controller,HWND player,HTHUMBNAIL handle,const RECT& dest,const RECT& source,
                bool cropSource,bool visible,bool republish,DWORD flags,HRESULT hr,const char* event,bool cached=false) noexcept {
        if (count_>=512 || slot>=lastSample_.size()) return;
        const auto now=GetTickCount64();
        if (cached && now-lastSample_[slot]<1000) return;
        lastSample_[slot]=now;
        if (!ffi::guardVoid("MpcProjectionTrace::sample", [&] {
            FILETIME utc{};
            LARGE_INTEGER begin{},end{};
            QueryPerformanceCounter(&begin);
            GetSystemTimePreciseAsFileTime(&utc);
            SIZE thumbnail{};
            const auto query=handle?DwmQueryThumbnailSourceSize(handle,&thumbnail):E_HANDLE;
            RECT window{},client{},owner{};
            const bool haveWindow=GetWindowRect(player,&window)!=FALSE;
            const bool haveClient=GetClientRect(player,&client)!=FALSE;
            const bool haveOwner=GetClientRect(controller,&owner) && mapRect(controller,HWND_DESKTOP,owner);
            QueryPerformanceCounter(&end);
            std::ostringstream line;
            auto rect=[&](const RECT& r,bool valid) {
                if (valid) line<<'['<<r.left<<','<<r.top<<','<<r.right<<','<<r.bottom<<']';
                else line<<"null";
            };
            const auto filetime=(static_cast<ULONGLONG>(utc.dwHighDateTime)<<32)|utc.dwLowDateTime;
            line<<"{\"sequence\":"<<count_++<<",\"qpc\":"<<begin.QuadPart<<",\"qpcEnd\":"<<end.QuadPart
                <<",\"frequency\":"<<frequency_.QuadPart<<",\"utcFiletime\":"<<filetime<<",\"event\":\""<<event
                <<"\",\"slot\":"<<slot<<",\"thumbnail\":"<<reinterpret_cast<UINT_PTR>(handle)
                <<",\"controller\":"<<reinterpret_cast<UINT_PTR>(controller)<<",\"mpcFrame\":"<<reinterpret_cast<UINT_PTR>(player)
                <<",\"queryHr\":"<<query<<",\"thumbnailSourceSize\":";
            if (SUCCEEDED(query)) line<<'['<<thumbnail.cx<<','<<thumbnail.cy<<']'; else line<<"null";
            line<<",\"operationHr\":"; if (cached) line<<"null"; else line<<hr;
            line<<",\"submittedFlags\":"<<flags<<",\"visible\":"<<visible<<",\"forced\":"<<republish
                <<",\"sourcePolicy\":\""<<(cropSource?"explicit-crop":"whole-client")<<"\",\"destinationClient\":";
            rect(dest,visible);
            line<<",\"measuredSource\":";rect(source,visible);
            line<<",\"sourceWindowScreen\":";rect(window,haveWindow);
            line<<",\"sourceClient\":";rect(client,haveClient);
            line<<",\"ownerClientScreen\":";rect(owner,haveOwner);
            line<<"}\n";
            const auto payload=line.str();
            DWORD written=0;
            if (!WriteFile(file_.get(),payload.data(),static_cast<DWORD>(payload.size()),&written,nullptr) || written!=payload.size())
                count_=512;
        })) { count_=512; }
    }
};

class MpcBackend final:public Backend {
#ifdef MEDIA_MPC_LAYOUT_TEST
    friend struct MpcLayoutAudit;
#endif
    std::filesystem::path runtime_,config_,executable_;
    Snapshot state_;
    DWORD trackSerial_{};
    HWND trackSource_{};
    ULONGLONG trackQueryTime_{};
    std::shared_future<NavigationChoices> trackReadback_;
    std::optional<std::promise<NavigationChoices>> pendingTracks_;
    std::vector<Track> confirmedVideoTracks_;
    void clearVideoTracks() {
        if (pendingTracks_) {pendingTracks_->set_value(NavigationChoices::unavailable());pendingTracks_.reset();}
        trackReadback_={};
        trackSource_=nullptr;
        confirmedVideoTracks_.clear();
    }
    std::vector<Track> audio_,subtitles_;
    HANDLE process_=nullptr;
    win32::UniqueHandle job_;
    DWORD pid_=0;
    wchar_t pictureSession_[39]{};
    mpc_picture::Mapping pictureClock_;
    HANDLE compositionReady_{};
    bool compositionVisible_{};
    std::optional<ULONGLONG> firstPresentation_{};
    SIZE nativeStartupSize_{};
    unsigned queuedSteps_{};
    LONG stepSequence_{}, inFlightStep_{};
    std::optional<LONG64> steppedPicture_;
    ULONGLONG stepDeadline_{};
    void cancelSteps(bool clearPicture=true) {
        if (auto clock=pictureClock_.get()) {
            InterlockedExchange(&clock->request,0);
            if (!clearPicture && inFlightStep_ &&
                InterlockedCompareExchange(&clock->pausedRequest,0,0)==inFlightStep_) {
                const auto pts=InterlockedCompareExchange64(&clock->pausedPicture,0,0);
                if (pts!=mpc_picture::unknown) steppedPicture_=pts;
            }
        }
        queuedSteps_=0;
        inFlightStep_=0;
        if (clearPicture) steppedPicture_.reset();
    }
    void alignClockAfterStepping() {
        // Audio and the graph clock remain paused while the renderer advances.
        cancelSteps(false);
        auto position=std::exchange(steppedPicture_,std::nullopt);
        if (position && state_.status==Status::paused) seek(double(*position)/10000000.);
    }
    void serviceSteps(ULONGLONG now) {
        auto clock=pictureClock_.get();
        if (!queuedSteps_ || !clock) return;
        if (inFlightStep_ && InterlockedCompareExchange(&clock->pausedRequest,0,0)==inFlightStep_) {
            const auto pts=InterlockedCompareExchange64(&clock->pausedPicture,0,0);
            if (pts!=mpc_picture::unknown) steppedPicture_=pts;
            inFlightStep_=0;
            if (!--queuedSteps_) {
                InterlockedExchange(&clock->request,0);
                return;
            }
            stepDeadline_=now+2500;
        }
        if (InterlockedCompareExchange(&clock->atEnd,0,0) ||
            (inFlightStep_ && InterlockedCompareExchange(&clock->failedRequest,0,0)==inFlightStep_) ||
            now>=stepDeadline_) {
            cancelSteps(false);
            return;
        }
        if (state_.status!=Status::paused || inFlightStep_) return;
        if (!steppedPicture_) {
            const auto anchor=InterlockedCompareExchange64(&clock->picture,0,0);
            if (anchor!=mpc_picture::unknown) steppedPicture_=anchor;
        }
        stepSequence_=stepSequence_==LONG_MAX?1:stepSequence_+1;
        inFlightStep_=stepSequence_;
        InterlockedExchange(&clock->request,inFlightStep_);
        stepDeadline_=now+2500;
        if (!SetEvent(pictureClock_.wake())) cancelSteps(false);
    }
    HWND player_=nullptr,video_=nullptr,controller_=nullptr,cloakOwner_=nullptr,dialogOwner_=nullptr;
    win32::UniqueWinEventHook dialogHook_;
    win32::UniqueWinEventHook locationHook_;
    bool layoutTimerArmed_=false;
    bool layoutPostPending_=false;
    static constexpr wchar_t dialogContext[]=L"MediaPlayerProject.PrivateMpcDialogController";
    struct Projection {
        HTHUMBNAIL handle=nullptr;
        RECT source{},destination{};
        bool visible=false,hasExplicitSource=false;
    };
    // The last thumbnail always follows the entire source client. Cropped caption
    // segments have their own registrations so an old source rectangle cannot
    // survive a transition back to the whole video.
    std::array<Projection,5> projections_{};
    std::unique_ptr<MpcProjectionTrace> projectionTrace_=MpcProjectionTrace::fromEnvironment();
    static constexpr UINT_PTR layoutTimer=1;
    static constexpr ULONG_PTR layoutWake=0x4d504c59; // Shell-local WM_COPYDATA wakeup.
    RECT desiredBounds_{},sourceClient_{},viewport_{};
    HMONITOR viewportMonitor_=nullptr;
    std::uint64_t layoutRevision_=0;
    ULONGLONG layoutStarted_=0,lastLayoutRequest_=0;
    MpcViewportSchedule viewportSchedule_;
    bool observingLayout_=false,canCorrectOpenLayout_=false;

    bool embedded_=false,awaitingGraph_=false,pendingEmbed_=false;
    bool cloakConfirmed_=false,firstLoadPending_=false,openDeliveryUnconfirmed_=false;
    ULONGLONG cloakDeadline_{};
    std::optional<Status> openingPlayMode_;
    bool dispatchingSeek_=false;
    bool shuttingDown_=false,pendingOpen_=false,pendingInformation_=false,
        pendingConfiguration_=false,pendingSettings_=false,loaded_=false;
    ULONGLONG started_=0,opened_=0,lastPosition_=0,lastAudioState_=0;
    ULONGLONG startLoadedGraphAt_=0,seekPositionDue_=0;
    int desiredVolume_=70;
    bool desiredMute_=false;
    double desiredRate_=1;
    std::optional<double> appliedRate_;
    ULONGLONG rateRetryAt_{};
    owned_cleanup::State cleanup_;
    std::unique_ptr<MpcStatusChannel> statusChannel_;

    bool send(DWORD command,const std::wstring& payload=L"") {
        return (!statusChannel_ || statusChannel_->finishScrub()) && ownFrame() && sendCopyData(player_,controller_,command,payload,350);
    }
    void applyPlayingRate() {
        // MPC starts playback while setting speed. Keep this transport command ordered
        // with synchronous seeks and pauses; the status worker can deliver them out of order.
        const double requested=desiredRate_;
        if (state_.status!=Status::playing || !loaded_ || appliedRate_==requested) return;
        const auto now=GetTickCount64();
        if (now<rateRetryAt_) return;
        rateRetryAt_=now+500;
        if (send(SET_RATE,decimal(requested)))
            appliedRate_=requested;
    }
    void setTransport(bool playing) {
        if (shuttingDown_) return;
        if (!loaded_) {
            send(playing?PLAY:PAUSE);
            return;
        }
        if ((statusChannel_ && !statusChannel_->finishScrub()) || !ownFrame()) return;
        // OnApiPlay/OnApiPause test the old graph state, then post their command.
        // A newer Play can be discarded while an older posted Pause is pending.
        // Run the same explicit handlers on the graph's UI thread, in order.
        constexpr UINT playCommand=887, pauseCommand=888;
        DWORD_PTR result{};
        SendMessageTimeoutW(player_,WM_COMMAND,playing?playCommand:pauseCommand,0,
            SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,350,&result);
    }
    MpcStatusChannel& channel() {
        if (!statusChannel_) statusChannel_=std::make_unique<MpcStatusChannel>(player_,controller_,pid_);
        return *statusChannel_;
    }
    void updateStatus(DWORD command,std::wstring payload={}) {
        if (!player_ || shuttingDown_ || state_.status==Status::error) return;
        channel().request(command,std::move(payload));
    }
    void command(unsigned int id) {
        if (!shuttingDown_ && (!statusChannel_ || statusChannel_->finishScrub()) && ownFrame()) PostMessageW(player_,WM_COMMAND,id,0);
    }
    void fail(const std::wstring& error,diagnostic::Origin origin={}) { cancelSteps();
        state_.origin=origin ? origin : MEDIA_ORIGIN(backendError);
        diagnosticSink_.publish(state_.origin);
        state_.status=Status::error;
        state_.error=error;
        pendingOpen_=pendingEmbed_=awaitingGraph_=false;
        if (statusChannel_) statusChannel_->stop();
        clearPresentation();
    }
    bool portableSettings(std::wstring& error,bool& useDefaultAudio) {
        useDefaultAudio=true;
        try {
            const auto ini=runtime_/L"mpc-hc64.ini";
            if (std::filesystem::exists(ini)) {
                std::ifstream file(ini,std::ios::binary);
                std::string bytes((std::istreambuf_iterator<char>(file)),{});
                if (!file.eof() && file.fail()) { error=L"Cannot read the app-local MPC-HC settings."; return false; }
                bool little=bytes.size()>=2 && static_cast<unsigned char>(bytes[0])==0xff && static_cast<unsigned char>(bytes[1])==0xfe;
                bool big=bytes.size()>=2 && static_cast<unsigned char>(bytes[0])==0xfe && static_cast<unsigned char>(bytes[1])==0xff;
                std::wstring text;
                if (little || big) {
                    for(size_t index=2;index+1<bytes.size();index+=2) {
                        unsigned first=static_cast<unsigned char>(bytes[index]),second=static_cast<unsigned char>(bytes[index+1]);
                        text+=static_cast<wchar_t>(little?first|(second<<8):second|(first<<8));
                    }
                } else {
                    const size_t first=bytes.starts_with("\xEF\xBB\xBF")?3:0;
                    for(size_t i=first;i<bytes.size();++i)text+=static_cast<unsigned char>(bytes[i]);
                }
                const auto choices=profileChoices(text);
                useDefaultAudio=choices.useDefaultAudio;
                if(!choices.hardwareSet || !choices.updaterConfigured) {
                    std::ofstream append(ini,std::ios::binary|std::ios::app);
                    std::wstring setting;
                    if (!choices.hardwareSet) setting+=L"\r\n[Internal Filters\\LAVVideo\\HWAccel]\r\nHWAccel=5\r\n";
                    // An unanswered update prompt runs before the slave handshake.
                    if (!choices.updaterConfigured) setting+=L"\r\n[Settings]\r\nUpdaterAutoCheck=0\r\n";
                    for(wchar_t character:setting) {
                        if(little || big) {
                            char low=static_cast<char>(character&255),high=static_cast<char>((character>>8)&255);
                            append.put(little?low:high);append.put(little?high:low);
                        } else append.put(static_cast<char>(character));
                    }
                    if(!append){error=L"Cannot complete the app-local MPC-HC settings.";return false;}
                }
                return true;
            }
            std::filesystem::create_directories(config_);
            // The existence of this adjacent file selects portable mode before
            // MPC-HC opens its settings store. Never overwrite user settings.
            const char* content="[Settings]\r\nAllowMultipleInstances=1\r\nKeepHistory=0\r\nShowOSD=0\r\nDSVidRen=14\r\nLastGPUCheck=1\r\nUpdaterAutoCheck=0\r\nRememberWindowPos=0\r\nRememberWindowSize=0\r\n[Internal Filters\\LAVVideo\\HWAccel]\r\nHWAccel=5\r\n";
            std::ofstream file(ini,std::ios::binary|std::ios::trunc);
            file << content;
            if (!file) { error=L"Cannot create app-local MPC-HC portable settings: "+ini.wstring(); return false; }
            // LastGPUCheck suppresses first-run tuning that writes shared renderer registry values.
            return true;
        } catch (const std::exception&) { error=L"Cannot prepare the app-local MPC-HC configuration directory."; return false; }
    }
    bool launch(std::wstring& error) {
        if (process_) {
            const auto observed=observeProcess(process_);
            if (observed.state==owned_cleanup::WaitState::pending) return true;
            if (observed.state==owned_cleanup::WaitState::failed) {
                error=L"Cannot verify the owned MPC-HC process (Windows error "+std::to_wstring(observed.error)+L").";
                return false;
            }
        }
        releaseHandles();
        if (!std::filesystem::exists(executable_)) { error=L"Portable MPC-HC is missing: "+executable_.wstring(); return false; }
        bool useDefaultAudio;
        if (!portableSettings(error,useDefaultAudio)) return false;
        RECT initialViewport{};
        if (!sourceBounds(initialViewport) &&
            (!pendingSettings_ || !GetClientRect(controller_,&initialViewport) || IsRectEmpty(&initialViewport))) {
            error=L"Cannot locate the initial MPC-HC video viewport."; return false;
        }
        // MPC uses /fixedsize to skip its own auto-zoom when opening media.
        // The shell can still reposition and resize the private window.
        const auto initialSize=std::to_wstring(initialViewport.right-initialViewport.left)+L","+
                               std::to_wstring(initialViewport.bottom-initialViewport.top);
        // MPC-HC parses /slave with _ttoi and IntToPtr, even on x64.
        const auto slave=HandleToLong(controller_);
        std::wstring line=quote(executable_.wstring())+L" /new /nofocus /viewpreset 1 /fixedsize "+initialSize+L" /slave "+std::to_wstring(slave);
        // The private player's /audiorenderer 3 selects its WASAPI renderer
        // with PCM time stretching. DirectSound can stall the graph at
        // 4x. An explicitly configured renderer or endpoint stays in charge.
        if (useDefaultAudio) line+=L" /audiorenderer 3";
        // Seed the private process before the first sample. Later changes
        // continue through the acknowledged slave commands.
        if (!pendingSettings_) {
            line+=L" /volume "+std::to_wstring(desiredVolume_);
            if (desiredMute_) line+=L" /mute";
        }
        STARTUPINFOW startup{};
        startup.cb=sizeof(startup);
        startup.dwFlags=STARTF_USESHOWWINDOW|STARTF_FORCEOFFFEEDBACK;
        startup.wShowWindow=SW_HIDE;
        PROCESS_INFORMATION process{};
        GUID nonce{};
        if (FAILED(CoCreateGuid(&nonce)) || !StringFromGUID2(nonce,pictureSession_,39)) {
            error=L"Cannot create the MPC-HC session identity."; return false;
        }
        win32::UniqueEnvironmentBlock inherited(GetEnvironmentStringsW());
        if (!inherited) {error=windowsError(L"Cannot read the MPC-HC environment");return false;}
        const std::wstring prefix=std::wstring(mpc_picture::sessionVariable)+L"=";
        std::vector<std::wstring> variables;
        for (auto v=inherited.get(); *v; v+=std::wcslen(v)+1)
            if (_wcsnicmp(v,prefix.c_str(),prefix.size())!=0) variables.emplace_back(v);
        inherited.reset();
        variables.emplace_back(prefix+pictureSession_);
        std::sort(variables.begin(),variables.end(),[](auto const& a,auto const& b) {
            return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_LESS_THAN;
        });
        std::wstring environment;
        for (auto const& v:variables) { environment+=v; environment.push_back(0); }
        environment.push_back(0); // CreateProcessW receives an explicitly double-NUL-terminated environment block.
        if (!CreateProcessW(executable_.c_str(),line.data(),nullptr,nullptr,FALSE,
            CREATE_SUSPENDED|CREATE_UNICODE_ENVIRONMENT,environment.data(),runtime_.c_str(),&startup,&process)) {
            error=windowsError(L"Cannot start portable MPC-HC"); return false;
        }
        process_=process.hProcess;
        win32::UniqueHandle childThread(process.hThread);
        pid_=process.dwProcessId;
        pictureClock_.attach(pid_,true,pictureSession_);
        if (!pictureClock_.get())
            OutputDebugStringW(L"MPC-HC picture clock is unavailable. Playback and native frame stepping remain available.\n");
        cleanup_={};
        job_.reset(CreateJobObjectW(nullptr,nullptr));
        const auto abandonLaunch=[&](const wchar_t* operation,DWORD code) {
            childThread.reset();
            TerminateProcess(process_,ERROR_PROCESS_ABORTED);
            if (WaitForSingleObject(process_,1000)==WAIT_OBJECT_0) releaseHandles();
            error=windowsError(operation,code);
            return false;
        };
        if (!job_) return abandonLaunch(L"Cannot create the private MPC-HC process job",GetLastError());
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job_.get(),JobObjectExtendedLimitInformation,&limits,sizeof(limits)) ||
            !AssignProcessToJobObject(job_.get(),process_)) {
            const auto reason=GetLastError();
            job_.reset();
            return abandonLaunch(L"Cannot bind the MPC-HC process to its private job",reason);
        }
        if (ResumeThread(childThread.get())==DWORD(-1))
            return abandonLaunch(L"Cannot resume the owned MPC-HC process",GetLastError());
        childThread.reset();
        started_=GetTickCount64();
        shuttingDown_=false;
        return true;
    }
    bool ownFrame() const {
        DWORD owner=0;
        return player_ && pid_ && GetWindowThreadProcessId(player_,&owner) && owner==pid_;
    }
    static void CALLBACK showDialog(HWINEVENTHOOK hook,DWORD,HWND dialog,LONG object,LONG child,DWORD,DWORD) {
        if (object!=OBJID_WINDOW || child!=CHILDID_SELF || !dialog || GetClassLongPtrW(dialog,GCW_ATOM)!=32770) return;
        const HWND frame=GetWindow(dialog,GW_OWNER);
        DWORD pid=0;
        if (!frame || !GetWindowThreadProcessId(frame,&pid)) return;
        const HWND anchor=pid==GetCurrentProcessId()?frame:GetWindow(frame,GW_OWNER);
        if (!anchor || !GetWindowThreadProcessId(anchor,&pid) || pid!=GetCurrentProcessId()) return;
        auto* self=static_cast<MpcBackend*>(GetPropW(anchor,dialogContext));
        if (!self || self->dialogHook_.get()!=hook || self->shuttingDown_ || self->state_.status==Status::error ||
            (frame!=self->player_ && frame!=self->cloakOwner_) ||
            !self->ownFrame()) return;
        if (!GetWindowThreadProcessId(dialog,&pid) || pid!=self->pid_ || !IsWindow(self->controller_)) return;
        self->revealDialog(dialog);
    }
    void revealDialog(HWND dialog) {
        // A sheet created under the private frame can retain its application
        // cloak after changing owners. Change the cloak through an owner in
        // our own process; the private video frame keeps its original owner.
        if (!dialogOwner_) dialogOwner_=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"STATIC",nullptr,
            WS_POPUP,0,0,0,0,controller_,nullptr,GetModuleHandleW(nullptr),nullptr);
        if (dialogOwner_) {
            const BOOL hidden=TRUE,visible=FALSE;
            if (SUCCEEDED(DwmSetWindowAttribute(dialogOwner_,DWMWA_CLOAK,&hidden,sizeof(hidden)))) {
                ShowWindow(dialogOwner_,SW_SHOWNOACTIVATE);
                if (writeWindowStyle(dialog,GWLP_HWNDPARENT,reinterpret_cast<LONG_PTR>(dialogOwner_)))
                    DwmSetWindowAttribute(dialogOwner_,DWMWA_CLOAK,&visible,sizeof(visible));
            }
        }
        const bool restored=writeWindowStyle(dialog,GWLP_HWNDPARENT,reinterpret_cast<LONG_PTR>(controller_));
        // Destroying an owner also destroys its owned native sheet. Retain
        // the zero-size owner until shutdown if the final reassignment failed.
        if (dialogOwner_ && GetWindow(dialog,GW_OWNER)!=dialogOwner_) {
            DestroyWindow(dialogOwner_); dialogOwner_=nullptr;
        }
        if (restored) SetWindowPos(dialog,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_ASYNCWINDOWPOS);
    }
    bool presentationResult(HRESULT hr,const wchar_t* operation) {
        if (SUCCEEDED(hr)) return true;
        std::wostringstream error;
        error << operation << L" (HRESULT 0x" << std::hex << static_cast<unsigned>(hr) << L")";
        fail(error.str(),MEDIA_ORIGIN(backendError).with(diagnostic::Code::hresult,static_cast<std::uint32_t>(hr)));
        return false;
    }
    HWND rendererWindow() const {
        const HWND pane=player_?GetDlgItem(player_,0xE900):nullptr; // AFX_IDW_PANE_FIRST
        const HWND renderer=pane?FindWindowExW(pane,nullptr,L"VRWindow",nullptr):nullptr;
        DWORD owner=0;
        return renderer && GetWindowThreadProcessId(renderer,&owner) && owner==pid_ ? renderer : nullptr;
    }
    bool sourceBounds(RECT& bounds,bool* compact=nullptr) const {
        if (!IsWindow(video_) || !GetClientRect(video_,&bounds)) return false;
        LONG w=std::max<LONG>(8,bounds.right-bounds.left),h=std::max<LONG>(8,bounds.bottom-bounds.top);
        MONITORINFO monitor{sizeof(MONITORINFO),{},{},0};
        if (!GetMonitorInfoW(MonitorFromWindow(video_,MONITOR_DEFAULTTONEAREST),&monitor)) return false;
        UINT dpi=GetDpiForWindow(video_);
        if (!dpi) dpi=96;
        // MPC's OnGetMinMaxInfo starts with a DPI-scaled 110-pixel dock minimum.
        // Keep the hidden renderer at a realizable, aspect-matched size for a
        // transport tile. Only the compositor has to draw at the tile's size.
        const LONG floor=MulDiv(110,dpi,96);
        const bool small=w<std::max<LONG>(floor,GetSystemMetricsForDpi(SM_CXMIN,dpi)) ||
                         h<std::max<LONG>(floor,GetSystemMetricsForDpi(SM_CYMIN,dpi));
        if (compact) *compact=small;
        const RECT& screen=monitor.rcMonitor;
        const auto fitOnMonitor=[&](LONG width,LONG height) {
            const RECT available{0,0,std::min(width,screen.right-screen.left),
                std::min(height,screen.bottom-screen.top)};
            const RECT fitted=fitSource(available,{0,0,width,height});
            return RECT{screen.left,screen.top,screen.left+fitted.right-fitted.left,screen.top+fitted.bottom-fitted.top};
        };
        // If the composition producer fell back during open, keep the real
        // picture source that was shown. Destinations can still resize freely.
        if (nativeStartupSize_.cx && nativeStartupSize_.cy) {
            bounds=fitOnMonitor(nativeStartupSize_.cx,nativeStartupSize_.cy);
            return true;
        }
        const HWND renderer=rendererWindow();
        const auto aspect=renderer?reinterpret_cast<ULONG_PTR>(GetPropW(renderer,mpc_picture::fittedAspectProperty)):0;
        if (renderer) {
            // The composited picture already proved this extent by presenting it.
            // A transient layout notification can invalidate fittedAspectProperty
            // without changing the pixels or the natural dimensions of that frame.
            auto size=reinterpret_cast<ULONG_PTR>(GetPropW(renderer,mpc_picture::naturalSizeProperty));
            if (!size && compositionReady_)
                size=reinterpret_cast<ULONG_PTR>(GetPropW(renderer,mpc_composition::preferredSizeProperty));
            const LONG nativeW=HIWORD(size),nativeH=LOWORD(size);
            // The renderer has confirmed an uncropped source and a standard display fit.
            // Keep its processing resolution stable throughout shell moves and resizes.
            if (nativeW>=floor && nativeH>=floor) {
                bounds=fitOnMonitor(nativeW,nativeH);
                return true;
            }
        }
        if (LOWORD(aspect) && HIWORD(aspect)) {
            const RECT ratio{0,0,LOWORD(aspect),HIWORD(aspect)};
            const RECT fit=fitSource({0,0,w,h},ratio);
            const LONG targetW=fit.right-fit.left,targetH=fit.bottom-fit.top;
            const LONG oldW=desiredBounds_.right-desiredBounds_.left,oldH=desiredBounds_.bottom-desiredBounds_.top;
            const RECT oldFit=fitSource({0,0,oldW,oldH},ratio);
            const bool sameAspect=std::abs(oldW-(oldFit.right-oldFit.left))<=1 && std::abs(oldH-(oldFit.bottom-oldFit.top))<=1;
            RECT accepted{},client{};
            // DWM already fits this entire live surface into the destination. Even a
            // very large contraction needs no new decoder viewport. Reconfiguring it
            // after the destination has settled can expose a partly resized frame.
            if (embedded_ && sameAspect && oldW>=targetW && oldH>=targetH &&
                desiredBounds_.left==monitor.rcMonitor.left && desiredBounds_.top==monitor.rcMonitor.top &&
                desiredBounds_.right<=monitor.rcMonitor.right && desiredBounds_.bottom<=monitor.rcMonitor.bottom &&
                GetWindowRect(player_,&accepted) && EqualRect(&accepted,&desiredBounds_) &&
                GetClientRect(renderer,&client) && client.right==oldW && client.bottom==oldH) {
                bounds=desiredBounds_;
                return true;
            }
            if (!small && targetW>=floor && targetH>=floor) {
                w=targetW;
                h=targetH;
            }
        }
        if (small) {
            const RECT& area=monitor.rcWork;
            const double factor=std::min({std::max(1.,std::max(MulDiv(512,dpi,96)/double(w),MulDiv(288,dpi,96)/double(h))),
                (area.right-area.left)/double(w),(area.bottom-area.top)/double(h)});
            w=std::max<LONG>(8,static_cast<LONG>(std::lround(w*factor)));
            h=std::max<LONG>(8,static_cast<LONG>(std::lround(h*factor)));
        }
        // Only DWM's destination follows the player. Keep the cloaked source
        // at the monitor origin so enlargement cannot clip its new pixels at
        // the monitor edge while its old desktop position is still displayed.
        bounds={monitor.rcMonitor.left,monitor.rcMonitor.top,monitor.rcMonitor.left+w,monitor.rcMonitor.top+h};
        return true;
    }
    bool project(Projection& part,const RECT& dest,const RECT& source,bool cropSource=true,bool republish=false) {
        const bool visible=!IsRectEmpty(&dest) && !IsRectEmpty(&source);
        if (visible && !part.handle) {
            const auto registration=DwmRegisterThumbnail(controller_,player_,&part.handle);
            if (FAILED(registration)) {
                if (projectionTrace_) projectionTrace_->sample(&part-projections_.data(),controller_,player_,part.handle,
                    dest,source,cropSource,visible,republish,0,registration,"register-failed");
                return presentationResult(registration,L"Cannot attach the MPC-HC video to the shell");
            }
        }
        // MPC can finish resizing its private renderer after the owner's last
        // publication. Refresh the whole-client binding once for that new size.
        const bool sourceChanged=changedWholeMpcSource(cropSource,visible,part.visible,source,part.source);
        if (sourceChanged) {
            HTHUMBNAIL fresh{};
            HRESULT hr=DwmRegisterThumbnail(controller_,player_,&fresh);
            if (SUCCEEDED(hr)) {
                DWM_THUMBNAIL_PROPERTIES full{};
                full.dwFlags=DWM_TNP_VISIBLE|DWM_TNP_SOURCECLIENTAREAONLY|DWM_TNP_RECTDESTINATION|DWM_TNP_RECTSOURCE;
                full.fVisible=TRUE;full.fSourceClientAreaOnly=TRUE;full.rcSource=source;full.rcDestination=dest;
                hr=DwmUpdateThumbnailProperties(fresh,&full);
                if (SUCCEEDED(hr)) hr=DwmUnregisterThumbnail(part.handle);
                if (SUCCEEDED(hr)) {
                    part.handle=fresh;part.visible=true;part.hasExplicitSource=true;
                    part.source=source;part.destination=dest;
                    if (projectionTrace_) projectionTrace_->sample(&part-projections_.data(),controller_,player_,fresh,
                        dest,source,true,true,republish,full.dwFlags,S_OK,"rebind-on-size");
                    return true;
                }
                DwmUnregisterThumbnail(fresh);
            }
            if (projectionTrace_) projectionTrace_->sample(&part-projections_.data(),controller_,player_,part.handle,
                dest,source,cropSource,visible,republish,0,hr,"rebind-fallback");
        }
        const bool publishAll=visible && (republish || !part.visible || sourceChanged);
        if (!part.handle) return true;
        if (!publishAll && part.visible==visible && (!visible || ((!cropSource || EqualRect(&source,&part.source)) &&
            EqualRect(&dest,&part.destination)))) {
            if (projectionTrace_ && visible) projectionTrace_->sample(&part-projections_.data(),controller_,player_,part.handle,
                dest,source,cropSource,visible,republish,0,S_OK,"cached",true);
            return true;
        }
        DWM_THUMBNAIL_PROPERTIES update{};
        if (part.visible!=visible || publishAll) {
            update.dwFlags=DWM_TNP_VISIBLE;
            update.fVisible=visible;
        }
        if (visible) {
            if (publishAll) {
                update.dwFlags|=DWM_TNP_SOURCECLIENTAREAONLY;
                update.fSourceClientAreaOnly=TRUE;
            }
            // Hiding a strip sends no rectangles to DWM. Reapply both when it returns.
            if (publishAll || !EqualRect(&dest,&part.destination)) update.dwFlags|=DWM_TNP_RECTDESTINATION;
            // DWM keeps the last explicit crop across visibility changes. A
            // failed replacement must also update the surviving handle's crop.
            // A forced destination update can precede a resize of the source.
            // Leave the existing whole-client crop alone until its extent changes.
            const bool refreshCrop=publishAll && (cropSource || !part.visible);
            if ((cropSource || part.hasExplicitSource || sourceChanged) && (refreshCrop || !EqualRect(&source,&part.source)))
                update.dwFlags|=DWM_TNP_RECTSOURCE;
            update.rcSource=source;
            update.rcDestination=dest;
        }
        const auto result=DwmUpdateThumbnailProperties(part.handle,&update);
        if (projectionTrace_) projectionTrace_->sample(&part-projections_.data(),controller_,player_,part.handle,
            dest,source,cropSource,visible,republish,update.dwFlags,result,sourceChanged?"source-size-update":"update");
        if (!presentationResult(result,L"Cannot update the MPC-HC video viewport")) return false;
        if (update.dwFlags&DWM_TNP_RECTSOURCE) part.hasExplicitSource=true;
        part.visible=visible;
        part.source=source;
        part.destination=dest;
        return true;
    }
    bool firstNativePictureAvailable(const RECT& source) {
        if (!firstPresentation_) return true;
        const auto renderer=rendererWindow();
        const auto choice=renderer ? GetPropW(renderer,mpc_composition::preferredSizeProperty) : nullptr;
        const auto clock=pictureClock_.get();
        const bool nativeFrame=clock && InterlockedCompareExchange64(&clock->picture,0,0)!=mpc_picture::unknown;
        constexpr ULONGLONG compositionStartupMs=1500;
        // A negotiated source can invalidate its old native back buffer when
        // expanding to the preferred size. Keep it unpublished until the
        // first shared Present, or deliberately select the native fallback.
        if (GetTickCount64()-*firstPresentation_<compositionStartupMs && (choice || !nativeFrame)) return false;
        if (choice) {
            nativeStartupSize_={source.right-source.left,source.bottom-source.top};
            canCorrectOpenLayout_=false;
        }
        firstPresentation_.reset();
        return true;
    }
    bool projectViewport(const RECT& source,bool republish=false) {
        RECT dest{};
        if (!GetClientRect(video_,&dest)) {
            fail(windowsError(L"Cannot measure the MPC-HC video viewport"));
            return false;
        }
        if (!mapRect(video_,controller_,dest)) {
            fail(windowsError(L"Cannot locate the MPC-HC video viewport"));
            return false;
        }
        viewport_=dest;
        dest=fitSource(dest,source);
        std::array<RECT,4> regions{};
        compositionVisible_=compositionReady_ && WaitForSingleObject(compositionReady_,0)==WAIT_OBJECT_0;
        if (compositionVisible_) firstPresentation_.reset();
        if (!compositionVisible_ && IsWindowVisible(video_) && !IsIconic(controller_) &&
            !IsRectEmpty(&source) && !IsRectEmpty(&dest) && firstNativePictureAvailable(source)) {
            RECT caption{};
            // DWM draws above child HWNDs. With a working shell-owned display
            // layer, the native caption can still receive input through the
            // picture. Otherwise expose the real caption region as before.
            // A WinUI composition host reserves its inline title row in fallback.
            // Its native viewport cannot intersect the caption buttons.
            const HWND buttons=compositionReady_ || GetPropW(controller_,L"MediaPlayer.Project.CaptionProjection.v1")?nullptr:
                FindWindowExW(controller_,nullptr,L"ReunionWindowingCaptionControls",nullptr);
            const bool hasCaption=buttons && (GetWindowLongPtrW(controller_,GWL_STYLE)&WS_CAPTION) && IsWindowVisible(buttons) &&
                                  GetWindowRect(buttons,&caption) && mapRect(HWND_DESKTOP,controller_,caption);
            regions=projectionRegions(dest,hasCaption?caption:RECT{});
        }
        const bool wholeClient=!IsRectEmpty(&dest) && EqualRect(&regions[0],&dest);
        if (!project(projections_.back(),wholeClient ? dest : RECT{},source,false,republish)) return false;
        if (wholeClient) regions[0]={};
        for (size_t i=0;i<regions.size();++i) {
            const RECT& region=regions[i];
            const RECT crop=projectionCrop(region,dest,source);
            if (!project(projections_[i],region,crop,true,republish)) return false;
        }
        return true;
    }
    static void CALLBACK locationChanged(HWINEVENTHOOK hook,DWORD,HWND hwnd,LONG object,LONG child,DWORD,DWORD) {
        if (object!=OBJID_WINDOW || child!=CHILDID_SELF || !hwnd) return;
        const HWND owner=GetWindow(hwnd,GW_OWNER);
        if (!owner) return;
        auto* self=static_cast<MpcBackend*>(GetPropW(owner,dialogContext));
        if (!self || self->locationHook_.get()!=hook || hwnd!=self->player_ ||
            self->shuttingDown_ || !self->observingLayout_ || !self->cloakOwner_) return;
        if (!self->layoutPostPending_) {
            self->layoutPostPending_=true;
            if (!PostMessageW(self->cloakOwner_,sourceLayoutCompleteMessage,0,0)) {
                self->layoutPostPending_=false;
            }
        }
    }
    void cancelOneShotLayoutTimer() noexcept {
        if (layoutTimerArmed_ && cloakOwner_) KillTimer(cloakOwner_,layoutTimer);
        layoutTimerArmed_=false;
    }
    void armOneShotLayoutDeadline(DWORD delayMs) noexcept {
        if (!cloakOwner_ || !observingLayout_) return;
        cancelOneShotLayoutTimer();
        layoutTimerArmed_=SetTimer(cloakOwner_,layoutTimer,std::max<DWORD>(16u,delayMs),observeLayout)!=0;
    }
    void stopObservingLayout() {
        cancelOneShotLayoutTimer();
        observingLayout_=false;
        layoutPostPending_=false;
    }
    void detachPresentationOwner() noexcept {
        stopObservingLayout();
        locationHook_.reset();
        dialogHook_.reset();
        if (dialogOwner_) {
            DestroyWindow(dialogOwner_);
            dialogOwner_=nullptr;
        }
        if (cloakOwner_) {
            RemovePropW(cloakOwner_,dialogContext);
            DestroyWindow(cloakOwner_);
            cloakOwner_=nullptr;
        }
    }
    void observeNextLayout() {
        if (!cloakOwner_) return;
        if (!observingLayout_) {
            layoutStarted_=GetTickCount64();
            observingLayout_=true;
        }
        // Event-driven layout sync via SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE)
        // (BUG-020). Replaces continuous 40 ms SetTimer polling; only arms a
        // single one-shot deadline timer when a settle/startup timeout is pending.
        if (!locationHook_ && ownFrame()) {
            locationHook_.reset(SetWinEventHook(
                EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_LOCATIONCHANGE,nullptr,locationChanged,
                pid_,GetWindowThreadProcessId(player_,nullptr),WINEVENT_OUTOFCONTEXT));
        }
        const auto now=GetTickCount64();
        if (viewportSchedule_.settling(now)) {
            armOneShotLayoutDeadline(90);
        } else if (firstPresentation_) {
            const ULONGLONG elapsed=now-*firstPresentation_;
            armOneShotLayoutDeadline(elapsed>=1500 ? 16u : static_cast<DWORD>(1500-elapsed));
        } else if (!embedded_ || !locationHook_) {
            armOneShotLayoutDeadline(200);
        } else {
            cancelOneShotLayoutTimer();
        }
    }
    void clearPresentation() {
        stopObservingLayout();
        embedded_=false;
        canCorrectOpenLayout_=false;
        firstPresentation_.reset();
        nativeStartupSize_={};
        layoutRevision_=0;
        viewportSchedule_={};
        sourceClient_={}; viewport_={}; viewportMonitor_=nullptr;
        for (auto& part:projections_) {
            if (part.handle) DwmUnregisterThumbnail(part.handle);
            part={};
        }
    }
    static void CALLBACK observeLayout(HWND anchor,UINT,UINT_PTR timerId,DWORD) {
        auto* self=static_cast<MpcBackend*>(GetPropW(anchor,dialogContext));
        if (!self || anchor!=self->cloakOwner_ || !self->observingLayout_ || self->shuttingDown_) return;
        if (timerId==layoutTimer) self->cancelOneShotLayoutTimer();
        self->layoutPostPending_=false;
        bool ready=false;
        const auto now=GetTickCount64();
        const bool republish=self->viewportSchedule_.takePublication(now);
        if (self->viewportSchedule_.deferSourceLayout(now)) {
            // A previous native resize may finish after another drag begins.
            // Keep the source crop current without submitting a new resize.
            const RECT& pending=self->desiredBounds_;
            bool newSource=false;
            if (self->sourceClient_.right!=pending.right-pending.left || self->sourceClient_.bottom!=pending.bottom-pending.top) {
                RECT client{};
                if (self->ownFrame() && GetClientRect(self->player_,&client) && !IsRectEmpty(&client) &&
                    !EqualRect(&client,&self->sourceClient_)) {
                    self->sourceClient_=client;
                    newSource=true;
                }
            }
            if ((!republish && !newSource) || self->projectViewport(self->sourceClient_,republish)) {
                if (self->viewportSchedule_.holdingSource() && !self->viewportSchedule_.settling(now)) {
                    self->stopObservingLayout();
                } else if (self->viewportSchedule_.settling(now)) {
                    self->armOneShotLayoutDeadline(90);
                }
                return;
            }
        } else {
            ready=self->alignSource(0,republish);
        }
        DWORD controllerPid=0;
        if ((ready || self->state_.status==Status::error) && GetWindowThreadProcessId(self->controller_,&controllerPid) &&
            controllerPid==GetCurrentProcessId()) {
            // Wake the controller's existing posted-poll route even in a
            // dormant paused window. Its handler only acknowledges the wake.
            COPYDATASTRUCT wake{layoutWake,0,nullptr};
            DWORD_PTR acknowledged=0;
            SendMessageTimeoutW(self->controller_,WM_COPYDATA,reinterpret_cast<WPARAM>(anchor),reinterpret_cast<LPARAM>(&wake),
                                SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,50,&acknowledged);
        }
    }
    bool alignSource(UINT flags=0,bool republish=false) {
        if (shuttingDown_ || state_.status==Status::error || !cloakOwner_ || !cloakConfirmed_) return false;
        RECT bounds{},actual{},client{};
        bool compact=false;
        // A window measured before completion of a queued SetWindowPos cannot
        // establish the resulting viewport. Credit only published revisions.
        const auto done=statusChannel_ ? statusChannel_->completedLayout() : MpcStatusChannel::LayoutResult{};
        if (!ownFrame() || !sourceBounds(bounds,&compact) || !GetWindowRect(player_,&actual) || !GetClientRect(player_,&client)) {
            fail(L"Cannot measure the native MPC-HC presentation window.");
            return false;
        }
        const auto now=GetTickCount64();
        const bool changed=!layoutRevision_ || !EqualRect(&desiredBounds_,&bounds);
        const bool completed=!changed && done.revision==layoutRevision_;
        const bool waitingForGeometry=completed && done.error==ERROR_TIMEOUT;
        const bool usable=client.right>=8 && client.bottom>=8 && IsWindowVisible(player_) && !IsRectEmpty(&actual);
        if (usable) sourceClient_=client;
        if (completed && done.error && !waitingForGeometry && (!embedded_ || !usable)) {
            fail(L"Cannot position the private MPC-HC video window (Windows error "+std::to_wstring(done.error)+L").");
            return false;
        }
        RECT overlap{};
        const bool onRequestedMonitor=embedded_ || MonitorFromRect(&actual,MONITOR_DEFAULTTONULL)==MonitorFromRect(&bounds,MONITOR_DEFAULTTONEAREST) ||
                                      IntersectRect(&overlap,&actual,&bounds);
        // The status channel confirms native geometry, which can be clamped
        // by MPC's own minimum or monitor constraints.
        // A running graph keeps its real source even if a later move is refused.
        // MPC's post-open auto-zoom can run after it announces LOADED. Restore
        // a normal viewport once after it enters playback, then honor the
        // source extent it actually delivers. Tiles always use compositor fit.
        const bool correct=canCorrectOpenLayout_ && !compact && completed && !done.error && usable &&
            (state_.status==Status::playing || state_.status==Status::paused) &&
            (!EqualRect(&actual,&bounds) || client.right!=bounds.right-bounds.left || client.bottom!=bounds.bottom-bounds.top);
        const bool ready=completed && !waitingForGeometry && !correct && usable && onRequestedMonitor;
        const bool retry=completed && !ready && (!embedded_ || waitingForGeometry) && now-lastLayoutRequest_>=200;
        if (flags || changed || correct || retry) {
            if (changed || !observingLayout_) layoutStarted_=now;
            if (correct) canCorrectOpenLayout_=false;
            desiredBounds_=bounds;
            lastLayoutRequest_=now;
            layoutRevision_=channel().position(bounds,flags,cloakOwner_);
        }
        if (ready && !flags && !firstPresentation_) {
            stopObservingLayout();
        } else {
            observeNextLayout();
            if (!observingLayout_) return false;
            // observeNextLayout can record the next tick after this call sampled now.
            if (!embedded_ && now>=layoutStarted_+15000) {
                fail(L"The private MPC-HC video window did not finish resizing within 15 seconds.");
                return false;
            }
        }
        // During a live resize the last confirmed source can immediately be
        // fitted into the new destination, including a move into the library.
        // No thumbnail is published for an opening graph or unknown source.
        if (embedded_ || (ready && pendingEmbed_ && loaded_)) {
            if (!projectViewport(sourceClient_,republish)) return false;
            viewportMonitor_=MonitorFromWindow(video_,MONITOR_DEFAULTTONEAREST);
        }
        if (ready && pendingEmbed_ && loaded_) { embedded_=true; pendingEmbed_=false; }
        return ready && !flags;
    }
    static LRESULT CALLBACK privateOwnerProc(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
        if (msg==sourceLayoutCompleteMessage) {
            auto* self=static_cast<MpcBackend*>(GetPropW(w,dialogContext));
            if (self && (self->embedded_ || self->pendingEmbed_) && !self->shuttingDown_ && self->observingLayout_)
                observeLayout(w,0,0,0);
            return 0;
        }
        return DefWindowProcW(w,msg,wp,lp);
    }
    bool createPresentationOwner() {
        if (!ownFrame() || !IsWindow(video_)) { fail(L"The owned MPC-HC presentation window is unavailable."); return false; }
        RECT bounds{};
        if (!sourceBounds(bounds)) { fail(L"Cannot locate the native video destination."); return false; }
        // Only the process owning a window can request DWMWA_CLOAK. A popup
        // inherits its owner's cloak while remaining the root of its own
        // child/renderer tree.
        static const auto ownerClass=[]{
            WNDCLASSW cls{};cls.hInstance=GetModuleHandleW(nullptr);cls.lpfnWndProc=privateOwnerProc;
            cls.lpszClassName=L"MediaPlayer.PrivateMpcSourceOwner";
            return RegisterClassW(&cls);
        }();
        if (!ownerClass) { fail(windowsError(L"Cannot register the MPC-HC presentation owner")); return false; }
        cloakOwner_=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,MAKEINTATOM(ownerClass),nullptr,WS_POPUP,
            bounds.left,bounds.top,8,8,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if (!cloakOwner_) { fail(windowsError(L"Cannot create the presentation owner")); return false; }
        // Windows posts the private MPC UI thread's dialog notifications to
        // the shell thread even when playback is paused and its poll is idle.
        if (!SetPropW(cloakOwner_,dialogContext,this)) {
            const auto code=GetLastError();
            detachPresentationOwner();
            fail(windowsError(L"Cannot bind the MPC-HC presentation owner",code));
            return false;
        }
        dialogHook_.reset(SetWinEventHook(EVENT_OBJECT_SHOW,EVENT_OBJECT_SHOW,nullptr,showDialog,
            pid_,GetWindowThreadProcessId(player_,nullptr),WINEVENT_OUTOFCONTEXT));
        if (!dialogHook_) OutputDebugStringW(L"Cannot observe private MPC-HC settings dialogs.\n");
        locationHook_.reset(SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_LOCATIONCHANGE,nullptr,locationChanged,
            pid_,GetWindowThreadProcessId(player_,nullptr),WINEVENT_OUTOFCONTEXT));
        const BOOL cloak=TRUE;
        const auto cloakResult=DwmSetWindowAttribute(cloakOwner_,DWMWA_CLOAK,&cloak,sizeof(cloak));
        if (FAILED(cloakResult)) {
            detachPresentationOwner();
            return presentationResult(cloakResult,L"Cannot cloak the presentation owner");
        }
        ShowWindow(cloakOwner_,SW_SHOWNOACTIVATE);
        cloakDeadline_=GetTickCount64()+2500;
        return true;
    }
    bool retryFrameSetup(const wchar_t* operation, DWORD error) {
        if (!ownFrame() || error==ERROR_ACCESS_DENIED || GetTickCount64()>=cloakDeadline_) {
            if (error) fail(windowsError(operation,error));
            else fail(std::wstring(operation)+L" (the window did not accept the change).");
        }
        return false;
    }
    bool preparePictureFrame() {
        if (!ownFrame()) { fail(L"The owned MPC-HC picture window is unavailable."); return false; }
        // The external frame can finish initializing its menu after CONNECT.
        // Keep the same owned window and retry before submitting OPEN.
        if (GetMenu(player_)) {
            SetLastError(ERROR_SUCCESS);
            if (!SetMenu(player_,nullptr)) {
                const DWORD error=GetLastError();
                if (GetMenu(player_)) return retryFrameSetup(L"Cannot detach the MPC-HC source menu",error);
            }
        }
        SetLastError(ERROR_SUCCESS);
        const auto style=GetWindowLongPtrW(player_,GWL_STYLE);
        if (!style && GetLastError()!=ERROR_SUCCESS)
            return retryFrameSetup(L"Cannot read the MPC-HC source style",GetLastError());
        SetLastError(ERROR_SUCCESS);
        const auto extended=GetWindowLongPtrW(player_,GWL_EXSTYLE);
        if (!extended && GetLastError()!=ERROR_SUCCESS)
            return retryFrameSetup(L"Cannot read the MPC-HC extended source style",GetLastError());
        const auto presentation=(style & ~(WS_CHILD|WS_CAPTION|WS_THICKFRAME|WS_SYSMENU|
            WS_MINIMIZE|WS_MAXIMIZE|WS_MINIMIZEBOX|WS_MAXIMIZEBOX)) | WS_POPUP|WS_CLIPSIBLINGS|WS_CLIPCHILDREN;
        const auto presentationEx=(extended & ~(WS_EX_APPWINDOW|WS_EX_WINDOWEDGE|WS_EX_CLIENTEDGE)) |
                                  WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE;
        if (style!=presentation && !writeWindowStyle(player_,GWL_STYLE,presentation))
            return retryFrameSetup(L"Cannot set the MPC-HC source style",GetLastError());
        if (extended!=presentationEx && !writeWindowStyle(player_,GWL_EXSTYLE,presentationEx))
            return retryFrameSetup(L"Cannot set the MPC-HC extended source style",GetLastError());
        if (!writeWindowStyle(player_,GWLP_HWNDPARENT,reinterpret_cast<LONG_PTR>(cloakOwner_)) ||
            GetWindow(player_,GW_OWNER)!=cloakOwner_ || GetAncestor(player_,GA_ROOT)!=player_) {
            fail(L"Cannot give the MPC-HC popup its cloaked owner.");
            return false;
        }
        cloakDeadline_=GetTickCount64()+2500;
        return true;
    }
    bool confirmCloak() {
        if (!ownFrame() || GetWindow(player_,GW_OWNER)!=cloakOwner_ || GetAncestor(player_,GA_ROOT)!=player_) {
            fail(L"The MPC-HC presentation window changed while waiting for its cloak.");
            return false;
        }
        DWORD cloaked=0;
        if (!presentationResult(DwmGetWindowAttribute(player_,DWMWA_CLOAKED,&cloaked,sizeof(cloaked)),
                                L"Cannot check inherited MPC-HC picture source cloaking")) return false;
        if (!(cloaked&(DWM_CLOAKED_INHERITED|DWM_CLOAKED_APP))) {
            if (GetTickCount64()>=cloakDeadline_)
                fail(L"The MPC-HC popup did not inherit its owner's cloak within 2.5 seconds (flags "+
                     std::to_wstring(cloaked)+L").");
            return false;
        }
        cloakConfirmed_=true;
        alignSource(SWP_FRAMECHANGED|SWP_SHOWWINDOW);
        return state_.status!=Status::error;
    }
    void refreshInformation() {
        // The shipped MPC-HC also sends both track lists for GET_NOWPLAYING.
        updateStatus(GET_NOWPLAYING);
        updateStatus(GET_VOLUME);
        updateStatus(GET_MUTE);
    }
    void releaseHandles() noexcept {
        clearPresentation();
        detachPresentationOwner();
        statusChannel_.reset();
        if (process_) CloseHandle(process_);
        process_=nullptr;
        job_.reset();
        cancelSteps(); pictureClock_.reset();
        if (compositionReady_) CloseHandle(compositionReady_);
        compositionReady_=nullptr;
        compositionVisible_=false;
        pid_=0; player_=nullptr;
        embedded_=awaitingGraph_=pendingEmbed_=false;
    }
    struct CleanupOperations {
        MpcBackend& owner;
        std::uint64_t now() const { return GetTickCount64(); }
        owned_cleanup::WaitObservation probe() const {
            return observeProcess(owner.process_);
        }
        void requestClose() {
            owner.send(CLOSE_APP);
            if (owner.ownFrame()) PostMessageW(owner.player_,WM_CLOSE,0,0);
        }
        owned_cleanup::TerminationObservation terminate() const {
            const BOOL accepted=owner.job_?TerminateJobObject(owner.job_.get(),0):TerminateProcess(owner.process_,0);
            return {accepted!=FALSE,accepted?0:GetLastError()};
        }
        owned_cleanup::WaitObservation serviceSynchronousMessages(std::uint32_t milliseconds) const {
            const DWORD status=MsgWaitForMultipleObjects(1,&owner.process_,FALSE,milliseconds,QS_SENDMESSAGE);
            if (status==WAIT_FAILED) return {owned_cleanup::WaitState::failed,GetLastError()};
            if (status==WAIT_OBJECT_0) return {owned_cleanup::WaitState::signaled,0};
            if (status!=WAIT_TIMEOUT && status!=WAIT_OBJECT_0+1) return {owned_cleanup::WaitState::failed,ERROR_INVALID_DATA};
            // Dispatch only nonqueued synchronous notifications. Do not run arbitrary
            // posted UI commands while a backend is being torn down.
            MSG message{};
            PeekMessageW(&message,nullptr,WM_NULL,WM_NULL,PM_NOREMOVE);
            return {owned_cleanup::WaitState::pending,0};
        }
        void releaseOwnership() { owner.releaseHandles(); }
    };
public:
    void observePictures(mpc_picture::Mapping& observer) const {
        if (pid_ && pictureClock_.get()) observer.attach(pid_,false,pictureSession_);
        else observer.reset();
    }
    MpcBackend(std::filesystem::path runtime,std::filesystem::path config)
        :runtime_(std::move(runtime)),config_(std::move(config)),executable_(runtime_/L"mpc-hc64.exe") {}
    ~MpcBackend() override {
        if (!ffi::guardVoid("MpcBackend::~MpcBackend", [this] { shutdown(); })) {
            OutputDebugStringW(L"MPC-HC needed final termination after a cleanup exception.\n");
        }
        // Explicit shutdown retains an unconfirmed process for retry. A
        // destructor has no next poll, so retire the exact child and detach
        // callbacks before this object and its status channel are destroyed.
        shuttingDown_=true;
        if (statusChannel_) statusChannel_->stop();
        if (job_) {
            TerminateJobObject(job_.get(),ERROR_PROCESS_ABORTED);
            job_.reset();
        }
        if (process_ && WaitForSingleObject(process_,0)!=WAIT_OBJECT_0)
            TerminateProcess(process_,ERROR_PROCESS_ABORTED);
        releaseHandles();
    }
    const wchar_t* id() const override { return L"mpc"; }
    const wchar_t* name() const override { return L"MPC-HC · LAV + MPC Video Renderer"; }
    Capabilities capabilities() const override { return {false,false,true,true,true,true}; }
    DWORD ownedProcessId() const override { return pid_; }

    bool open(const std::wstring& path,HWND video,HWND controller,std::wstring& error) override {
        error.clear();
        if (shuttingDown_) { error=L"The playback engine is shutting down."; return false; }
        if (path.empty() || path.find(L'\0')!=std::wstring::npos || !IsWindow(video) || !IsWindow(controller)) {
            error=L"A media path and valid native video/controller windows are required."; return false;
        }
        // WM_COPYDATA metadata has no media-item identifier. The normal
        // controller already creates one backend per open. Give direct
        // callers the same endpoint isolation on a subsequent open.
        if (process_ && !state_.path.empty()) {
            shutdown();
            if (process_) { error=state_.error; return false; }
        }
        video_=video; controller_=controller;
        state_.path=path;
        state_.title=std::filesystem::path(path).filename().wstring();
        state_.position=state_.duration=0;
        state_.status=Status::opening;
        state_.error.clear();
        audio_.clear(); subtitles_.clear(); loaded_=false;
        cloakConfirmed_=openDeliveryUnconfirmed_=false;
        firstLoadPending_=true;
        appliedRate_.reset();
        rateRetryAt_=0;
        openingPlayMode_.reset();
        opened_=GetTickCount64();
        startLoadedGraphAt_=seekPositionDue_=0;
        awaitingGraph_=pendingEmbed_=false;
        pendingOpen_=true;
        if (!launch(error)) { fail(error); return false; }
        return true;
    }
    Snapshot poll() override {
        if (shuttingDown_) return state_;
        ULONGLONG now=GetTickCount64();
        if (process_) {
            const auto observed=observeProcess(process_);
            if (observed.state==owned_cleanup::WaitState::failed) {
                fail(L"Cannot verify the owned MPC-HC process (Windows error "+std::to_wstring(observed.error)+L").",MEDIA_ORIGIN(workerTransport).with(diagnostic::Code::win32,observed.error));
                return state_; // Preserve ownership; the controller will request cleanup.
            }
            if (observed.state==owned_cleanup::WaitState::signaled) {
                if (state_.status!=Status::error) {
                    DWORD code{};
                    const auto origin=MEDIA_ORIGIN(workerExit);
                    fail(L"The owned MPC-HC playback process exited.",GetExitCodeProcess(process_,&code)
                        ? origin.with(diagnostic::Code::processExit,code) : origin);
                }
                releaseHandles();
                return state_;
            }
        }
        if (state_.status==Status::error) return state_;
        if (!player_ && process_ && now-started_>15000) { fail(L"MPC-HC did not connect within 15 seconds.",MEDIA_ORIGIN(workerTimeout)); return state_; }
        if ((firstLoadPending_ || state_.status==Status::opening) && opened_ && now-opened_>45000) {
            fail(openDeliveryUnconfirmed_ ? L"MPC-HC did not confirm the initial open command or load a graph within 45 seconds." :
                 L"MPC-HC did not load the media within 45 seconds.");
            return state_;
        }
        if (loaded_ && state_.status==Status::opening && startLoadedGraphAt_ && now>=startLoadedGraphAt_) {
            // A loaded graph can stay at zero without an initial PLAYMODE.
            // OPEN starts playback; only a real graph notification changes our state.
            startLoadedGraphAt_=0;
            setTransport(true);
        }
        // Control commands are issued outside MPC's synchronous reply handler.
        if (player_ && pendingOpen_) {
            if (!cloakOwner_ && !createPresentationOwner()) return state_;
            if (!cloakConfirmed_ && GetWindow(player_,GW_OWNER)!=cloakOwner_ && !preparePictureFrame()) return state_;
            if (!cloakConfirmed_ && !confirmCloak()) return state_;
            if (!alignSource()) return state_;
            if (!compositionReady_ && ownFrame())
                compositionReady_=mpc_composition::handOff(video_,player_,process_);
            pendingOpen_=false;
            awaitingGraph_=true;
            // MPC can post the graph open before its synchronous handler returns.
            // A timed-out send is inconclusive. Wait for LOADED or an explicit
            // error, and never send a second OPEN for the same private player.
            if (!send(OPEN,state_.path) && firstLoadPending_ && state_.status!=Status::error)
                openDeliveryUnconfirmed_=true;
            if (state_.status==Status::error) return state_;
        }
        if (compositionReady_ && embedded_) {
            const bool ready=WaitForSingleObject(compositionReady_,0)==WAIT_OBJECT_0;
            if (ready!=compositionVisible_) {
                compositionVisible_=ready;
                if (!projectViewport(sourceClient_,true)) return state_;
            }
        }
        if (viewportSchedule_.shouldCheckMoveLoop(now)) {
            GUITHREADINFO gui{};
            gui.cbSize=sizeof(gui);
            const DWORD thread=GetWindowThreadProcessId(controller_,nullptr);
            if (thread && GetGUIThreadInfo(thread,&gui) && !(gui.flags & GUI_INMOVESIZE))
                presentationGeometryChanged(true);
        }
        const bool refreshPosition=player_ && loaded_ && now-lastPosition_>=300;
        if (pendingEmbed_ || (embedded_ && refreshPosition && !observingLayout_ && !viewportSchedule_.holdingSource())) {
            alignSource();
            if (state_.status==Status::error) return state_;
        }
        if (player_ && pendingConfiguration_) {
            pendingConfiguration_=false;
            updateStatus(SET_VOLUME,std::to_wstring(desiredVolume_));
            updateStatus(SET_MUTE,desiredMute_?L"1":L"0");
        }
        applyPlayingRate();
        if (player_ && pendingInformation_) { pendingInformation_=false; refreshInformation(); }
        if (player_ && pendingSettings_) { pendingSettings_=false; command(815); }
        const bool seekRefresh=seekPositionDue_ && now>=seekPositionDue_;
        if (seekRefresh) seekPositionDue_=0;
        if (refreshPosition || (seekRefresh && player_ && loaded_ && state_.status==Status::playing)) {
            if (refreshPosition) lastPosition_=now;
            updateStatus(GET_POSITION);
        }
        if (player_ && now-lastAudioState_>=1800) {
            lastAudioState_=now; updateStatus(GET_VOLUME); updateStatus(GET_MUTE);
        }
        serviceSteps(now);
        Snapshot snapshot=state_;
        if (steppedPicture_ && snapshot.status==Status::paused) snapshot.position=double(*steppedPicture_)/10000000.;
        return snapshot;
    }
    bool copyData(HWND sender,const COPYDATASTRUCT& data) override {
        DWORD processId=0;
        GetWindowThreadProcessId(sender,&processId);
        if (sender && sender==cloakOwner_ && processId==GetCurrentProcessId() &&
            data.dwData==layoutWake && !data.cbData && !data.lpData) return !shuttingDown_;
        if (!pid_ || processId!=pid_ || !process_ || WaitForSingleObject(process_,0)!=WAIT_TIMEOUT) return false;
        if (data.dwData==mpc_tracks::reply || data.dwData==mpc_tracks::unavailableReply) {
            if (!pendingTracks_ || !loaded_ || !ownFrame() || sender!=trackSource_ || !IsChild(player_,sender)) return false;
            mpc_tracks::ReplyHeader answer{};
            if (!mpc_tracks::readReplyHeader(data.dwData,data.lpData,data.cbData,trackSerial_,answer)) return false;
            if (data.dwData==mpc_tracks::unavailableReply) {
                pendingTracks_->set_value(NavigationChoices::unavailable());
                pendingTracks_.reset();
                return true;
            }
            NavigationChoices choices;
            const auto* bytes=static_cast<const std::byte*>(data.lpData);
            for (unsigned i=0;i<answer.count;++i) {
                mpc_tracks::Entry entry{};
                std::memcpy(&entry,bytes+mpc_tracks::bytesFor(i),sizeof(entry));
                const auto end=std::find(std::begin(entry.name),std::end(entry.name),L'\0');
                if (end==std::end(entry.name)) return false;
                choices.videoTracks.push_back({int(mpc_tracks::firstCommand+i),{entry.name,end},entry.selected!=0});
            }
            confirmedVideoTracks_=choices.videoTracks;
            pendingTracks_->set_value(std::move(choices)); pendingTracks_.reset();
            return true;
        }
        if (data.dwData>(std::numeric_limits<DWORD>::max)() ||
            !data.lpData || data.cbData<sizeof(wchar_t) || data.cbData>maximumCopyDataBytes ||
            data.cbData%sizeof(wchar_t)!=0) return false;
        const ULONG_PTR message=data.dwData;
        if ((message!=CONNECT || player_) && sender!=player_) return false;
        std::wstring payload(data.cbData/sizeof(wchar_t),L'\0');
        std::memcpy(payload.data(),data.lpData,data.cbData);
        while (!payload.empty() && payload.back()==L'\0') payload.pop_back();
        if (shuttingDown_ || state_.status==Status::error) {
            // Late graph and play-mode notices cannot revive a failed session.
            if (message==DISCONNECT) player_=nullptr;
            return true;
        }
        switch (message) {
        case CONNECT:
            player_=sender;
            break;
        case STATE:
            if (payload==L"0" || payload==L"3" || payload==L"5") {
                clearVideoTracks();
                cancelSteps();
                loaded_=false;
                if (payload==L"5" && !firstLoadPending_) pendingOpen_=awaitingGraph_=false;
                if (pendingEmbed_ || embedded_) { pendingEmbed_=false; clearPresentation(); }
                if (payload==L"0" && !pendingOpen_ && !awaitingGraph_) state_.status=Status::stopped;
            }
            else if (payload==L"1") {
                clearVideoTracks();
                if (!firstLoadPending_) opened_=GetTickCount64();
                if (pendingEmbed_ || embedded_) { pendingEmbed_=false; clearPresentation(); }
                if (cloakOwner_ && !pendingOpen_) awaitingGraph_=true;
                state_.status=Status::opening; state_.error.clear();
            }
            else if (payload==L"2") {
                if (firstLoadPending_ && pendingOpen_) break;
                firstLoadPending_=false;
                openDeliveryUnconfirmed_=false;
                if (openingPlayMode_) {state_.status=*openingPlayMode_;openingPlayMode_.reset();}
                if (state_.status==Status::opening) startLoadedGraphAt_=GetTickCount64()+500;
                else opened_=startLoadedGraphAt_=0;
                loaded_=true; pendingInformation_=pendingConfiguration_=true;
                if (awaitingGraph_) {
                    awaitingGraph_=false;
                    pendingEmbed_=true;
                    canCorrectOpenLayout_=true;
                    if (compositionReady_ && pictureClock_.get()) firstPresentation_=GetTickCount64();
                    // MPC may choose a new native size when the file opens.
                    // Send one post-load viewport request before publishing.
                    layoutRevision_=0;
                }
            }
            else if (payload==L"4") fail(L"MPC-HC could not open this media. Check the file path and decoder support.");
            break;
        case PLAYMODE:
            if (state_.status==Status::error) break; // Closing a failed graph can still emit PS_STOP/PS_PAUSE.
            if (firstLoadPending_) {
                if (!pendingOpen_ && (payload==L"0" || payload==L"1"))
                    openingPlayMode_=payload==L"0"?Status::playing:Status::paused;
                break;
            }
            if (payload==L"0" || payload==L"1") opened_=startLoadedGraphAt_=0;
            if (payload==L"0") state_.status=Status::playing;
            else if (payload==L"1") {
                if (state_.status!=Status::paused) {
                    // Publish the stopped native clock once before the shell
                    // goes idle. An earlier playing-position reply can be in flight.
                    if (statusChannel_) statusChannel_->invalidatePosition();
                    lastPosition_=0;
                }
                state_.status=Status::paused;
            }
            else if (state_.status!=Status::ended) {
                state_.status=Status::stopped;
                appliedRate_.reset();
                rateRetryAt_=0;
            }
            break;
        case NOWPLAYING: {
            auto items=fields(payload);
            if (items.size()>=5) {
                if (!items[0].empty()) state_.title=items[0];
                state_.duration=std::max(0.0,number(items[4]));
            }
            break;
        }
        case AUDIOTRACKS: audio_=tracks(payload,false); break;
        case SUBTITLETRACKS: subtitles_=tracks(payload,true); break;
        case CURRENT_AUDIO: case CURRENT_SUBTITLE: {
            const auto index=number(payload);
            auto& tracks=message==CURRENT_AUDIO ? audio_ : subtitles_;
            if (index>=double((std::numeric_limits<int>::min)()) && index<=double((std::numeric_limits<int>::max)()))
                for (auto& track:tracks) track.selected=track.id==static_cast<int>(index);
            break;
        }
        case POSITION:
            if (!dispatchingSeek_ && (!statusChannel_ || statusChannel_->currentPosition()))
                state_.position=std::max(0.0,number(payload));
            break;
        case SEEKED:
            if (statusChannel_ && statusChannel_->scrubbing()) break;
            if (statusChannel_) statusChannel_->invalidatePosition();
            state_.position=std::max(0.0,number(payload));
            // SEEKED reports the exact landing position, often just before
            // the graph runs again. Refresh once after it can advance. The
            // 250 ms UI tick and 300 ms regular poll can otherwise miss the
            // first half second after a high-rate seek.
            if (state_.status==Status::playing && desiredRate_>1.)
                seekPositionDue_=GetTickCount64()+100;
            break;
        case CURRENT_VOLUME: state_.volume=static_cast<int>(std::clamp(number(payload),0.,100.)); break;
        case CURRENT_MUTE: state_.muted=payload==L"1"; break;
        case ENDSTREAM: cancelSteps(); state_.status=Status::ended; state_.position=state_.duration; break;
        case DISCONNECT:
            player_=nullptr; loaded_=false;
            if (!shuttingDown_) fail(L"The MPC-HC playback process disconnected.");
            break;
        default: break;
        }
        return true;
    }
    void play() override {
        if (shuttingDown_) return;
        alignClockAfterStepping();
        setTransport(true);
    }
    void pause() override { cancelSteps(false); setTransport(false); }
    void stop() override { viewportSchedule_.releaseSource(); cancelSteps(); if (!shuttingDown_) send(STOP); }
    bool scrub(double seconds,bool) override {
        if (!loaded_ || shuttingDown_ || !std::isfinite(seconds)) return false;
        cancelSteps();
        seconds=std::max(0.,seconds);
        if (state_.duration>0) seconds=std::min(seconds,state_.duration);
        return channel().scrub(decimal(seconds));
    }
    void seek(double seconds) override {
        if (!std::isfinite(seconds) || shuttingDown_) return;
        cancelSteps();
        seconds=std::max(0.0,seconds);
        if (state_.duration>0) seconds=std::min(seconds,state_.duration);
        // An older getter can synchronously send its reply while this
        // thread is entering the new seek. Accept MPC's tagged SEEKED and
        // the next fresh getter; never display that pre-seek clock.
        if (statusChannel_) statusChannel_->invalidatePosition();
        const auto payload=decimal(seconds);
        dispatchingSeek_=true;
        send(SET_POSITION,payload);
        dispatchingSeek_=false;
    }
    void volume(int value) override {
        desiredVolume_=audio_reference::percent(value);
        if (!player_) state_.volume=desiredVolume_;
        if (loaded_ && !shuttingDown_) { updateStatus(SET_VOLUME,std::to_wstring(desiredVolume_)); updateStatus(GET_VOLUME); }
    }
    void mute(bool value) override {
        desiredMute_=value;
        if (!player_) state_.muted=value;
        if (loaded_ && !shuttingDown_) { updateStatus(SET_MUTE,value?L"1":L"0"); updateStatus(GET_MUTE); }
    }
    void rate(double value) override {
        if (!std::isfinite(value) || value<0.25 || value>4 || shuttingDown_) return;
        if (value!=desiredRate_) rateRetryAt_=0;
        desiredRate_=state_.rate=value;
        if (!loaded_) return;
        // MPC's SETSPEED starts a paused graph. Apply the selected rate on Play.
        if (state_.status==Status::paused) cancelSteps(false);
        else applyPlayingRate();
    }
    std::shared_future<NavigationChoices> requestNavigation() override {
        if (!loaded_ || !ownFrame() || shuttingDown_) {clearVideoTracks();return {};}
        const HWND renderer=rendererWindow();
        const UINT query=mpc_tracks::queryMessage();
        if (renderer!=trackSource_) clearVideoTracks();
        if (!renderer || !query) return {};
        const auto now=GetTickCount64();
        if (pendingTracks_) {
            if (now-trackQueryTime_<1500) return trackReadback_;
            pendingTracks_->set_value(NavigationChoices::unavailable());pendingTracks_.reset();
        }
        trackQueryTime_=now;
        trackSource_=renderer;
        if (!++trackSerial_) ++trackSerial_;
        auto result=trackReadback_=pendingTracks_.emplace().get_future().share();
        if (!PostMessageW(renderer,query,reinterpret_cast<WPARAM>(controller_),trackSerial_)) clearVideoTracks();
        return result;
    }
    bool selectNavigation(NavigationKind kind,int id,int title) override {
        if (kind!=NavigationKind::videoTrack || title!=-1 || !loaded_ || shuttingDown_ || !ownFrame() ||
            !trackSource_ || !IsChild(player_,trackSource_)) return false;
        const auto found=std::find_if(confirmedVideoTracks_.begin(),confirmedVideoTracks_.end(),
            [id](const Track& row){return row.id==id;});
        return found!=confirmedVideoTracks_.end() && PostMessageW(player_,WM_COMMAND,static_cast<WPARAM>(id),0);
    }
    std::vector<Track> audioTracks() override { return audio_; }
    std::vector<Track> subtitleTracks() override { return subtitles_; }
    void audioTrack(int id) override {
        if (loaded_ && !shuttingDown_) { updateStatus(SET_AUDIO,std::to_wstring(id)); updateStatus(GET_AUDIO); }
    }
    void subtitleTrack(int id) override {
        if (loaded_ && !shuttingDown_) {
            if (viewportSchedule_.holdingSource()) presentationGeometryChanged(true);
            updateStatus(SET_SUBTITLE,std::to_wstring(id)); updateStatus(GET_SUBTITLES);
        }
    }
    void resize(int,int) override {
        if (embedded_) {
            const RECT before=viewport_;
            if (!projectViewport(sourceClient_)) return;
            const auto monitor=MonitorFromWindow(video_,MONITOR_DEFAULTTONEAREST);
            if (!EqualRect(&before,&viewport_) || monitor!=viewportMonitor_) {
                viewportMonitor_=monitor;
                presentationGeometryChanged();
            }
        } else if (cloakOwner_ && (pendingOpen_ || pendingEmbed_)) alignSource();
    }
    void beginPresentationResize() override {
        // Keep an already fitted live source stable during the entire border gesture,
        // including pauses and reversals. DWM still receives each destination in resize().
        if (!embedded_ || shuttingDown_ || !ownFrame() || !statusChannel_) return;
        const auto applied=statusChannel_->completedLayout();
        if (!layoutRevision_ || applied.revision!=layoutRevision_ || applied.error) return;
        const HWND renderer=rendererWindow();
        const auto aspect=renderer?reinterpret_cast<ULONG_PTR>(GetPropW(renderer,mpc_picture::fittedAspectProperty)):0;
        RECT rendererClient{},frameClient{};
        if (!LOWORD(aspect) || !HIWORD(aspect) || !GetClientRect(renderer,&rendererClient) ||
            !GetClientRect(player_,&frameClient) || IsRectEmpty(&frameClient) ||
            !EqualRect(&frameClient,&rendererClient) || !EqualRect(&frameClient,&sourceClient_)) return;
        const RECT fit=fitSource(frameClient,{0,0,LOWORD(aspect),HIWORD(aspect)});
        if (frameClient.right-(fit.right-fit.left)<=1 && frameClient.bottom-(fit.bottom-fit.top)<=1)
            viewportSchedule_.holdSource(GetTickCount64());
    }
    void presentationGeometryChanged(bool finalMove=false) override {
        if (!embedded_ || shuttingDown_) return;
        // WINDOWPOS flags describe a request. Only accepted physical geometry
        // changes should restart the decoder timer; a Snap drop always gets
        // its own final compositor publication, even at the same coordinates.
        MpcViewportGeometry geometry{{},{},GetDpiForWindow(controller_),MonitorFromWindow(video_,MONITOR_DEFAULTTONEAREST)};
        if (GetClientRect(controller_,&geometry.ownerScreen) && !IsRectEmpty(&geometry.ownerScreen) &&
            mapRect(controller_,HWND_DESKTOP,geometry.ownerScreen) && GetClientRect(video_,&geometry.videoClient) &&
            mapRect(video_,controller_,geometry.videoClient)) {
            if (viewportSchedule_.notify(geometry,finalMove,GetTickCount64())) observeNextLayout();
        } else if (finalMove) {
            viewportSchedule_.releaseSource();
            observeNextLayout();
        }
    }
    void settings(HWND owner) override {
        if (shuttingDown_) return;
        if (player_) { command(815); return; }
        controller_=owner;
        std::wstring error;
        pendingSettings_=true;
        if (!IsWindow(controller_) || !launch(error)) {
            pendingSettings_=false;
            fail(error.empty()?L"A controller window is required to open MPC-HC settings.":error);
        }
    }
    void nextFrame() override {
        if (statusChannel_ && !statusChannel_->finishScrub()) return;
        if (!ownFrame() || shuttingDown_ || (state_.status!=Status::paused && state_.status!=Status::playing)) return;
        auto clock=pictureClock_.get();
        if (!clock || InterlockedCompareExchange64(&clock->picture,0,0)==mpc_picture::unknown) {command(891);return;}
        if (queuedSteps_==UINT_MAX) return;
        if (++queuedSteps_==1) {
            stepDeadline_=GetTickCount64()+2500;
            if (state_.status==Status::playing) send(PAUSE);
        }
        serviceSteps(GetTickCount64());
    }
    bool frameStepPending() const override { return queuedSteps_!=0; }
    void chapter(int direction) override { cancelSteps(); command(direction<0?921:922); }
    void audioDelay(long long microseconds) override { if (!shuttingDown_) send(AUDIO_DELAY,std::to_wstring(microseconds/1000)); }
    void subtitleDelay(long long microseconds) override { if (!shuttingDown_) send(SUBTITLE_DELAY,std::to_wstring(microseconds/1000)); }
    timing::Outcome setTimingDelay(timing::Target target,std::int64_t microseconds) override {
        if (!timing::validTarget(target)) return timing::Outcome::unknownCommand;
        if (!timing::validMicroseconds(microseconds)) return timing::Outcome::invalidArgument;
        if (shuttingDown_ || !loaded_ ||
            (state_.status!=Status::playing && state_.status!=Status::paused))
            return timing::Outcome::unavailable;
        // MPC-HC acknowledges transport only. A missing Audio Switcher/subtitle
        // renderer can reject the operation without a corresponding API reply.
        return send(target==timing::Target::audio?AUDIO_DELAY:SUBTITLE_DELAY,
                    std::to_wstring(microseconds/1000))
            ? timing::Outcome::submitted : timing::Outcome::failed;
    }
    void shutdown() override { clearVideoTracks(); cancelSteps();
        shuttingDown_=true;
        clearPresentation();
        if (statusChannel_) statusChannel_->stop();
        // Seed a non-stopped state before native IPC can synchronously reenter.
        state_.status=Status::error;
        if (state_.error.empty()) state_.error=L"MPC-HC is finishing cleanup.";
        pendingOpen_=pendingInformation_=pendingConfiguration_=pendingSettings_=loaded_=false;
        awaitingGraph_=pendingEmbed_=false;
        if (process_) {
            CleanupOperations operations{*this};
            const auto result=owned_cleanup::step(cleanup_,operations);
            if (!result.exitConfirmed) {
                // A timeout or failed wait/termination is not proof of process exit.
                // Keep the exact process/job/PID reachable for a bounded later retry;
                // the controller refuses replacement until poll reports stopped.
                state_.status=Status::error;
                if (result.reason==owned_cleanup::Reason::waitFailed)
                    state_.error=L"MPC-HC cleanup could not verify process exit (Windows error "+std::to_wstring(result.error)+L").";
                else if (result.reason==owned_cleanup::Reason::terminationFailed)
                    state_.error=L"MPC-HC cleanup is waiting after termination failed (Windows error "+std::to_wstring(result.error)+L").";
                else state_.error=L"MPC-HC is still finishing cleanup. The playback process remains owned.";
                return;
            }
        } else {
            releaseHandles();
        }
        state_.status=Status::stopped;
        state_.position=0;
        state_.error.clear();
        // Permit explicitly reusing this backend after shutdown.
        shuttingDown_=false;
    }
};
}
std::unique_ptr<Backend> makeMpc(const std::filesystem::path& runtime,const std::filesystem::path& config) {
    return std::make_unique<MpcBackend>(runtime,config);
}
void mpc_picture::observe(const Backend* backend,Mapping& observer) {
    if (const auto* mpc=dynamic_cast<const MpcBackend*>(backend)) mpc->observePictures(observer);
    else observer.reset();
}
}

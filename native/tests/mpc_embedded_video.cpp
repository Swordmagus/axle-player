#include "mpc_backend.h"
#include "mpc_picture_clock.h"
#include <dshow.h>
#include <dwmapi.h>
#include <wrl/client.h>

#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>

using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

namespace {
constexpr int mfcFirstPane = 0xe900;

struct Host { media::Backend* player = nullptr; HWND frame = nullptr; };
LRESULT CALLBACK hostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* host = reinterpret_cast<Host*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_COPYDATA && host && host->player && lp) {
        auto& data = *reinterpret_cast<COPYDATASTRUCT*>(lp);
        auto sender = reinterpret_cast<HWND>(wp);
        const bool accepted = host->player->copyData(sender, data);
        if (accepted && data.dwData == 0x50000000) host->frame = sender;
        return accepted;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

void pump(media::Backend& player, std::chrono::milliseconds duration) {
    const auto end = std::chrono::steady_clock::now() + duration;
    do {
        MSG msg;
        while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        const auto state = player.poll();
        if (state.status == media::Status::error) {
            std::wcerr << state.error << '\n';
            return;
        }
        MsgWaitForMultipleObjects(0,nullptr,FALSE,15,QS_ALLINPUT);
    } while (std::chrono::steady_clock::now() < end);
}

struct Graph {
    int drawn=-1, ownedGraphs=0, filterCount=0;
    HRESULT result=E_PENDING;
    long width=0,height=0,destWidth=0,destHeight=0;
};
Graph graphObservation(DWORD pid) {
    Graph result;
    ComPtr<IRunningObjectTable> rot;
    ComPtr<IEnumMoniker> names;
    ComPtr<IBindCtx> context;
    if (FAILED(GetRunningObjectTable(0,&rot)) || FAILED(rot->EnumRunning(&names)) ||
        FAILED(CreateBindCtx(0,&context))) return result;
    wchar_t suffix[64];
    swprintf_s(suffix,L" pid %08x (MPC-HC)",static_cast<unsigned>(pid));
    ComPtr<IMoniker> moniker;
    while (names->Next(1,moniker.ReleaseAndGetAddressOf(),nullptr) == S_OK) {
        LPOLESTR display = nullptr;
        if (FAILED(moniker->GetDisplayName(context.Get(),nullptr,&display)) || !display) continue;
        const std::wstring name(display);
        CoTaskMemFree(display);
        if (!name.starts_with(L"!FilterGraph ") || !name.ends_with(suffix)) continue;
        ++result.ownedGraphs;
        ComPtr<IUnknown> registered;
        if (FAILED(result.result=rot->GetObject(moniker.Get(),&registered))) continue;
        ComPtr<IBasicVideo> video;
        if (SUCCEEDED(registered->QueryInterface(IID_IBasicVideo,reinterpret_cast<void**>(video.GetAddressOf())))) {
            video->GetVideoSize(&result.width,&result.height);
            long x=0,y=0;
            video->GetDestinationPosition(&x,&y,&result.destWidth,&result.destHeight);
        }
        // These are stock, marshalled automation interfaces. IFilterGraph has no
        // registered proxy on a normal Windows installation.
        ComPtr<IQualProp> graphQuality;
        if (SUCCEEDED(registered->QueryInterface(IID_IQualProp,reinterpret_cast<void**>(graphQuality.GetAddressOf()))))
            graphQuality->get_FramesDrawn(&result.drawn);
        ComPtr<IMediaControl> control;
        ComPtr<IDispatch> collection;
        ComPtr<IAMCollection> filters;
        if (FAILED(result.result=registered->QueryInterface(IID_IMediaControl,reinterpret_cast<void**>(control.GetAddressOf()))) ||
            FAILED(result.result=control->get_FilterCollection(&collection)) ||
            FAILED(result.result=collection->QueryInterface(IID_IAMCollection,reinterpret_cast<void**>(filters.GetAddressOf()))))
            continue;
        long count=0;
        if (FAILED(result.result=filters->get_Count(&count))) continue;
        result.filterCount=static_cast<int>(count);
        for (long i=0;i<count;++i) {
            ComPtr<IUnknown> item,filter;
            ComPtr<IFilterInfo> info;
            if (FAILED(filters->Item(i,&item)) ||
                FAILED(item->QueryInterface(IID_IFilterInfo,reinterpret_cast<void**>(info.GetAddressOf())))) continue;
            BSTR label=nullptr;
            if (FAILED(info->get_Name(&label)) || !label) continue;
            const bool renderer=std::wstring(label).find(L"MPC Video Renderer")!=std::wstring::npos;
            SysFreeString(label);
            if (!renderer || FAILED(info->get_Filter(&filter))) continue;
            ComPtr<IQualProp> quality;
            if (SUCCEEDED(result.result=filter->QueryInterface(IID_IQualProp,reinterpret_cast<void**>(quality.GetAddressOf()))))
                result.result=quality->get_FramesDrawn(&result.drawn);
        }
    }
    return result;
}

struct Surface {
    int hostWidth=0,hostHeight=0,paneWidth=0,paneHeight=0,rendererWidth=0,rendererHeight=0;
    RECT hostBounds{},frameBounds{},frameClient{},paneBounds{};
    bool cloakedSource=false,iconic=false,visible=false,alignedSource=false,fittedSource=false,rendererHookOnMpc=false;
    HWND source=nullptr,sourceRoot=nullptr,anchor=nullptr;
    DWORD sourcePid=0,anchorPid=0,sourceCloak=0,anchorCloak=0,hostPid=0;
    HRESULT sourceCloakResult=E_HANDLE,anchorCloakResult=E_HANDLE;
    Graph graph;
};
Surface observe(const Host& host, HWND video, DWORD pid) {
    Surface s;
    HWND pane = host.frame ? GetDlgItem(host.frame,mfcFirstPane) : nullptr;
    HWND renderer = pane ? FindWindowExW(pane,nullptr,L"VRWindow",nullptr) : nullptr;
    DWORD rendererPid=0;
    if (renderer) GetWindowThreadProcessId(renderer,&rendererPid);
    RECT h{},v{},r{};
    GetWindowRect(video,&h);
    if (pane) GetWindowRect(pane,&v);
    if (renderer) GetWindowRect(renderer,&r);
    s.hostBounds=h; s.paneBounds=v;
    if (host.frame) {
        GetWindowRect(host.frame,&s.frameBounds);
        GetClientRect(host.frame,&s.frameClient);
    }
    s.hostWidth=h.right-h.left; s.hostHeight=h.bottom-h.top;
    s.paneWidth=v.right-v.left; s.paneHeight=v.bottom-v.top;
    s.rendererWidth=r.right-r.left; s.rendererHeight=r.bottom-r.top;
    s.source=host.frame;
    s.sourceRoot=host.frame?GetAncestor(host.frame,GA_ROOT):nullptr;
    s.anchor=host.frame?GetWindow(host.frame,GW_OWNER):nullptr;
    s.hostPid=GetCurrentProcessId();
    if (s.source) {
        GetWindowThreadProcessId(s.source,&s.sourcePid);
        s.sourceCloakResult=DwmGetWindowAttribute(s.source,DWMWA_CLOAKED,&s.sourceCloak,sizeof(s.sourceCloak));
    }
    if (s.anchor) {
        GetWindowThreadProcessId(s.anchor,&s.anchorPid);
        s.anchorCloakResult=DwmGetWindowAttribute(s.anchor,DWMWA_CLOAKED,&s.anchorCloak,sizeof(s.anchorCloak));
    }
    s.cloakedSource=s.source && s.source==s.sourceRoot && s.sourcePid==pid && s.anchor && s.anchor!=s.source &&
        s.anchorPid==s.hostPid && SUCCEEDED(s.sourceCloakResult) && (s.sourceCloak & (DWM_CLOAKED_APP|DWM_CLOAKED_INHERITED)) &&
        SUCCEEDED(s.anchorCloakResult) && (s.anchorCloak & DWM_CLOAKED_APP);
    s.iconic=host.frame && IsIconic(host.frame);
    s.visible=renderer && rendererPid==pid && IsWindowVisible(renderer);
    MONITORINFO monitor{sizeof(MONITORINFO),{},{},0};
    s.alignedSource=renderer && GetMonitorInfoW(MonitorFromWindow(video,MONITOR_DEFAULTTONEAREST),&monitor) &&
        s.frameBounds.left==monitor.rcMonitor.left && s.frameBounds.top==monitor.rcMonitor.top &&
        EqualRect(&r,&v) && EqualRect(&v,&s.frameBounds) && !IsRectEmpty(&r);
    // A verified uncropped source can remain at its higher native resolution
    // across a contraction. The destination still has to match the host aspect.
    const auto ratio=renderer?reinterpret_cast<ULONG_PTR>(GetPropW(renderer,media::mpc_picture::fittedAspectProperty)):0;
    if (s.alignedSource && LOWORD(ratio) && HIWORD(ratio)) {
        const auto sameAspect=[&](int w,int h){return w>0 && h>0 && std::abs(w-MulDiv(h,LOWORD(ratio),HIWORD(ratio)))<=1;};
        s.fittedSource=sameAspect(s.rendererWidth,s.rendererHeight) && sameAspect(s.hostWidth,s.hostHeight) &&
            s.rendererWidth>=s.hostWidth && s.rendererHeight>=s.hostHeight;
    }
    s.rendererHookOnMpc=host.frame && GetPropW(host.frame,L"OldParentWndProc");
    s.graph=graphObservation(pid);
    return s;
}

void report(const char* phase, const Surface& s, int priorDrawn) {
    std::cout << "{\"phase\":\"" << phase << "\",\"cloakedSource\":" << s.cloakedSource << ",\"iconic\":" << s.iconic
      << ",\"sourceHwnd\":" << reinterpret_cast<ULONG_PTR>(s.source) << ",\"sourceRoot\":" << reinterpret_cast<ULONG_PTR>(s.sourceRoot)
      << ",\"anchorHwnd\":" << reinterpret_cast<ULONG_PTR>(s.anchor) << ",\"sourcePid\":" << s.sourcePid
      << ",\"anchorPid\":" << s.anchorPid << ",\"hostPid\":" << s.hostPid
      << ",\"sourceCloakMask\":" << s.sourceCloak << ",\"anchorCloakMask\":" << s.anchorCloak
      << ",\"sourceCloakHresult\":" << s.sourceCloakResult << ",\"anchorCloakHresult\":" << s.anchorCloakResult
      << ",\"visible\":" << s.visible << ",\"sourceAlignedAtMonitorOrigin\":" << s.alignedSource << ",\"higherOrEqualFittedSource\":" << s.fittedSource << ",\"rendererHookOnMpc\":" << s.rendererHookOnMpc
      << ",\"hostOrigin\":[" << s.hostBounds.left << ',' << s.hostBounds.top << "],\"frameBounds\":[" << s.frameBounds.left << ','
      << s.frameBounds.top << ',' << s.frameBounds.right << ',' << s.frameBounds.bottom << "],\"frameClient\":["
      << s.frameClient.right << ',' << s.frameClient.bottom << "],\"paneOrigin\":[" << s.paneBounds.left << ',' << s.paneBounds.top << ']'
      << ",\"host\":[" << s.hostWidth << ',' << s.hostHeight << "],\"pane\":[" << s.paneWidth << ',' << s.paneHeight
      << "],\"renderer\":[" << s.rendererWidth << ',' << s.rendererHeight << "],\"source\":[" << s.graph.width << ','
      << s.graph.height << "],\"destination\":[" << s.graph.destWidth << ',' << s.graph.destHeight
      << "],\"ownedGraphs\":" << s.graph.ownedGraphs << ",\"filterCount\":" << s.graph.filterCount
      << ",\"graphHresult\":" << s.graph.result << ",\"priorDrawn\":" << priorDrawn << ",\"drawn\":" << s.graph.drawn
      << "}" << std::endl;
}

struct SheetSearch { DWORD pid; HWND dialog; };
BOOL CALLBACK findSheet(HWND window, LPARAM param) {
    auto& search=*reinterpret_cast<SheetSearch*>(param);
    DWORD pid=0;
    GetWindowThreadProcessId(window,&pid);
    if (pid!=search.pid || !IsWindowVisible(window) || GetClassLongPtrW(window,GCW_ATOM)!=32770 ||
        !GetDlgItem(window,IDOK) || !GetDlgItem(window,IDCANCEL)) return TRUE;
    search.dialog=window;
    return FALSE;
}

bool exerciseOptions(media::Backend& player,const Host& host,HWND root,HWND video,DWORD pid) {
    const auto before=observe(host,video,pid);
    SheetSearch search{pid,nullptr};
    EnumWindows(findSheet,reinterpret_cast<LPARAM>(&search));
    if (search.dialog) return false;
    player.settings(root);
    const auto deadline=std::chrono::steady_clock::now()+5s;
    DWORD mask=~0u;
    while (std::chrono::steady_clock::now()<deadline) {
        pump(player,50ms);
        if (!search.dialog) EnumWindows(findSheet,reinterpret_cast<LPARAM>(&search));
        if (search.dialog && IsWindowVisible(search.dialog) &&
            SUCCEEDED(DwmGetWindowAttribute(search.dialog,DWMWA_CLOAKED,&mask,sizeof(mask))) && !mask) break;
    }
    const auto sheet=search.dialog;
    const bool visible=sheet && IsWindowVisible(sheet) && mask==0;
    const bool owned=sheet && GetWindow(sheet,GW_OWNER)==root;
    const HWND foreground=GetForegroundWindow();
    GUITHREADINFO gui{sizeof(GUITHREADINFO),0,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,{}};
    const bool hasFocus=sheet && GetGUIThreadInfo(GetWindowThreadProcessId(sheet,nullptr),&gui) &&
        (gui.hwndFocus==sheet || IsChild(sheet,gui.hwndFocus));
    const auto during=observe(host,video,pid);
    if (sheet) PostMessageW(sheet,WM_COMMAND,MAKEWPARAM(IDCANCEL,BN_CLICKED),reinterpret_cast<LPARAM>(GetDlgItem(sheet,IDCANCEL)));
    const auto closing=std::chrono::steady_clock::now()+3s;
    while (sheet && IsWindow(sheet) && std::chrono::steady_clock::now()<closing) pump(player,30ms);
    pump(player,550ms);
    const auto after=observe(host,video,pid);
    const bool closed=sheet && !IsWindow(sheet);
    std::cout << "{\"optionsFound\":" << (sheet!=nullptr) << ",\"visiblyComposed\":" << visible
      << ",\"shellOwner\":" << owned << ",\"dialogCloak\":" << mask << ",\"cancelled\":" << closed
      << ",\"foregroundSheet\":" << (sheet && GetAncestor(foreground,GA_ROOT)==sheet)
      << ",\"privateThreadFocusInSheet\":" << hasFocus
      << ",\"drawnBefore\":" << before.graph.drawn << ",\"drawnAfterCancel\":" << after.graph.drawn
      << ",\"singleGraph\":" << (before.graph.ownedGraphs==1 && during.graph.ownedGraphs==1 && after.graph.ownedGraphs==1)
      << "}" << std::endl;
    return visible && owned && closed && before.cloakedSource && during.cloakedSource && after.cloakedSource &&
        before.source==after.source && before.graph.ownedGraphs==1 && during.graph.ownedGraphs==1 && after.graph.ownedGraphs==1 &&
        before.graph.drawn>=0 && after.graph.drawn>during.graph.drawn && player.poll().status==media::Status::playing;
}

struct GuiUse { DWORD pid=0,windows=0,user=0,gdi=0; };
BOOL CALLBACK countWindows(HWND window,LPARAM param) {
    auto& handles=*reinterpret_cast<GuiUse*>(param);
    DWORD pid=0;
    if (GetWindowThreadProcessId(window,&pid) && pid==handles.pid) ++handles.windows;
    return TRUE;
}
GuiUse measureGui(HANDLE process) {
    GuiUse use;
    use.pid=GetProcessId(process);
    use.user=GetGuiResources(process,GR_USEROBJECTS);
    use.gdi=GetGuiResources(process,GR_GDIOBJECTS);
    EnumWindows(countWindows,reinterpret_cast<LPARAM>(&use));
    return use;
}
bool withinWarmCount(const GuiUse& use,const GuiUse& warm) {
    return use.windows<=warm.windows && use.user<=warm.user && use.gdi<=warm.gdi;
}
bool repeatOptions(media::Backend& player,const Host& host,HWND root,HWND video,DWORD pid,HANDLE process) {
    if (!process) return false;
    GuiUse warmShell,warmMpc;
    bool passed=true;
    for (int cycle=1;cycle<=5;++cycle) {
        if (!exerciseOptions(player,host,root,video,pid)) return false;
        const auto shell=measureGui(GetCurrentProcess());
        const auto mpc=measureGui(process);
        std::cout << "{\"optionsCycle\":" << cycle << ",\"guiCountsOrder\":[\"topLevelWindows\",\"user\",\"gdi\"],\"shell\":["
            << shell.windows << ',' << shell.user << ',' << shell.gdi << "],\"mpc\":["
            << mpc.windows << ',' << mpc.user << ',' << mpc.gdi << "]}" << std::endl;
        if (cycle==1) { warmShell=shell; warmMpc=mpc; }
        passed &= shell.windows && mpc.windows && shell.user && mpc.user &&
            withinWarmCount(shell,warmShell) && withinWarmCount(mpc,warmMpc);
    }
    return passed;
}

struct NativeMoves {
    HWND frame=nullptr;
    RECT prior{};
    unsigned positions=0,sizes=0;
};
thread_local NativeMoves* recordingMoves=nullptr;
void CALLBACK recordMove(HWINEVENTHOOK,DWORD,HWND window,LONG object,LONG child,DWORD,DWORD) {
    if (!recordingMoves || recordingMoves->frame!=window || object!=OBJID_WINDOW || child!=CHILDID_SELF) return;
    RECT now{};
    if (!GetWindowRect(window,&now)) return;
    auto& prior=recordingMoves->prior;
    if (now.left!=prior.left || now.top!=prior.top) ++recordingMoves->positions;
    if (now.right-now.left!=prior.right-prior.left || now.bottom-now.top!=prior.bottom-prior.top) ++recordingMoves->sizes;
    prior=now;
}

bool exerciseDrag(media::Backend& player,const Host& host,HWND root,HWND video,DWORD pid) {
    pump(player,300ms);
    const auto before=observe(host,video,pid);
    if (!host.frame) return false;
    NativeMoves moves{host.frame,before.frameBounds};
    auto hook=SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_LOCATIONCHANGE,nullptr,recordMove,
        pid,GetWindowThreadProcessId(host.frame,nullptr),WINEVENT_OUTOFCONTEXT);
    if (!hook) return false;
    recordingMoves=&moves;

    for (int i=1;i<=60;++i) {
        SetWindowPos(root,nullptr,80+i,80+i/3,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        pump(player,8ms);
    }
    const auto translated=observe(host,video,pid);
    const auto translations=moves.positions;
    long long maxResizeUs=0;
    for (int i=1;i<=60;++i) {
        const int w=640-i*160/60,h=360-i*90/60;
        MoveWindow(video,12,12,w,h,FALSE);
        const auto start=std::chrono::steady_clock::now();
        player.resize(w,h);
        maxResizeUs=std::max(maxResizeUs,static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-start).count()));
        pump(player,8ms);
    }
    const auto dragSizes=moves.sizes;
    const auto during=observe(host,video,pid);
    pump(player,450ms);
    const auto final=observe(host,video,pid);
    UnhookWinEvent(hook);
    recordingMoves=nullptr;
    report("drag-start",before,before.graph.drawn);
    report("translated",translated,before.graph.drawn);
    report("dragging",during,translated.graph.drawn);
    report("drag-settled",final,during.graph.drawn);
    std::cout << "{\"stepsPerGesture\":60,\"nativeMovesOnDrag\":" << translations
        << ",\"nativeResizesDuringDrag\":" << dragSizes << ",\"nativeResizesSettled\":" << moves.sizes
        << ",\"maxResizeCallUs\":" << maxResizeUs << "}" << std::endl;
    return before.graph.drawn>=0 && translated.graph.drawn>before.graph.drawn && during.graph.drawn>translated.graph.drawn &&
        final.graph.drawn>during.graph.drawn && before.graph.ownedGraphs==1 && during.graph.ownedGraphs==1 && final.graph.ownedGraphs==1 &&
        EqualRect(&before.frameBounds,&translated.frameBounds) && translations==0 && dragSizes<=1 && moves.sizes<=2 &&
        (moves.sizes>=1 || (final.fittedSource && EqualRect(&before.frameBounds,&final.frameBounds))) &&
        final.visible && final.cloakedSource && final.alignedSource && final.rendererHookOnMpc &&
        ((final.rendererWidth==480 && final.rendererHeight==270) || final.fittedSource) && player.poll().status==media::Status::playing;
}
// Use MPC's own Save Image command on the copied test profile. Decode the
// frame numbers separately so its graph clock cannot serve as its own oracle.
bool framePictures(media::Backend& player, const Host& host, const std::filesystem::path& output, double nextPts, bool extended) {
    namespace fs=std::filesystem;
    DWORD owner=0;
    GetWindowThreadProcessId(host.frame,&owner);
    if (!owner || owner!=player.ownedProcessId()) return false;
    media::mpc_picture::Mapping observer;
    media::mpc_picture::observe(&player,observer);
    auto capture=[&](const std::string& point) {
        const auto start=std::chrono::steady_clock::now();
        if (point=="burst" || point=="long-burst" || point.starts_with("step-")) {
            LONG previousRequest=-1, previousAck=-1;
            LONG64 previousPicture=media::mpc_picture::unknown;
            while (player.frameStepPending() && std::chrono::steady_clock::now()-start<3s) {
                pump(player,10ms);
                if (auto clock=observer.get()) {
                    const auto request=InterlockedCompareExchange(&clock->request,0,0);
                    const auto ack=InterlockedCompareExchange(&clock->pausedRequest,0,0);
                    const auto picture=InterlockedCompareExchange64(&clock->picture,0,0);
                    if (request!=previousRequest || ack!=previousAck || picture!=previousPicture) {
                        std::cout << "{\"stepTrace\":\"" << point << "\",\"request\":" << request
                            << ",\"started\":" << InterlockedCompareExchange(&clock->started,0,0)
                            << ",\"ack\":" << ack << ",\"picture100ns\":" << picture
                            << ",\"paused100ns\":" << InterlockedCompareExchange64(&clock->pausedPicture,0,0) << "}" << std::endl;
                        previousRequest=request; previousAck=ack; previousPicture=picture;
                    }
                }
            }
            if (player.frameStepPending()) return false;
        } else pump(player,350ms); // A normal paused seek settles independently of the step queue.
        const auto settleMs=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count();
        const auto state=player.poll();
        if (state.status!=media::Status::paused || !PostMessageW(host.frame,WM_COMMAND,807,0)) return false;
        const auto deadline=std::chrono::steady_clock::now()+3s;
        while (std::chrono::steady_clock::now()<deadline) {
            pump(player,50ms);
            for (const auto& entry:fs::directory_iterator(output/L"pending-snapshot")) {
                if (entry.path().extension()!=L".png") continue;
                std::error_code error;
                fs::rename(entry.path(),output/(point+".png"),error);
                if (!error) {
                    std::cout << "{\"point\":\"" << point << "\",\"transportSeconds\":"
                              << std::fixed << std::setprecision(3) << state.position << ",\"settleMs\":" << settleMs << "}" << std::endl;
                    return true;
                }
            }
        }
        return false;
    };
    player.pause();
    pump(player,500ms);
    player.seek(3.);
    if (!capture("anchor")) return false;
    for (int i=1;i<=6;++i) {
        player.nextFrame();
        if (!capture("step-"+std::to_string(i))) return false;
    }
    player.seek(3.);
    if (!capture("second-anchor")) return false;
    for (int i=0;i<6;++i) player.nextFrame();
    if (!capture("burst")) return false;
    const auto burstPosition=player.poll().position;
    player.play();
    pump(player,850ms);
    const auto resumed=player.poll();
    const auto progressed=resumed.status==media::Status::playing &&
        resumed.position>burstPosition+.1 && resumed.position<burstPosition+2.;
    std::cout << "{\"check\":\"play-from-burst\",\"pass\":" << progressed <<
        ",\"from\":" << burstPosition << ",\"position\":" << resumed.position << "}" << std::endl;
    if (!progressed) return false;
    player.pause();
    pump(player,350ms);
    player.seek(nextPts);
    if (!capture("seek-next-pts")) return false;
    player.play();
    pump(player,850ms);
    const auto state=player.poll();
    if (state.status!=media::Status::playing || state.position<=nextPts+.1) return false;
    if (!extended) return true;
    player.pause();
    pump(player,350ms);
    player.seek(3.);
    if (!capture("long-anchor")) return false;
    for (int i=0;i<36;++i) player.nextFrame();
    if (!capture("long-burst")) return false;
    const auto anchor=player.poll().position;
    player.rate(1.5);
    if (!capture("paused-rate")) return false;
    player.play();
    pump(player,850ms);
    const auto faster=player.poll();
    if (faster.status!=media::Status::playing || faster.position<=anchor+.1 || faster.position>=anchor+3.) return false;
    player.pause();
    pump(player,350ms);
    for (int i=0;i<6;++i) player.nextFrame();
    player.seek(nextPts);
    return capture("cancel-to-seek") && !player.frameStepPending();
}
}

int wmain(int argc,wchar_t** argv) {
    const bool extended=argc==7 && std::wstring_view(argv[6])==L"--extended";
    const bool pictures=(argc==6 || extended) && std::wstring_view(argv[3])==L"--frame-pictures";
    if (argc!=3 && argc!=4 && !pictures) return 2;
    const bool options=argc==4 && std::wstring_view(argv[3])==L"--options";
    const bool drag=argc==4 && std::wstring_view(argv[3])==L"--resize-drag";
    const double seek=argc==4 && !options && !drag?_wtof(argv[3]):0;
    if (argc==4 && !options && !drag && !(seek>0)) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED))) return 3;
    std::cout << std::boolalpha;
    Host host;
    WNDCLASSW type{};
    type.hInstance=GetModuleHandleW(nullptr); type.lpfnWndProc=hostProc; type.lpszClassName=L"MpcEmbeddedVideoProbe";
    RegisterClassW(&type);
    HWND root=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW,type.lpszClassName,L"MPC embedded video fixture",
        WS_POPUP|WS_CLIPCHILDREN,80,80,700,420,nullptr,nullptr,type.hInstance,&host);
    HWND video=CreateWindowExW(0,L"STATIC",nullptr,WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN,
        12,12,640,360,root,nullptr,type.hInstance,nullptr);
    if (!root || !video) return 4;
    ShowWindow(root,SW_SHOWNOACTIVATE);
    bool allPassed=true;
    for (int session=0; session<(argc==3?2:1); ++session) {
        auto player=media::makeMpc(argv[1],std::filesystem::path(argv[1])/L"probe-userdata");
        host.player=player.get(); host.frame=nullptr;
        player->mute(true);
        std::wstring error;
        if (!player->open(argv[2],video,root,error)) { std::wcerr<<error<<'\n'; allPassed=false; break; }
        const DWORD pid=player->ownedProcessId();
        HANDLE watch=OpenProcess(SYNCHRONIZE|(options?PROCESS_QUERY_LIMITED_INFORMATION:0),FALSE,pid);
        const auto deadline=std::chrono::steady_clock::now()+12s;
        while (std::chrono::steady_clock::now()<deadline) {
            pump(*player,30ms);
            const auto state=player->poll();
            if (state.status==media::Status::error || (state.status==media::Status::playing && state.position>=0.25)) break;
        }
        if (seek>0) {
            player->seek(seek);
            pump(*player,600ms);
            const auto at=player->poll();
            std::cout << "{\"requestedSeconds\":" << seek << ",\"observedSeconds\":" << at.position << "}" << std::endl;
            allPassed &= at.position>=seek-1 && at.position<=seek+3;
        }
        if (options) allPassed &= repeatOptions(*player,host,root,video,pid,watch);
        if (drag) allPassed &= exerciseDrag(*player,host,root,video,pid);
        if (pictures) allPassed &= framePictures(*player,host,argv[4],_wtof(argv[5]),extended);
        for (int pass=0; !options && !drag && !pictures && pass<2; ++pass) {
            if (pass==1) {
                MoveWindow(video,12,12,session==0?480:640,session==0?270:360,TRUE);
                RECT rc{}; GetClientRect(video,&rc); player->resize(rc.right,rc.bottom);
            }
            auto before=observe(host,video,pid);
            pump(*player,500ms);
            auto after=observe(host,video,pid);
            report(session==0 ? (pass?"resized":"opened") : (pass?"reopened-resized":"reopened"),after,before.graph.drawn);
            allPassed &= after.cloakedSource && !after.iconic && after.visible && after.alignedSource &&
                ((after.rendererWidth==after.hostWidth && after.rendererHeight==after.hostHeight) || after.fittedSource) &&
                after.rendererHookOnMpc && before.graph.drawn>=0 && after.graph.drawn>before.graph.drawn &&
                after.graph.destWidth>0 && after.graph.destHeight>0;
        }
        if (!options && !drag && !pictures && session==0 && allPassed) {
            MoveWindow(video,12,332,128,72,TRUE);
            player->resize(128,72);
            const auto started=std::chrono::steady_clock::now();
            int loops=0;
            while (std::chrono::steady_clock::now()-started<16s) {
                pump(*player,200ms);
                const auto state=player->poll();
                if (state.status!=media::Status::playing) { allPassed=false; break; }
                // Short fixtures can exercise the same continuously owned graph.
                if (state.duration>0 && state.duration-state.position<1.25) { player->seek(0); ++loops; }
            }
            const auto before=observe(host,video,pid);
            pump(*player,500ms);
            const auto after=observe(host,video,pid);
            const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-started).count();
            report("library-tile",after,before.graph.drawn);
            std::cout << "{\"tileMilliseconds\":" << elapsed << ",\"fixtureLoops\":" << loops << "}" << std::endl;
            allPassed &= elapsed>=16000 && player->poll().status==media::Status::playing && after.cloakedSource &&
                after.visible && after.alignedSource && after.hostWidth==128 && after.hostHeight==72 && after.rendererWidth>=128 && after.rendererHeight>=72 &&
                std::abs(after.rendererWidth*9-after.rendererHeight*16)<=16 && after.graph.ownedGraphs==1 &&
                before.graph.drawn>=0 && after.graph.drawn>before.graph.drawn;
            MoveWindow(video,12,12,480,270,TRUE); player->resize(480,270);
            pump(*player,600ms);
            const auto restored=observe(host,video,pid);
            report("tile-to-full",restored,after.graph.drawn);
            allPassed &= player->poll().status==media::Status::playing && restored.cloakedSource && restored.alignedSource &&
                ((restored.rendererWidth==480 && restored.rendererHeight==270) || restored.fittedSource) && restored.graph.drawn>after.graph.drawn;
        }
        player->shutdown();
        const bool closed=watch && WaitForSingleObject(watch,0)==WAIT_OBJECT_0;
        std::cout << "{\"pid\":" << pid << ",\"closed\":" << closed << "}" << std::endl;
        if (watch) CloseHandle(watch);
        allPassed &= closed;
        host.player=nullptr;
    }
    DestroyWindow(root);
    CoUninitialize();
    return allPassed?0:1;
}

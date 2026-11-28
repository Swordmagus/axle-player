// A hidden composition consumer exercises the real isolated worker and D3D11
// renderer. No visible window, desktop capture or synthetic pointer input.
#include "../src/isolated_vlc_backend.h"
#include "../src/vlc_composition_contract.h"
#include <dcomp.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
using namespace media;

static UINT compositionChanged;
static unsigned wakeCount;

int wmain(int argc, wchar_t** argv) {
    // runtime worker clip expected-display-width expected-display-height [--legacy]
    const bool fallback=argc==7 && std::wstring_view(argv[6])==L"--fallback";
    const bool legacy=fallback || (argc==7 && std::wstring_view(argv[6])==L"--legacy");
    const bool earlyPause=argc>=7 && std::wstring_view(argv[6])==L"--early-pause";
    if (argc!=6 && !legacy && !(earlyPause && (argc==7 || argc==8))) return 2;
    if (FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED))) return 3;
    compositionChanged=RegisterWindowMessageW(vlc_composition::changedMessage);
    if (!compositionChanged) return 3;
    WNDCLASSW cls{};
    cls.lpszClassName=L"MediaPlayer.CompositionOutputTest";
    cls.hInstance=GetModuleHandleW(nullptr);
    cls.lpfnWndProc=[](HWND w,UINT m,WPARAM key,LPARAM detail)->LRESULT {
        if (m==compositionChanged && !key && !detail) {
            ++wakeCount;
            return 0;
        }
        if (m==WM_COPYDATA)
            if (auto backend=reinterpret_cast<Backend*>(GetWindowLongPtrW(w,GWLP_USERDATA)))
                return backend->copyData(reinterpret_cast<HWND>(key),*reinterpret_cast<const COPYDATASTRUCT*>(detail));
        return DefWindowProcW(w,m,key,detail);
    };
    if (!RegisterClassW(&cls)) return 4;
    HWND owner=CreateWindowExW(0,cls.lpszClassName,L"",WS_POPUP,0,0,900,600,nullptr,nullptr,cls.hInstance,nullptr);
    HWND host=CreateWindowExW(0,L"STATIC",L"",WS_CHILD,0,0,900,600,owner,nullptr,cls.hInstance,nullptr);
    HANDLE surface{}, ready=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    HANDLE mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(LONG),nullptr);
    auto extent=static_cast<volatile LONG*>(MapViewOfFile(mapping,FILE_MAP_READ,0,0,sizeof(LONG)));
    ComPtr<IDCompositionDevice> device;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IUnknown> content;
    if (!owner || !host || !ready || !extent || FAILED(DCompositionCreateSurfaceHandle(GENERIC_ALL,nullptr,&surface)) ||
        FAILED(DCompositionCreateDevice(nullptr,IID_PPV_ARGS(&device))) ||
        FAILED(device->CreateTargetForHwnd(owner,TRUE,&target)) || FAILED(device->CreateVisual(&visual)) ||
        FAILED(device->CreateSurfaceFromHandle(surface,&content)) || FAILED(visual->SetContent(content.Get())) ||
        FAILED(target->SetRoot(visual.Get())) || FAILED(device->Commit())) return 5;
    if ((!legacy || fallback) && (!SetPropW(host,vlc_composition::surfaceProperty,surface) || !SetPropW(host,vlc_composition::readyProperty,ready) ||
        !SetPropW(host,vlc_composition::extentProperty,mapping))) return 5;
    const auto backend=makeIsolatedVlc(std::filesystem::absolute(argv[1]),std::filesystem::absolute(argv[2]));
    SetWindowLongPtrW(owner,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(backend.get()));
    std::wstring error;
    const auto clip=std::filesystem::absolute(argv[3]).wstring();
    if (!backend->open(clip,host,owner,error)) return 6;
    if (earlyPause) backend->pause();
    auto until=[&](auto predicate,unsigned budget) {
        const auto end=GetTickCount64()+budget;
        do {
            MSG message{};
            while (PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) {TranslateMessage(&message);DispatchMessageW(&message);}
            if (predicate(backend->poll())) return true;
            MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_ALLINPUT);
        } while (GetTickCount64()<end);
        return false;
    };
    bool openingIntent=true,trackQueries=true,subtitleAccepted=true;
    if (earlyPause) {
        openingIntent=until([](auto const& state){return state.status==Status::paused;},15000);
        IsolatedVlcDiagnostics before{},after{};
        isolatedVlcDiagnostics(*backend,before);
        for (int i=0;i<4096;++i) {backend->audioTracks();backend->subtitleTracks();}
        isolatedVlcDiagnostics(*backend,after);
        trackQueries=after.submitted==before.submitted && after.rejected==before.rejected;
        if (argc==8) {
            const auto file=std::filesystem::absolute(argv[7]);
            subtitleAccepted=backend->addSubtitle(file.wstring());
        }
        backend->play();
    }
    const unsigned expected=(wcstoul(argv[4],nullptr,10)<<16)|wcstoul(argv[5],nullptr,10);
    const bool presented=until([&](auto const& s){
        const bool targetReady=legacy ? GetWindow(host,GW_CHILD)!=nullptr :
            WaitForSingleObject(ready,0)==WAIT_OBJECT_0 && static_cast<unsigned>(*extent)==expected;
        return targetReady && s.status==Status::playing && s.position>.15;},15000);
    std::printf("presented=%d extent=%ux%u renderer_children=%d\n",presented,unsigned(*extent)>>16,
                unsigned(*extent)&65535,GetWindow(host,GW_CHILD)!=nullptr);
    if (earlyPause && argc==8 && subtitleAccepted)
        subtitleAccepted=until([&](auto const&){
            for (const auto& track:backend->subtitleTracks()) if (track.id>=0 && track.selected) return true;
            return false;
        },4000);
    if (earlyPause) std::printf("opening_pause=%d cached_track_queries=%d subtitle_selected=%d\n",openingIntent,trackQueries,subtitleAccepted);
    const bool noChildren=GetWindow(host,GW_CHILD)==nullptr;
    backend->pause();
    const bool paused=until([](auto const& s){return s.status==Status::paused;},2500);
    const auto position=backend->poll().position;
    const bool moved=SetWindowPos(host,nullptr,0,0,173,97,SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE;
    backend->resize(173,97);
    until([](auto const&){return false;},300);
    RECT rendererClient{};
    RECT hostClient{};
    const bool hostSized=moved && GetClientRect(host,&hostClient) && hostClient.right==173 && hostClient.bottom==97;
    const auto renderer=GetWindow(host,GW_CHILD);
    // The composed swap chain retains its source extent when the consumer resizes.
    const bool targetReady=legacy ? (renderer && GetClientRect(renderer,&rendererClient) &&
        rendererClient.right==173 && rendererClient.bottom==97) : (!renderer &&
        WaitForSingleObject(ready,0)==WAIT_OBJECT_0 && static_cast<unsigned>(*extent)==expected);
    const bool sized=hostSized && targetReady;
    std::printf("host=%ldx%ld target_ready_after_resize=%d offered_fallback=%d\n",
                hostClient.right,hostClient.bottom,targetReady,fallback);
    const bool stable=sized && *extent==static_cast<LONG>(legacy?0:expected) && backend->poll().position==position;
    backend->play();
    const bool resumed=until([&](auto const& s){return s.status==Status::playing && s.position>position+.25;},2500);
    auto state=backend->poll();
    const unsigned presentedWakes=wakeCount;
    std::wprintf(L"state=%u pos=%.3f err=%ls\n",unsigned(state.status),state.position,state.error.c_str());
    retireIsolatedVlc(*backend);
    IsolatedVlcDiagnostics diag{};
    until([&](auto const&){return isolatedVlcDiagnostics(*backend,diag) && diag.exitConfirmed;},5000);
    backend->shutdown();
    isolatedVlcDiagnostics(*backend,diag);
    const bool retired=until([&](auto const&){
        return wakeCount==(legacy ? 0u : 2u) && *extent==0 && WaitForSingleObject(ready,0)==WAIT_TIMEOUT;
    },1000);
    std::printf("ready_wakes=%u total_wakes=%u retired=%d\n",presentedWakes,wakeCount,retired);
    std::printf("paused=%d stable=%d resumed=%d child_exit=%lu forced=%d\n",paused,stable,resumed,diag.processExitCode,diag.forcedTermination);
    SetWindowLongPtrW(owner,GWLP_USERDATA,0);
    DestroyWindow(owner);
    visual.Reset();target.Reset();content.Reset();device.Reset();
    UnmapViewOfFile((const void*)extent);
    CloseHandle(mapping);CloseHandle(ready);CloseHandle(surface);
    CoUninitialize();
    return openingIntent && trackQueries && subtitleAccepted && presented && noChildren!=legacy && paused && stable && resumed && diag.exitConfirmed &&
           presentedWakes==(legacy ? 0u : 1u) && retired && !diag.forcedTermination && !diag.processExitCode ? 0 : 7;
}

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
using Tick = long long;
Tick now() { LARGE_INTEGER t{}; QueryPerformanceCounter(&t); return t.QuadPart; }
void check(bool ok, const char* text) { if (!ok) throw std::runtime_error(text); }
void hr(HRESULT h, const char* text) {
    if (FAILED(h)) { std::cerr << text << " HRESULT " << std::hex << h << '\n'; throw std::runtime_error(text); }
}
struct Display {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> samples;
    Display(HMONITOR monitor, UINT count) {
        ComPtr<IDXGIFactory1> factory;
        hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT a=0; factory->EnumAdapters1(a,adapter.ReleaseAndGetAddressOf())==S_OK; ++a) {
            ComPtr<IDXGIOutput> output;
            for (UINT b=0; adapter->EnumOutputs(b,output.ReleaseAndGetAddressOf())==S_OK; ++b) {
                DXGI_OUTPUT_DESC desc{}; hr(output->GetDesc(&desc), "Output description");
                if (desc.Monitor!=monitor) continue;
                hr(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,
                    D3D11_SDK_VERSION,&device,nullptr,&context),"D3D device");
                ComPtr<IDXGIOutput1> output1; hr(output.As(&output1),"DXGI output");
                hr(output1->DuplicateOutput(device.Get(),&duplication),"Duplicate display");
                D3D11_TEXTURE2D_DESC d{};
                d.Width=count; d.Height=d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
                d.Format=DXGI_FORMAT_B8G8R8A8_UNORM; d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                hr(device->CreateTexture2D(&d,nullptr,&samples),"Probe staging"); return;
            }
        }
        throw std::runtime_error("Player monitor unavailable");
    }
};
int wmain(int argc,wchar_t** argv) try {
    check(argc==8 || argc==9,"Usage: pid hwnd exact-shell output cycles paused pinned [observe]");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    DWORD pid=std::stoul(argv[1]);
    HWND player=reinterpret_cast<HWND>(std::stoull(argv[2]));
    fs::path shell=argv[3], dir=argv[4]; int cycles=std::stoi(argv[5]), paused=std::stoi(argv[6]);
    const bool pinned=std::stoi(argv[7])!=0;
    const bool observe=argc==9 && wcscmp(argv[8],L"observe")==0;
    check(cycles>=2 && cycles<=12 && !fs::exists(dir/L"desktop.csv"),"Test bounds or output");
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid);
    wchar_t path[32768]{}, cls[80]{}; DWORD cap=std::size(path), actual=0;
    check(process && QueryFullProcessImageNameW(process,0,path,&cap) && fs::equivalent(path,shell) &&
         shell.filename()==L"MediaPlayer.GPUI.exe" && GetWindowThreadProcessId(player,&actual) && actual==pid &&
         GetClassNameW(player,cls,std::size(cls)) && !wcscmp(cls,L"Zed::Window"),"Player identity");
    RECT original{}; check(GetWindowRect(player,&original) && IsWindowVisible(player),"Initial bounds");
    HMONITOR monitor=MonitorFromWindow(player,MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info)}; check(GetMonitorInfoW(monitor,&info),"Monitor bounds");
    RECT screen=info.rcMonitor;
    check(original.right-original.left>500 && original.bottom-original.top>400 &&
          original.left>screen.left && original.right<screen.right && original.top>screen.top && original.bottom<screen.bottom,"Need the floating player");
    // A neutral, nonactivating test surface behind this player owns the pixels
    // outside its floating bounds. Only isolated points confirmed on either
    // test window are ever copied from the GPU. No desktop images are saved.
    WNDCLASSW wc{}; wc.lpfnWndProc=DefWindowProcW; wc.hInstance=GetModuleHandleW(nullptr);
    wc.hbrBackground=CreateSolidBrush(RGB(95,55,125)); wc.lpszClassName=L"Player.F11.Test.Background";
    check(RegisterClassW(&wc),"Backdrop class");
    HWND back=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|(pinned?WS_EX_TOPMOST:0),wc.lpszClassName,L"Player test background",WS_POPUP,
         screen.left,screen.top,screen.right-screen.left,screen.bottom-screen.top,nullptr,nullptr,wc.hInstance,nullptr);
    // The test may be launched by a background console. Switch to its own
    // visible player once, just as selecting the running app in the taskbar.
    SwitchToThisWindow(player,TRUE);
    SetForegroundWindow(player);
    const UINT show=SWP_NOSIZE|SWP_NOMOVE|SWP_SHOWWINDOW|SWP_NOOWNERZORDER;
    if(pinned){
        check(back && SetWindowPos(back,HWND_TOPMOST,0,0,0,0,show|SWP_NOACTIVATE) &&
              SetWindowPos(player,HWND_TOPMOST,0,0,0,0,show),"Pin test pair");
    }else{
        check(back && SetWindowPos(player,HWND_TOP,0,0,0,0,show) &&
              SetWindowPos(back,player,0,0,0,0,show|SWP_NOACTIVATE),"Backdrop");
    }
    UpdateWindow(back);
    std::ofstream config(dir/L"monitor.csv");
    config<<"dpi,left,top,width,height,foreground,pinned,playerTopmost,backTopmost\n"<<GetDpiForWindow(player)<<','<<original.left<<','<<original.top<<','
          <<original.right-original.left<<','<<original.bottom-original.top<<','<<(GetForegroundWindow()==player)<<','<<pinned<<','
          <<bool(GetWindowLongPtrW(player,GWL_EXSTYLE)&WS_EX_TOPMOST)<<','<<bool(GetWindowLongPtrW(back,GWL_EXSTYLE)&WS_EX_TOPMOST)<<'\n';
    std::vector<POINT> pts;
    std::ofstream layout(dir/L"points.csv"), frames(dir/L"desktop.csv"), keys(dir/L"keys.csv");
    layout<<"index,layout,x,y\n";
    auto add=[&](RECT r,const char* name,int x,int y){
        POINT pt{r.left+x,r.top+y};
        layout<<pts.size()<<','<<name<<','<<pt.x<<','<<pt.y<<'\n'; pts.push_back(pt);
    };
    for(int i=0;i<2;++i){
        RECT r=i?screen:original; const char* label=i?"screen":"window";
        int w=r.right-r.left,h=r.bottom-r.top;
        for(double y:{.025,.08,.19,.30,.49,.73,.86,.95}) for(double x:{.02,.07,.24,.63,.85,.965})
            add(r,label,int(w*x),int(h*y));
        for(int x:{32,w/2,w-92,w-23}) for(int y:{12,20,h-96,h-95,h-32})
            add(r,label,x,y);
    }
    layout.close();
    Display display(monitor,static_cast<UINT>(pts.size()));
    LARGE_INTEGER frequency{}; QueryPerformanceFrequency(&frequency); Tick hz=frequency.QuadPart;
    frames<<"present,observed,accumulated,step,width,height,samples\n";
    keys<<"step,full,qpc,hz\n";
    std::map<std::wstring,unsigned> occlusion;
    auto read=[&](int step){
        MSG message;
        while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){ TranslateMessage(&message); DispatchMessageW(&message); }
        check(WaitForSingleObject(process,0)==WAIT_TIMEOUT && IsWindow(player) && !fs::exists(dir/L"stop"),"Player closed or test stopped");
        DXGI_OUTDUPL_FRAME_INFO frame{}; ComPtr<IDXGIResource> resource;
        HRESULT acquired=display.duplication->AcquireNextFrame(10,&frame,&resource);
        if(acquired==DXGI_ERROR_WAIT_TIMEOUT) return;
        hr(acquired,"Acquire display update");
        struct Release { IDXGIOutputDuplication* d; ~Release(){d->ReleaseFrame();} } release{display.duplication.Get()};
        if(!frame.LastPresentTime.QuadPart) return;
        ComPtr<ID3D11Texture2D> texture; hr(resource.As(&texture),"Display texture");
        Tick observed=now(); RECT bounds{}; GetWindowRect(player,&bounds);
        frames<<frame.LastPresentTime.QuadPart<<','<<observed<<','<<frame.AccumulatedFrames<<','<<step<<','
              <<bounds.right-bounds.left<<','<<bounds.bottom-bounds.top<<',';
        std::vector<bool> owned;
        for(UINT i=0;i<pts.size();++i){
            HWND at=GetAncestor(WindowFromPoint(pts[i]),GA_ROOT);
            owned.push_back(at==player || at==back);
            if(!owned.back()) {
                if(i==0 || i==pts.size()/2) {
                    wchar_t type[120]{};
                    if(at) GetClassNameW(at,type,std::size(type));
                    ++occlusion[type];
                }
                continue;
            }
            UINT x=pts[i].x-screen.left,y=pts[i].y-screen.top;
            D3D11_BOX box{x,y,0,x+1,y+1,1};
            display.context->CopySubresourceRegion(display.samples.Get(),0,i,0,0,texture.Get(),0,&box);
        }
        D3D11_MAPPED_SUBRESOURCE map{}; hr(display.context->Map(display.samples.Get(),0,D3D11_MAP_READ,0,&map),"Read probes");
        const auto* bytes=static_cast<const unsigned char*>(map.pData);
        constexpr char hex[]="0123456789abcdef";
        for(UINT i=0;i<owned.size();++i){
            if(!owned[i]) {frames<<"---";continue;}
            for(int c:{2,1,0}) frames<<hex[bytes[4*i+c]>>4];
        }
        display.context->Unmap(display.samples.Get(),0); frames<<'\n';
    };
    auto post=[&](UINT key){
        const LPARAM code=(MapVirtualKeyW(key,MAPVK_VK_TO_VSC)<<16)|1;
        check(IsWindowVisible(player) && GetWindowThreadProcessId(player,&actual) && actual==pid &&
              PostMessageW(player,WM_KEYDOWN,key,code) && PostMessageW(player,WM_KEYUP,key,code|0xc0000000u),"Targeted player key");
    };
    if(observe){
        // A separate driver will send F11 while WGC and desktop duplication
        // observe the same window. Its key/acceptance QPCs label both streams.
        std::ofstream(dir/L"armed")<<now();
        Tick deadline=now()+14*hz;
        while(!fs::exists(dir/L"driver-done") && now()<deadline) read(-1);
        check(fs::exists(dir/L"driver-done"),"No capture driver completion");
    }else if(paused) post(VK_SPACE);
    for(int step=0;!observe && step<=2*cycles;++step){
        if(step){ Tick sent=now(); post(VK_F11); keys<<step<<','<<(step%2)<<','<<sent<<','<<hz<<std::endl; }
        // Vary when each key arrives relative to the previous update, and allow
        // settled frames to calibrate both display signatures on each run.
        const Tick until=now()+(step?360+(step%5)*3:560)*hz/1000;
        while(now()<until) read(step);
        if(step) {
            RECT bounds{}; GetWindowRect(player,&bounds);
            check(EqualRect(&bounds,step%2?&screen:&original),"F11 did not attain requested bounds");
        }
    }
    // Window classes alone distinguish an occluded run from unavailable
    // hit testing. Never obtain a title or sample an unrelated window.
    std::wofstream coverage(dir/L"occlusion.txt");
    for(const auto& [type,count]:occlusion) coverage<<count<<' '<<type<<'\n';
    DestroyWindow(back); CloseHandle(process);
    check(frames.good() && keys.good(),"Measurement output failed");
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}

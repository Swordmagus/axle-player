#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using Tick = long long;
constexpr int columns = 4, rows = 8, count = columns * rows;

void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void hr(HRESULT value, const char* message) { if (FAILED(value)) throw std::runtime_error(message); }
Tick now() { LARGE_INTEGER value{}; QueryPerformanceCounter(&value); return value.QuadPart; }

struct Capture {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplicate;
    ComPtr<ID3D11Texture2D> strip;
    DXGI_OUTPUT_DESC output{};
    DXGI_FORMAT format{};

    explicit Capture(HMONITOR monitor) {
        ComPtr<IDXGIFactory1> factory;
        hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i=0; factory->EnumAdapters1(i,adapter.ReleaseAndGetAddressOf()) == S_OK; ++i) {
            ComPtr<IDXGIOutput> candidate;
            for(UINT j=0; adapter->EnumOutputs(j,candidate.ReleaseAndGetAddressOf()) == S_OK; ++j) {
                hr(candidate->GetDesc(&output), "Monitor description");
                if (output.Monitor != monitor) continue;
                hr(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                    D3D11_SDK_VERSION, &device, nullptr, &context), "D3D device");
                ComPtr<IDXGIOutput5> modern;
                hr(candidate.As(&modern), "DXGI 1.5 output");
                DXGI_FORMAT allowed[] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM};
                hr(modern->DuplicateOutput1(device.Get(),0,2,allowed,&duplicate), "Duplicate monitor");
                DXGI_OUTDUPL_DESC actual{};
                duplicate->GetDesc(&actual);
                format=actual.ModeDesc.Format;
                check(format==allowed[0] || format==allowed[1], "Unexpected desktop format");
                check(output.Rotation==DXGI_MODE_ROTATION_IDENTITY || output.Rotation==DXGI_MODE_ROTATION_UNSPECIFIED,
                    "Rotated desktop needs rotated probe coordinates");
                D3D11_TEXTURE2D_DESC d{};
                d.Width=count; d.Height=d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;
                d.Format=format; d.Usage=D3D11_USAGE_STAGING; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                hr(device->CreateTexture2D(&d,nullptr,&strip), "Create sparse sample target");
                return;
            }
        }
        throw std::runtime_error("Player monitor unavailable");
    }
};

float half_value(uint16_t bits) {
    const int exponent=(bits>>10)&31, fraction=bits&1023;
    if(exponent==31) return NAN;
    const float magnitude= exponent ? std::ldexp(float(1024+fraction),exponent-25) : std::ldexp(float(fraction),-24);
    return bits&0x8000 ? -magnitude : magnitude;
}

struct Sample { Tick stamp{}, observed{}; UINT accumulated{}; int ownedPopup{}; std::array<std::array<float,3>,count> rgb{}; };

int wmain(int argc, wchar_t** argv) try {
    check(argc==12, "Usage: pid hwnd shell directory buttonX buttonY panelL panelT panelR panelB expectedTitle");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    DWORD pid=std::stoul(argv[1]), actualPid=0;
    HWND player=reinterpret_cast<HWND>(std::stoull(argv[2]));
    fs::path shell=argv[3], dir=argv[4];
    check(fs::exists(dir) && !fs::exists(dir/L"menu-frames.csv"),"Fresh capture directory required");
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid);
    wchar_t path[32768]{}, title[256]{}, cls[80]{};
    DWORD capacity=std::size(path);
    check(process && QueryFullProcessImageNameW(process,0,path,&capacity) && fs::equivalent(path,shell)
        && shell.filename()==L"MediaPlayer.GPUI.exe" && GetWindowThreadProcessId(player,&actualPid) && actualPid==pid
        && GetClassNameW(player,cls,std::size(cls)) && !wcscmp(cls,L"Zed::Window")
        && GetWindowTextW(player,title,std::size(title)) && !wcscmp(title,argv[11]),"Player identity");
    POINT button{std::stoi(argv[5]),std::stoi(argv[6])};
    RECT pane{std::stoi(argv[7]),std::stoi(argv[8]),std::stoi(argv[9]),std::stoi(argv[10])};
    check(pane.right-pane.left>=100 && pane.bottom-pane.top>=75,"Menu calibration");
    const auto monitor=MonitorFromWindow(player,MONITOR_DEFAULTTONULL);
    Capture capture(monitor);
    std::array<POINT,count> points{};
    const int width=pane.right-pane.left, height=pane.bottom-pane.top;
    for(int y=0;y<rows;++y) for(int x=0;x<columns;++x) {
        // Keep the measured points inside the owner footprint when it is closed.
        auto& p=points[y*columns+x];
        p={pane.left+width*(15+12*x)/100,pane.top+4+(height-9)*y/(rows-1)};
        check(MonitorFromPoint(p,MONITOR_DEFAULTTONULL)==monitor,"Calibration crosses monitors");
    }
    auto root_at=[](POINT p){ return GetAncestor(WindowFromPoint(p),GA_ROOT); };
    auto is_owned=[&](HWND h){ DWORD id=0; return h && GetWindowThreadProcessId(h,&id) && id==pid &&
        (h==player || GetWindow(h,GW_OWNER)==player); };
    check(root_at(button)==player,"Trigger covered before measurement");
    LARGE_INTEGER freq{}; QueryPerformanceFrequency(&freq);
    std::vector<Sample> samples;
    samples.reserve(240);
    Tick start=now(), trigger=0;
    // Desktop Duplication reports changed desktop frames. Wait for a baseline
    // before opening the menu, including when the output is slow to wake up.
    while(trigger ? now()-trigger < freq.QuadPart : now()-start < 3*freq.QuadPart) {
        check(WaitForSingleObject(process,0)==WAIT_TIMEOUT,"Player closed during capture");
        if(!trigger && samples.size()>=2 && now()-start>=freq.QuadPart/4) {
            check(root_at(button)==player,"Trigger covered during measurement");
            POINT client=button; check(ScreenToClient(player,&client),"Client coordinates");
            const auto pt=MAKELPARAM(client.x,client.y);
            trigger=now();
            check(PostMessageW(player,WM_MOUSEMOVE,0,pt) && PostMessageW(player,WM_LBUTTONDOWN,MK_LBUTTON,pt)
                && PostMessageW(player,WM_LBUTTONUP,0,pt),"Send owned click");
        }
        DXGI_OUTDUPL_FRAME_INFO info{}; ComPtr<IDXGIResource> resource;
        const auto result=capture.duplicate->AcquireNextFrame(5,&info,&resource);
        if(result==DXGI_ERROR_WAIT_TIMEOUT) continue;
        hr(result,"Desktop acquisition");
        struct Release { IDXGIOutputDuplication* d; ~Release(){d->ReleaseFrame();} } release{capture.duplicate.Get()};
        if(!info.LastPresentTime.QuadPart) continue;
        ComPtr<ID3D11Texture2D> texture; hr(resource.As(&texture),"Desktop texture");
        Sample sample{};
        sample.stamp=info.LastPresentTime.QuadPart; sample.observed=now(); sample.accumulated=info.AccumulatedFrames;
        std::array<bool,count> owned{};
        for(int k=0;k<count;++k) {
            auto p=points[k]; HWND h=root_at(p); owned[k]=is_owned(h);
            if(!owned[k]) continue;
            if(h!=player) ++sample.ownedPopup;
            UINT x=p.x-capture.output.DesktopCoordinates.left, y=p.y-capture.output.DesktopCoordinates.top;
            D3D11_BOX box{x,y,0,x+1,y+1,1};
            capture.context->CopySubresourceRegion(capture.strip.Get(),0,k,0,0,texture.Get(),0,&box);
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        hr(capture.context->Map(capture.strip.Get(),0,D3D11_MAP_READ,0,&mapped),"Sparse readback");
        for(int k=0;k<count;++k){
            if(!owned[k]) {sample.rgb[k]={NAN,NAN,NAN}; continue;}
            if(capture.format==DXGI_FORMAT_R16G16B16A16_FLOAT){
                auto p=static_cast<const uint16_t*>(mapped.pData)+4*k;
                sample.rgb[k]={half_value(p[0])*80.f,half_value(p[1])*80.f,half_value(p[2])*80.f};
            }else{
                auto p=static_cast<const uint8_t*>(mapped.pData)+4*k;
                sample.rgb[k]={float(p[2]),float(p[1]),float(p[0])};
            }
        }
        capture.context->Unmap(capture.strip.Get(),0);
        samples.push_back(sample);
    }
    CloseHandle(process);
    std::ofstream frame(dir/L"menu-frames.csv"), config(dir/L"menu-clock.csv"), coords(dir/L"points.csv");
    config<<"trigger,hz,format,button_x,button_y\n"<<trigger<<','<<freq.QuadPart<<','<<int(capture.format)<<','<<button.x<<','<<button.y<<'\n';
    coords<<"i,x,y\n";
    for(int k=0;k<count;++k) coords<<k<<','<<points[k].x<<','<<points[k].y<<'\n';
    frame<<"present,observed,accumulated,owned_popup";
    for(int k=0;k<count;++k) frame<<",r"<<k<<",g"<<k<<",b"<<k;
    frame<<'\n';
    for(const auto& s:samples){ frame<<s.stamp<<','<<s.observed<<','<<s.accumulated<<','<<s.ownedPopup;
        for(auto rgb:s.rgb) for(float value:rgb) frame<<','<<value;
        frame<<'\n';
    }
    check(trigger != 0, "Desktop Duplication did not report two frames before the click");
    check(!samples.empty() && config.good() && frame.good() && coords.good(), "Incomplete menu measurement");
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}

// Windows Graphics Capture of the composition containing a verified player menu.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <wincodec.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace capture = winrt::Windows::Graphics::Capture;
namespace graphics = winrt::Windows::Graphics::DirectX;
namespace fs = std::filesystem;
struct DxgiAccess : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetInterface(REFIID, void**) = 0;
};
extern "C" HRESULT CreateDirect3D11DeviceFromDXGIDevice(IDXGIDevice*, void**);

struct Window {
    HWND handle;
    DWORD pid;
    RECT client;
    RECT outer;
    RECT visible;
    UINT dpi;
    HMONITOR monitor;
};

long long parseNumber(const wchar_t* text) {
    wchar_t* remainder = nullptr;
    const auto value = std::wcstoll(text, &remainder, 10);
    if (!*text || *remainder) throw std::runtime_error("Expected a decimal number");
    return value;
}

void verify(HWND hwnd, DWORD pid, const wchar_t* exe, const wchar_t* title) {
    DWORD actual = 0;
    wchar_t type[128]{};
    wchar_t caption[256]{};
    if (!GetWindowThreadProcessId(hwnd, &actual) || actual != pid || GetAncestor(hwnd, GA_ROOT) != hwnd ||
        !IsWindowVisible(hwnd) || IsIconic(hwnd) || !GetClassNameW(hwnd, type, 128) ||
        std::wstring_view(type) != L"Zed::Window" ||
        !GetWindowTextW(hwnd, caption, 256) || std::wstring_view(caption) != title) {
        throw std::runtime_error("The exact visible player window could not be verified");
    }
    winrt::handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    std::wstring path(32768, L'\0');
    DWORD count = static_cast<DWORD>(path.size());
    if (!process || !QueryFullProcessImageNameW(process.get(), 0, path.data(), &count)) {
        throw std::runtime_error("The player process path could not be verified");
    }
    path.resize(count);
    if (_wcsicmp(path.c_str(), exe) != 0) throw std::runtime_error("Player executable path changed");
}

Window geometry(HWND hwnd, DWORD pid) {
    Window result{hwnd, pid};
    RECT rect{};
    POINT origin{};
    if (!GetClientRect(hwnd, &rect) || !ClientToScreen(hwnd, &origin) ||
        !GetWindowRect(hwnd, &result.outer)) {
        throw std::runtime_error("Window geometry is unavailable");
    }
    result.client = {origin.x, origin.y, origin.x + rect.right, origin.y + rect.bottom};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &result.visible, sizeof(RECT)))) {
        throw std::runtime_error("Visible window bounds are unavailable");
    }
    result.monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
    result.dpi = GetDpiForWindow(hwnd);
    return result;
}

float half(std::uint16_t raw) {
    const int power = (raw >> 10) & 31;
    const int mantissa = raw & 1023;
    if (power == 31) return std::numeric_limits<float>::quiet_NaN();
    const float value = power ? std::ldexp(static_cast<float>(1024 + mantissa), power - 25)
                              : std::ldexp(static_cast<float>(mantissa), -24);
    return raw & 0x8000 ? -value : value;
}

void rect(std::ostream& out, const RECT& box) {
    out << '[' << box.left << ',' << box.top << ',' << box.right << ',' << box.bottom << ']';
}


namespace {
struct MonitorInterop : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateForWindow(HWND, REFIID, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateForMonitor(HMONITOR, REFIID, void**) = 0;
};
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
long long clock_now() { LARGE_INTEGER t{}; QueryPerformanceCounter(&t); return t.QuadPart; }
bool same(const RECT& a, const RECT& b) {
    return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
}
bool contains(const RECT& a, const RECT& b) {
    return a.left<=b.left && a.top<=b.top && a.right>=b.right && a.bottom>=b.bottom;
}
HWND check_exposure(HWND owner, DWORD pid, const RECT& crop, const RECT& expected) {
    // Refuse the complete acquisition if any other top-level window can cover
    // any part of the crop. The player is pinned by the test for this interval.
    HWND pane{};
    for (HWND w=GetTopWindow(nullptr); w; w=GetWindow(w,GW_HWNDNEXT)) {
        if (w==owner) return pane;
        if (!IsWindowVisible(w) || IsIconic(w)) continue;
        BOOL cloaked{};
        if (SUCCEEDED(DwmGetWindowAttribute(w,DWMWA_CLOAKED,&cloaked,sizeof(cloaked))) && cloaked) continue;
        RECT r{}, intersection{};
        if (!GetWindowRect(w,&r) || !IntersectRect(&intersection,&r,&crop)) continue;
        const auto ext=GetWindowLongPtrW(w,GWL_EXSTYLE);
        BYTE alpha{};DWORD flags{};COLORREF key{};
        if((ext & WS_EX_LAYERED) && GetLayeredWindowAttributes(w,&key,&alpha,&flags)
            && (flags & LWA_ALPHA) && alpha==0)continue;
        HRGN region=CreateRectRgn(0,0,0,0);
        const int kind=region?GetWindowRgn(w,region):ERROR;
        RECT local=intersection;OffsetRect(&local,-r.left,-r.top);
        const bool misses=kind!=ERROR && !RectInRegion(region,&local);
        if(region)DeleteObject(region);
        if(misses)continue;
        DWORD actual{}; wchar_t cls[80]{};
        GetWindowThreadProcessId(w,&actual);GetClassNameW(w,cls,80);
        if(!(GetWindow(w,GW_OWNER)==owner && actual==pid && (ext&WS_EX_NOACTIVATE)
            && GetWindowTextLengthW(w)==0 && std::wstring_view(cls)==L"Zed::Window" && same(r,expected))){
            const POINT point{(intersection.left+intersection.right)/2,(intersection.top+intersection.bottom)/2};
            const auto hit=GetAncestor(WindowFromPoint(point),GA_ROOT);
            std::wcerr<<L"unverified intersection: hwnd="<<w<<L" class="<<cls<<L" pid="<<actual
                <<L" ex="<<std::hex<<ext<<std::dec<<L" rgn="<<kind<<L" layeredFlags="<<flags
                <<L" alpha="<<unsigned(alpha)<<L" window=["<<r.left<<L","<<r.top<<L","<<r.right<<L","<<r.bottom
                <<L"] physicalProbe=["<<point.x<<L","<<point.y<<L"] hitRoot="<<hit<<L" owner="<<owner<<L"\n";
            throw std::runtime_error("Another window overlaps the registered player crop");
        }
        pane=w;
    }
    throw std::runtime_error("Player is no longer in the visible stacking order");
}
void png(const fs::path& path, unsigned w, unsigned h, std::vector<unsigned short>& pixels) {
    auto factory=winrt::create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
    winrt::com_ptr<IWICStream> stream; winrt::com_ptr<IWICBitmapEncoder> encoder;
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    winrt::check_hresult(factory->CreateStream(stream.put()));
    winrt::check_hresult(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE));
    winrt::check_hresult(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,encoder.put()));
    winrt::check_hresult(encoder->Initialize(stream.get(),WICBitmapEncoderNoCache));
    winrt::check_hresult(encoder->CreateNewFrame(frame.put(),nullptr));
    winrt::check_hresult(frame->Initialize(nullptr));winrt::check_hresult(frame->SetSize(w,h));
    auto type=GUID_WICPixelFormat16bppGray;winrt::check_hresult(frame->SetPixelFormat(&type));
    require(type==GUID_WICPixelFormat16bppGray,"PNG encoder changed the luminance format");
    winrt::check_hresult(frame->WritePixels(h,w*2,w*h*2,reinterpret_cast<BYTE*>(pixels.data())));
    winrt::check_hresult(frame->Commit());winrt::check_hresult(encoder->Commit());
}
struct Sample { long long stamp{},acquired{}; uintptr_t pane{}; std::vector<unsigned short> pixels; };
}
int wmain(int argc, wchar_t** argv) try {
    if(argc==2 && std::wstring_view(argv[1])==L"selftest") {
        require(half(0x3c00)==1 && half(0x3800)==.5f,"FP16 decode");return 0;
    }
    require(argc==11,"Usage: pid mainHwnd exe title directory expectedDpi L T R B");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    const DWORD pid=DWORD(parseNumber(argv[1])); const auto main=reinterpret_cast<HWND>(parseNumber(argv[2]));
    const fs::path dir=argv[5]; const auto dpi=UINT(parseNumber(argv[6]));
    const RECT box{LONG(parseNumber(argv[7])),LONG(parseNumber(argv[8])),LONG(parseNumber(argv[9])),LONG(parseNumber(argv[10]))};
    verify(main,pid,argv[3],argv[4]);const auto owner=geometry(main,pid);
    require(owner.dpi==dpi && dpi>=96 && dpi<=240 && !fs::exists(dir/L"ready"),"Wrong DPI or reused output");
    const auto dp=[&](int dip){return MulDiv(dip,dpi,96);};
    require(std::abs((box.right-box.left)-dp(208))<=1 && std::abs((box.bottom-box.top)-dp(202))<=1,
        "More pane extent differs from its measured contract");
    const RECT roi{box.left+dp(4),box.top-dp(3),box.left+dp(107),box.top+dp(135)};
    require(contains(owner.client,roi),"The registered sampling area must lie within the player");
    require(!check_exposure(main,pid,roi,box),"More must be closed before the measurement");
    MONITORINFO mi{sizeof(mi)};require(GetMonitorInfoW(owner.monitor,&mi) && contains(mi.rcMonitor,roi),"Monitor calibration");
    const int mw=mi.rcMonitor.right-mi.rcMonitor.left,mh=mi.rcMonitor.bottom-mi.rcMonitor.top;
    const unsigned w=roi.right-roi.left,h=roi.bottom-roi.top;
    constexpr GUID cap{0x3628e81b,0x3cac,0x4c60,{0xb7,0xf4,0x23,0xce,0x0e,0x0c,0x33,0x56}};
    constexpr GUID dx{0xa9b3d012,0x3df2,0x4ee3,{0xb8,0xd1,0x86,0x95,0xf4,0x57,0xd3,0xc1}};
    auto factory=winrt::get_activation_factory<capture::GraphicsCaptureItem>();winrt::com_ptr<MonitorInterop> interop;
    winrt::check_hresult(factory.as<IUnknown>()->QueryInterface(cap,interop.put_void()));
    capture::GraphicsCaptureItem item{nullptr};
    winrt::check_hresult(interop->CreateForMonitor(owner.monitor,winrt::guid_of<capture::IGraphicsCaptureItem>(),winrt::put_abi(item)));
    winrt::com_ptr<ID3D11Device> device;winrt::com_ptr<ID3D11DeviceContext> context;
    winrt::check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,context.put()));
    winrt::Windows::Foundation::IInspectable wrapper{nullptr};
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(),winrt::put_abi(wrapper)));
    auto pool=capture::Direct3D11CaptureFramePool::CreateFreeThreaded(wrapper.as<graphics::Direct3D11::IDirect3DDevice>(),
        graphics::DirectXPixelFormat::R16G16B16A16Float,3,{mw,mh});
    auto session=pool.CreateCaptureSession(item);
    session.IsCursorCaptureEnabled(false);session.IsBorderRequired(false);
    D3D11_TEXTURE2D_DESC desc{};desc.Width=w;desc.Height=h;desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    winrt::com_ptr<ID3D11Texture2D> crop;winrt::check_hresult(device->CreateTexture2D(&desc,nullptr,crop.put()));
    const UINT x=roi.left-mi.rcMonitor.left,y=roi.top-mi.rcMonitor.top;
    const D3D11_BOX source{x,y,0,x+w,y+h,1};
    std::vector<Sample> samples;LARGE_INTEGER hz{};QueryPerformanceFrequency(&hz);
    auto arm=clock_now();long long shown{};HWND popup{};session.StartCapture();
    while(clock_now()-arm<hz.QuadPart*5 && (!shown || clock_now()-shown<hz.QuadPart*55/100)){
        require(same(owner.client,geometry(main,pid).client) && GetDpiForWindow(main)==dpi,"Owner moved during capture");
        const auto visible=check_exposure(main,pid,roi,box);
        if(visible){require(!popup || popup==visible,"More HWND replaced");popup=visible;if(!shown)shown=clock_now();}
        auto frame=pool.TryGetNextFrame();if(!frame){Sleep(1);continue;}
        const auto stamp=frame.SystemRelativeTime().count();
        if(!samples.empty() && stamp<=samples.back().stamp)continue;
        require(frame.ContentSize().Width==mw && frame.ContentSize().Height==mh,"Monitor extent changed");
        winrt::com_ptr<DxgiAccess> access;winrt::check_hresult(frame.Surface().as<IUnknown>()->QueryInterface(dx,access.put_void()));
        winrt::com_ptr<ID3D11Texture2D> texture;winrt::check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),texture.put_void()));
        context->CopySubresourceRegion(crop.get(),0,0,0,0,texture.get(),0,&source);
        D3D11_MAPPED_SUBRESOURCE map{};winrt::check_hresult(context->Map(crop.get(),0,D3D11_MAP_READ,0,&map));
        Sample s{stamp,clock_now(),reinterpret_cast<uintptr_t>(visible),std::vector<unsigned short>(w*h)};
        for(unsigned j=0;j<h;++j) {
            const auto* p=reinterpret_cast<const unsigned short*>(static_cast<const char*>(map.pData)+j*map.RowPitch);
            for(unsigned i=0;i<w;++i,p+=4){
                const double luminance=80.*(.2126*half(p[0])+.7152*half(p[1])+.0722*half(p[2]));
                s.pixels[j*w+i]=static_cast<unsigned short>(std::clamp(std::lround(luminance*32),0L,65535L));
            }
        }
        context->Unmap(crop.get(),0);frame.Close();
        check_exposure(main,pid,roi,box);
        // Retain one pre-input pose and every acquisition through settlement.
        if(!shown && !samples.empty() && !fs::exists(dir/L"trigger"))samples.back()=std::move(s);
        else samples.push_back(std::move(s));
        require(samples.size()<=300,"Exceeded bounded display samples");
        if(!fs::exists(dir/L"ready"))std::ofstream(dir/L"ready")<<clock_now()<<' '<<hz.QuadPart<<'\n';
    }
    session.Close();pool.Close();
    verify(main,pid,argv[3],argv[4]);require(popup && check_exposure(main,pid,roi,box)==popup,"Owned More pane not held open");
    require(samples.size()>=2,"Insufficient display acquisitions");
    std::ofstream log(dir/L"frames.csv");log<<"file,present100ns,readQpc,visibleHwnd\n";
    for(size_t i=0;i<samples.size();++i){
        std::ostringstream name;name<<"frame-"<<std::setw(3)<<std::setfill('0')<<i<<".png";
        png(dir/name.str(),w,h,samples[i].pixels);
        log<<name.str()<<','<<samples[i].stamp<<','<<samples[i].acquired<<','<<samples[i].pane<<'\n';
    }
    HIGHCONTRASTW hc{sizeof(hc)}; BOOL animations{};
    require(SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0) &&
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&animations,0),"System motion/contrast availability");
    std::ofstream native(dir/L"native.json");native<<"{\"pid\":"<<pid<<",\"owner\":"<<reinterpret_cast<uintptr_t>(main)
        <<",\"popup\":"<<reinterpret_cast<uintptr_t>(popup)<<",\"dpi\":"<<dpi<<",\"source\":\"WGC composed monitor, verified owner crop only\""
        <<",\"luminanceUnitsPerNit\":32,\"animationEnabled\":"<<(animations?"true":"false")
        <<",\"highContrast\":"<<((hc.dwFlags&HCF_HIGHCONTRASTON)?"true":"false")<<",\"roi\":";
    rect(native,roi);native<<",\"pane\":";rect(native,box);native<<",\"hz\":"<<hz.QuadPart<<"}\n";
    require(log.good() && native.good(),"Failed to finish evidence");return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}

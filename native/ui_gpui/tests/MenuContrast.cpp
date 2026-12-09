// Numeric QA for one verified player HWND or a popup directly owned by it.
// WGC never targets a display. Only the listed menu row rectangles are read back.
#include "../gpui_windows/display_color.cpp"
#include <d3d11.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

using namespace winrt;
namespace cap = winrt::Windows::Graphics::Capture;
namespace dx = winrt::Windows::Graphics::DirectX;
struct CaptureBinding : IUnknown { virtual HRESULT STDMETHODCALLTYPE CreateForWindow(HWND, REFIID, void**) = 0; };
struct TextureBinding : IUnknown { virtual HRESULT STDMETHODCALLTYPE GetInterface(REFIID, void**) = 0; };
extern "C" HRESULT CreateDirect3D11DeviceFromDXGIDevice(IDXGIDevice*, void**);

void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
uint32_t pack(int r, int g, int b) { return uint32_t((r << 16) | (g << 8) | b); }
uint32_t role(int id) { auto c = GetSysColor(id); return pack(GetRValue(c), GetGValue(c), GetBValue(c)); }
int difference(uint32_t a, uint32_t b) {
    int result = 0;
    for (unsigned shift : {0, 8, 16}) result = std::max(result, std::abs(int(a >> shift & 255) - int(b >> shift & 255)));
    return result;
}
float unhalf(uint16_t raw) {
    const int e = (raw >> 10) & 31, m = raw & 1023;
    require(e != 31, "Non-finite scRGB sample");
    const float v = e ? std::ldexp(float(1024 + m), e - 25) : std::ldexp(float(m), -24);
    return raw & 0x8000 ? -v : v;
}
int srgb(float linear) {
    linear = std::clamp(linear, 0.f, 1.f);
    return int(std::lround(255.f * (linear <= .0031308f ? 12.92f * linear : 1.055f * std::pow(linear, 1.f/2.4f) - .055f)));
}
struct Row { int id, bgRole, inkRole; RECT box; };

RECT client(HWND h) {
    RECT r{}; POINT p{};
    require(GetClientRect(h, &r) && ClientToScreen(h, &p), "Cannot read physical client");
    OffsetRect(&r, p.x, p.y);
    return r;
}
void verify(HWND root, HWND target, DWORD pid, const wchar_t* exe) {
    for (HWND h : {root, target}) {
        DWORD actual{}; wchar_t cls[80]{};
        require(GetWindowThreadProcessId(h, &actual) && actual == pid && IsWindowVisible(h) && !IsIconic(h)
            && GetAncestor(h, GA_ROOT) == h && GetClassNameW(h, cls, 80) && std::wstring_view(cls) == L"Zed::Window", "Unverified player or popup");
    }
    require(root == target || (GetWindow(target, GW_OWNER) == root && GetAncestor(target, GA_ROOTOWNER) == root), "Unexpected popup owner");
    handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    std::wstring path(32768, L'\0'); DWORD n = DWORD(path.size());
    require(process && QueryFullProcessImageNameW(process.get(), 0, path.data(), &n), "Cannot verify process image");
    path.resize(n); require(!_wcsicmp(path.c_str(), exe), "Player image path changed");
}

void score(const Row& row, const D3D11_MAPPED_SUBRESOURCE& data, float white) {
    // The input ROI excludes panel/row borders, checkmarks, shortcut columns and dividers.
    // A modal face needs a majority. Require observed label pixels even in the default theme.
    int width = row.box.right-row.box.left, height = row.box.bottom-row.box.top;
    std::map<uint32_t, int> colors; float minAlpha = 1.f;
    for (int y=0; y<height; ++y) {
        auto p = reinterpret_cast<const uint16_t*>(static_cast<const char*>(data.pData) + y * data.RowPitch);
        for (int x=0; x<width; ++x, p+=4) {
            ++colors[pack(srgb(unhalf(p[0])/white), srgb(unhalf(p[1])/white), srgb(unhalf(p[2])/white))];
            minAlpha = std::min(minAlpha, unhalf(p[3]));
        }
    }
    auto face = std::max_element(colors.begin(), colors.end(), [](auto a, auto b){return a.second < b.second;})->first;
    int inkPixels=0, distinct=0, background=0, closest=255;
    const auto bg = row.bgRole < 0 ? face : role(row.bgRole);
    const auto ink = row.inkRole < 0 ? 0 : role(row.inkRole);
    for (auto [c, count] : colors) {
        if (difference(c, bg)<=6) background+=count;
        if (difference(c, face)>=16) distinct+=count;
        if (row.inkRole>=0) {
            const int d=difference(ink,c); closest=std::min(closest,d); if (d<=18) inkPixels+=count;
        }
    }
    const int n = width*height;
    bool pass = minAlpha>=.995f && background*2>n && distinct>=4;
    if (row.bgRole>=0) pass = pass && difference(face,bg)<=6 && inkPixels>=3 && bg!=ink;
    std::cout << "{\"id\":" << row.id << ",\"pixels\":" << n << ",\"faceRgb\":" << face << ",\"bgPixels\":" << background
              << ",\"inkPixels\":" << inkPixels << ",\"closestInkCodes\":" << closest << ",\"distinct\":" << distinct
              << ",\"minAlpha\":" << minAlpha << ",\"pass\":" << (pass?"true":"false") << "}";
}

int wmain(int argc, wchar_t** argv) try {
    if (argc==2 && std::wstring_view(argv[1])==L"selftest") {
        require(unhalf(0x3c00)==1.f && srgb(.5f)==188 && srgb(1.f)==255 && difference(0x0000ff,0x0000f0)==15, "Transfer test failed");
        return 0;
    }
    require(argc==6 && SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2), "Usage: pid ownerHwnd targetHwnd exe rowSpec");
    const auto parse=[](const wchar_t* v){size_t used=0; auto n=std::stoull(v,&used); require(v[used]==0 && n>0,"Invalid numeric identity"); return n;};
    DWORD pid=DWORD(parse(argv[1])); HWND root=reinterpret_cast<HWND>(parse(argv[2])), target=reinterpret_cast<HWND>(parse(argv[3]));
    verify(root,target,pid,argv[4]); const RECT bounds=client(target); const int width=bounds.right-bounds.left, height=bounds.bottom-bounds.top;
    std::ifstream input{std::filesystem::path(argv[5])}; require(bool(input),"Missing row spec");
    std::vector<Row> rows; Row row{};
    while (input >> row.id >> row.box.left >> row.box.top >> row.box.right >> row.box.bottom >> row.bgRole >> row.inkRole) {
        RECT intersection{};
        require(IntersectRect(&intersection,&bounds,&row.box) && EqualRect(&intersection,&row.box) && rows.size()<128,"Row ROI outside verified client or row limit");
        rows.push_back(row);
    }
    require(!rows.empty() && input.eof(),"Invalid row list");
    HIGHCONTRASTW hc{sizeof(HIGHCONTRASTW)}; require(SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0),"Cannot read contrast state");
    OutputColor output{}; gpui_query_output_color(MonitorFromWindow(target,MONITOR_DEFAULTTONULL),&output);
    const bool contrast=(hc.dwFlags&HCF_HIGHCONTRASTON)!=0;
    require(output.hdr_active>=0 && (!contrast || !output.hdr_active || output.sdr_white>=1000),"Cannot establish the output white for comparing system colors");
    const float white=output.hdr_active ? (contrast ? output.sdr_white/1000.f : 3.f) : 1.f;
    init_apartment(apartment_type::multi_threaded);
    constexpr GUID itemId{0x3628e81b,0x3cac,0x4c60,{0xb7,0xf4,0x23,0xce,0x0e,0x0c,0x33,0x56}};
    constexpr GUID texId{0xa9b3d012,0x3df2,0x4ee3,{0xb8,0xd1,0x86,0x95,0xf4,0x57,0xd3,0xc1}};
    com_ptr<CaptureBinding> binding; check_hresult(get_activation_factory<cap::GraphicsCaptureItem>().as<IUnknown>()->QueryInterface(itemId,binding.put_void()));
    cap::GraphicsCaptureItem item{nullptr}; check_hresult(binding->CreateForWindow(target,guid_of<cap::IGraphicsCaptureItem>(),put_abi(item)));
    com_ptr<ID3D11Device> device; com_ptr<ID3D11DeviceContext> ctx;
    check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,ctx.put()));
    winrt::Windows::Foundation::IInspectable wrapped{nullptr}; check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(),put_abi(wrapped)));
    auto pool=cap::Direct3D11CaptureFramePool::CreateFreeThreaded(wrapped.as<dx::Direct3D11::IDirect3DDevice>(),dx::DirectXPixelFormat::R16G16B16A16Float,2,{width,height});
    auto session=pool.CreateCaptureSession(item); session.IsCursorCaptureEnabled(false); session.IsBorderRequired(false); session.StartCapture();
    cap::Direct3D11CaptureFrame frame{nullptr}; const auto until=GetTickCount64()+2500;
    while (!frame && GetTickCount64()<until) { frame=pool.TryGetNextFrame(); if (!frame) Sleep(1); }
    require(frame && frame.ContentSize().Width==width && frame.ContentSize().Height==height,"Missing frame or window extent changed");
    com_ptr<TextureBinding> access; check_hresult(frame.Surface().as<IUnknown>()->QueryInterface(texId,access.put_void()));
    com_ptr<ID3D11Texture2D> image; check_hresult(access->GetInterface(__uuidof(ID3D11Texture2D),image.put_void()));
    D3D11_TEXTURE2D_DESC desc{}; image->GetDesc(&desc); require(desc.Format==DXGI_FORMAT_R16G16B16A16_FLOAT,"Unexpected WGC texture");
    auto actual=client(target); verify(root,target,pid,argv[4]); require(EqualRect(&actual,&bounds),"Client moved during capture");
    std::cout << "{\"hwnd\":" << reinterpret_cast<uintptr_t>(target) << ",\"dpi\":" << GetDpiForWindow(target) << ",\"contrast\":" << (contrast?"true":"false")
              << ",\"hdrActive\":" << output.hdr_active << ",\"sdrWhiteLevel\":" << output.sdr_white << ",\"normalizationNits\":" << 80*white
              << ",\"systemRelative100ns\":" << frame.SystemRelativeTime().count() << ",\"format\":\"R16G16B16A16_FLOAT\",\"rows\":[";
    for (size_t i=0;i<rows.size();++i) {
        const auto& r=rows[i]; if (i) std::cout<<',';
        auto b=r.box; OffsetRect(&b,-bounds.left,-bounds.top); D3D11_BOX src{UINT(b.left),UINT(b.top),0,UINT(b.right),UINT(b.bottom),1};
        D3D11_TEXTURE2D_DESC strip{}; strip.Width=b.right-b.left; strip.Height=b.bottom-b.top; strip.MipLevels=strip.ArraySize=strip.SampleDesc.Count=1;
        strip.Format=desc.Format; strip.Usage=D3D11_USAGE_STAGING; strip.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        com_ptr<ID3D11Texture2D> staging; check_hresult(device->CreateTexture2D(&strip,nullptr,staging.put()));
        ctx->CopySubresourceRegion(staging.get(),0,0,0,0,image.get(),0,&src);
        D3D11_MAPPED_SUBRESOURCE map{}; check_hresult(ctx->Map(staging.get(),0,D3D11_MAP_READ,0,&map));
        score(r,map,white); ctx->Unmap(staging.get(),0);
    }
    std::cout << "]}\n";
    frame.Close(); session.Close(); pool.Close(); return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }

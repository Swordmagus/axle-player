#include "playback_controller.h"
#include <wincodec.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
using namespace std::chrono_literals;
namespace {
struct Context { media::PlaybackController* playback = nullptr; };
LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) SetWindowLongPtrW(window, GWLP_USERDATA,
        reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* context = reinterpret_cast<Context*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_COPYDATA && context && context->playback && lp)
        return context->playback->copyData(reinterpret_cast<HWND>(wp), *reinterpret_cast<COPYDATASTRUCT*>(lp)) ? TRUE : FALSE;
    return DefWindowProcW(window, message, wp, lp);
}
void pump() { MSG message{}; while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
    if (message.message != WM_QUIT) { TranslateMessage(&message); DispatchMessageW(&message); }
} }
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class Predicate> media::Snapshot waitFor(media::PlaybackController& player, Predicate predicate,
    const char* message, std::chrono::milliseconds timeout = 15s) {
    auto deadline = std::chrono::steady_clock::now() + timeout;
    media::Snapshot state;
    do {
        pump(); state = player.poll(); if (predicate(state)) return state;
        if (state.status == media::Status::error) { std::wcerr << state.error << std::endl; throw std::runtime_error(message); }
        std::this_thread::sleep_for(15ms);
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error(message);
}
std::string utf8(const std::wstring& value) {
    int length = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(length, '\0'); WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), length, nullptr, nullptr); return result;
}
std::string json(const std::string& value) { std::string result = "\""; for (unsigned char ch : value) {
    if (ch == '\\' || ch == '"') { result += '\\'; result += static_cast<char>(ch); }
    else if (ch == '\n') result += "\\n"; else if (ch == '\r') result += "\\r";
    else if (ch >= 32) result += static_cast<char>(ch);
} return result + '"'; }
template<class T> struct Com { T* value = nullptr; ~Com() { if (value) value->Release(); } T** out() { return &value; } T* operator->() { return value; } };
bool validPatternPng(const std::filesystem::path& path, UINT expectedWidth, UINT expectedHeight, UINT& actualWidth, UINT& actualHeight) {
    Com<IWICImagingFactory> factory; Com<IWICBitmapDecoder> decoder; Com<IWICBitmapFrameDecode> frame; Com<IWICFormatConverter> converter;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, reinterpret_cast<void**>(factory.out()))) ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, decoder.out())) ||
        FAILED(decoder->GetFrame(0, frame.out()))) return false;
    UINT width = 0, height = 0;
    if (FAILED(frame->GetSize(&width, &height))) return false;
    actualWidth = width; actualHeight = height;
    if (width != expectedWidth || height != expectedHeight ||
        FAILED(factory->CreateFormatConverter(converter.out())) ||
        FAILED(converter->Initialize(frame.value, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return false;
    std::vector<BYTE> pixels(static_cast<size_t>(width) * height * 4);
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data()))) return false;
    int darkest = 255, brightest = 0; unsigned lit = 0;
    for (size_t index = 0; index < pixels.size(); index += 4) {
        const int luminance = (19 * pixels[index] + 183 * pixels[index+1] + 54 * pixels[index+2]) / 256;
        darkest = std::min(darkest, luminance); brightest = std::max(brightest, luminance); if (luminance > 12) ++lit;
    }
    return brightest - darkest > 15 && lit > 1000;
}
struct Fixture { const wchar_t* file; bool video; const char* codec; };
struct Result { std::string backend, file, codec, detail; bool passed = false, pixels = false; double position = 0; UINT snapshotWidth = 0, snapshotHeight = 0; };
}
int wmain(int argc, wchar_t** argv) {
    if (argc != 4) { std::cerr << "Usage: compatibility_suite <project-root> <report-directory> <vlc|mpc|directshow|both|all>\n"; return 2; }
    const std::filesystem::path root = std::filesystem::absolute(argv[1]), output = std::filesystem::absolute(argv[2]);
    std::filesystem::create_directories(output);
    const std::wstring choice = argv[3];
    if (choice != L"vlc" && choice != L"mpc" && choice != L"directshow" && choice != L"both" && choice != L"all") return 2;
    const bool comReady = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
    if (!comReady) { std::cerr << "WIC COM initialization failed\n"; return 1; }
    std::vector<Result> results;
    Context context;
    {
        media::PlaybackController player(root); context.playback = &player;
        WNDCLASSW type{}; type.hInstance = GetModuleHandleW(nullptr); type.lpfnWndProc = windowProc; type.lpszClassName = L"FluentMediaCompatibilitySuite"; RegisterClassW(&type);
        HWND window = CreateWindowExW(0, type.lpszClassName, L"Native compatibility suite", WS_OVERLAPPEDWINDOW,
            0, 0, 640, 400, nullptr, nullptr, type.hInstance, &context);
        HWND video = window ? CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
            0, 0, 640, 360, window, nullptr, type.hInstance, nullptr) : nullptr;
        if (!window || !video) { std::cerr << "Native test windows failed\n"; CoUninitialize(); return 1; }
        const Fixture fixtures[] = {{L"mpeg4-mp3.avi",true,"mpeg4/mp3"},{L"h264-pcm.mov",true,"h264/pcm_s16le"},
            {L"vp9-opus.webm",true,"vp9/opus"},{L"av1-opus.mkv",true,"av1/opus"},{L"audio.flac",false,"flac"},
            {L"audio.opus",false,"opus"},{L"audio.mp3",false,"mp3"}};
        for (const auto* backend : {L"vlc",L"mpc",L"directshow"}) {
            if (choice != L"all" && choice != backend && !(choice == L"both" && std::wstring(backend) != L"directshow")) continue;
            for (const auto& fixture : fixtures) {
                Result result; result.backend = utf8(backend); result.file = utf8(fixture.file); result.codec = fixture.codec;
                const auto stage = [&](const char* phase) { std::cerr << "COMPAT_STAGE backend=" << result.backend << " file=" << result.file << " phase=" << phase << std::endl; };
                try {
                    stage("open");
                    const auto input = root / L"tests" / L"media" / L"compatibility" / fixture.file;
                    require(std::filesystem::exists(input), "fixture missing; run Generate-CompatibilityMedia.ps1");
                    player.volume(0); player.mute(true); player.rate(1);
                    std::wstring error; require(player.open(input.wstring(), video, window, backend, error), "open rejected");
                    auto state = waitFor(player,[&](const auto& s){return !player.restoring() && s.status==media::Status::playing && s.position>.2 && s.muted && s.volume==0;},"media did not open/advance muted");
                    const auto tracks = player.backend()->audioTracks();
                    require(std::any_of(tracks.begin(),tracks.end(),[](const auto& t){return t.id>=0;}),"no actual audio track identified");
                    player.pause(); waitFor(player,[](const auto& s){return s.status==media::Status::paused;},"pause failed");
                    stage("seek"); player.seek(2); waitFor(player,[](const auto& s){return s.status==media::Status::paused && std::abs(s.position-2)<.6;},"paused seek failed");
                    player.play(); state=waitFor(player,[](const auto& s){return s.status==media::Status::playing && s.position>2.15;},"resume after seek did not advance");
                    result.position=state.position;
                    if(fixture.video && player.backend()->capabilities().videoSnapshot) {
                        const auto png=output/(std::wstring(backend)+L"-"+fixture.file+L".png");
                        RECT host{}; GetClientRect(video, &host);
                        const UINT expectedWidth = std::wstring(backend)==L"directshow" ? static_cast<UINT>(host.right-host.left) : 320;
                        const UINT expectedHeight = std::wstring(backend)==L"directshow" ? static_cast<UINT>(host.bottom-host.top) : 180;
                        stage("snapshot"); require(player.backend()->snapshot(png.wstring()),"snapshot request rejected");
                        waitFor(player,[&](const auto&){return std::filesystem::exists(png) && validPatternPng(png,expectedWidth,expectedHeight,result.snapshotWidth,result.snapshotHeight);},"snapshot did not decode to expected nonuniform video pixels",5s);
                        result.pixels=true;
                    }
                    const DWORD pid=player.backend()->ownedProcessId();
                    HANDLE owned=pid?OpenProcess(SYNCHRONIZE,FALSE,pid):nullptr;
                    stage("shutdown-begin"); player.shutdown(); stage("shutdown-complete");
                    const bool exited=!owned || WaitForSingleObject(owned,0)==WAIT_OBJECT_0;
                    if(owned)CloseHandle(owned);
                    require(exited && !player.backend() && player.poll().status==media::Status::stopped,"cleanup retained backend/owned process");
                    result.passed=true;
                    result.detail=fixture.video?(result.pixels?"Open, clock progression, pause, seek, resume, audio-track state, full WIC PNG decode with nonuniform pattern (VLC source dimensions / DirectShow renderer-host dimensions), cleanup.":"Open, clock progression, pause, seek, resume, audio-track state and owned-process cleanup; no decoded-pixel capture through MPC adapter."):"Audio-file open, clock progression, track state, pause, seek, resume and cleanup; no audible/fidelity/bitstream validation.";
                    std::cout<<"COMPAT_PASS backend="<<result.backend<<" file="<<result.file<<" pixels="<<result.pixels<<std::endl;
                } catch(const std::exception& error) {
                    stage("failure-cleanup"); result.detail=error.what(); player.shutdown();
                    std::cout<<"COMPAT_FAIL backend="<<result.backend<<" file="<<result.file<<" detail="<<error.what()<<std::endl;
                }
                results.push_back(std::move(result));
            }
        }
        player.shutdown(); DestroyWindow(window);
    }
    CoUninitialize();
    const bool passed=!results.empty() && std::all_of(results.begin(),results.end(),[](const auto& r){return r.passed;});
    std::ofstream report(output/L"compatibility-results.json",std::ios::binary);
    report<<"{\n\"schemaVersion\":1,\"passed\":"<<(passed?"true":"false")<<",\"cases\":[\n";
    for(size_t index=0;index<results.size();++index){const auto& r=results[index];if(index)report<<",\n";
        report<<"{\"backend\":"<<json(r.backend)<<",\"file\":"<<json(r.file)<<",\"codec\":"<<json(r.codec)<<",\"passed\":"<<(r.passed?"true":"false")<<",\"decodedPixels\":"<<(r.pixels?"true":"false")<<",\"snapshotWidth\":"<<r.snapshotWidth<<",\"snapshotHeight\":"<<r.snapshotHeight<<",\"positionAfterSeekResume\":"<<r.position<<",\"detail\":"<<json(r.detail)<<"}";}
    report<<"\n],\"limitations\":[\"Synthetic SDR/audio compatibility only; not an all-profile guarantee.\",\"No optical HDR, Dolby Vision, FEL, Atmos, listening or UI acceptance evidence.\",\"Current MPC adapter provides no decoded-pixel snapshot; its video cases are control/clock/track tests only.\"]}\n";
    if(!report){std::cerr<<"report write failed\n";return 1;}
    std::cout<<(passed?"COMPATIBILITY_SUITE_PASS":"COMPATIBILITY_SUITE_FAIL")<<std::endl;
    return passed?0:1;
}

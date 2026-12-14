// Windows audio transfer curves and fixed-file buffering eligibility.
#include "../src/audio_reference.h"
#include "../src/local_read_policy.h"
#include "../src/vlc_video_policy.h"
#include <cstdio>
#include <cstdlib>

int main() {
    namespace ar = media::audio_reference;
    namespace io = media::local_read;
    int checks = 0;
    auto check = [&](bool ok, const char *reason) {
        if (!ok) {
            std::fprintf(stderr, "FAIL %s\n", reason);
            std::exit(1);
        }
        ++checks;
    };
    check(ar::directShow(100, false) == 0 && ar::vlc(100) == 100, "unity at 100");
    check(ar::directShow(110, false) == 0 && ar::vlc(125) == 100, "no gain boost");
    check(ar::directShow(-1, false) == -10000 && ar::vlc(0) == 0, "zero is silent");
    check(ar::directShow(50, false) == -1204 && ar::vlc(50) == 63, "MPC-HC fader midpoint");
    double maxStepDb = 0;
    for (int ui = 0; ui <= 100; ++ui) {
        check(ar::directShow(ui, true) == -10000, "mute at all levels");
        check(ar::fromVlc(ar::vlc(ui), ui) == ui, "stable readback after rounding");
        check(ar::vlc(ui) >= ar::vlc(ui-1), "monotone VLC");
        check(ar::directShow(ui, false) >= ar::directShow(ui-1, false), "monotone DirectShow");
        if (ui == 0) continue;
        const double target = 40. * std::log10(ui/100.);
        const double error = std::abs(60. * std::log10(ar::vlc(ui)/100.) - target);
        if (ui >= 10) maxStepDb = std::max(maxStepDb, error);
        check(std::abs(ar::directShow(ui, false)/100. - target) < .01001, "hundredth dB resolution");
        check(error < (ui >= 10 ? .60 : 2.0), "VLC integer quantization");
    }
    check(ar::surroundLevel(8,0x63f) == 2500, "7.1 side and rear");
    check(ar::surroundLevel(6,0x3f) == 7071 && ar::surroundLevel(6,0x60f) == 7071, "5.1 back or side");
    check(!ar::surroundLevel(8,0) && !ar::surroundLevel(8,0xff) &&
          !ar::surroundLevel(2,3) && !ar::surroundLevel(1,4), "no guessed or ordinary layouts");
    check(io::driveLetter(L"C:\\folder\\video.mkv") == L'C' &&
          io::driveLetter(L"\\\\?\\c:\\film.m2ts") == L'c', "local and long paths");
    for (auto path : {L"", L"\\\\server\\video.mp4", L"\\\\?\\UNC\\server\\film.mp4",
            L"\\\\.\\pipe\\data", L"udp://@host:8080", L"dvd:///C:/DISC", L"bluray:///D:/",
            L"file:///C:/movie", L"audio.mp3", L"C:\\video.mp4:other", L"C:video.mp4"})
        check(!io::driveLetter(path), "protocol, device, ADS or relative path");
    namespace video = media::vlc_video;
    const video::Display gpu{true,true};
    check(video::compactTransport(L"C:\\clip.M2TS", true, gpu) &&
        !video::compactTransport(L"C:\\clip.m2ts", false, gpu) &&
        !video::compactTransport(L"C:\\clip.m2ts", true, {}) &&
        !video::compactTransport(L"C:\\clip.mkv", true, gpu), "narrow frame queue scope");
    video::Evidence evidence;
    check(!evidence.status(true,true,1920,1080), "request is not evidence");
    evidence.observe("Using D3D11VA (NVIDIA GeForce RTX 5090, vendor 10de(NVIDIA), device 2b85, revision a1) for hardware decoding");
    check(!evidence.status(false,true,1920,1080), "unknown pixel format");
    evidence.observe("Using pixel format VA_NV12 for chroma DX11");
    check(evidence.status(false,true,1920,1080) == 1 && evidence.status(true,true,1920,1080) == 3,
          "eligible output distinct from confirmed scaler");
    evidence.observe("Using Super Resolution scaler with B8G8R8A8 output");
    check(evidence.status(true,true,1920,1080) == 7 && !evidence.status(true,false,1920,1080) &&
          !evidence.status(true,true,3840,2160), "driver permission and dimensions remain required");
    evidence.observe("Failed to set the NVIDIA video process stream extension. (hr=0x1)");
    check(!evidence.status(true,true,1920,1080), "reject failed processor extension");
    evidence.reset();
    check(!evidence.status(true,true,1920,1080), "no evidence from a previous renderer");
    wchar_t file[1024];
    DWORD length = GetModuleFileNameW(nullptr,file,1024);
    check(length && length < 1024, "test image path");
    if (io::fixedDrive(io::driveLetter(file))) {
        check(io::boundedPrefetch(file), "regular fixed file");
        check(!io::boundedPrefetch(std::wstring(file).substr(0,std::wstring(file).find_last_of(L'\\'))),
              "skip directories");
    }
    std::printf("PASS %d checks, max VLC reference error at 10-100%% = %.3f dB\n", checks, maxStepDb);
}

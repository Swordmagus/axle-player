#include "vlc_backend.h"
#include <cmath>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
template<class Predicate> void waitFor(Predicate predicate, const char* what) {
    auto start = std::chrono::steady_clock::now();
    while (!predicate()) {
        if (std::chrono::steady_clock::now() - start > 10s) throw std::runtime_error(what);
        std::this_thread::sleep_for(30ms);
    }
}
// Usage: vlc_regression_smoke.exe <official-runtime-dir> [incomplete-runtime-dir]
// This test generates six seconds of silent PCM. It does not verify video/HDR/Dolby output.
int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { std::cerr << "Usage: vlc_regression_smoke <runtime> [incomplete-runtime]\n"; return 2; }
    struct TemporaryWave {
        std::filesystem::path file = std::filesystem::temp_directory_path() /
            (L"fluentmedia-vlc-regression-" + std::to_wstring(GetCurrentProcessId()) + L".wav");
        TemporaryWave() {
            std::ofstream out(file, std::ios::binary);
            const auto le = [&](unsigned value, int bytes) { for (int i = 0; i < bytes; ++i) out.put(static_cast<char>(value >> (8 * i))); };
            constexpr unsigned dataBytes = 8000 * 2 * 6;
            out.write("RIFF", 4); le(36 + dataBytes, 4); out.write("WAVEfmt ", 8); le(16, 4);
            le(1, 2); le(1, 2); le(8000, 4); le(16000, 4); le(2, 2); le(16, 2);
            out.write("data", 4); le(dataBytes, 4);
            for (unsigned i = 0; i < dataBytes; ++i) out.put(0);
            if (!out) throw std::runtime_error("create test WAV");
        }
        ~TemporaryWave() { std::error_code ec; std::filesystem::remove(file, ec); }
    } wave;
    try {
        HWND window = CreateWindowExW(0, L"STATIC", L"Native VLC test", 0,
            0, 0, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) throw std::runtime_error("hidden window");
        media::VlcBackend backend(argv[1]);
        const auto caps = backend.capabilities();
        if (!caps.externalSubtitles || !caps.videoSnapshot || !caps.frameStep || !caps.chapters ||
            !caps.timingDelays || caps.nativeSettings) throw std::runtime_error("capability contract");
        if (backend.hasNativeInstance() || backend.hasNativePlayer()) throw std::runtime_error("capability query initialized engine");
        backend.mute(true);
        backend.volume(40);
        for (int cycle = 0; cycle < 3; ++cycle) {
            std::wstring error;
            auto begin = std::chrono::steady_clock::now();
            if (!backend.open(wave.file.wstring(), window, window, error))
                throw std::runtime_error("open rejected");
            // These calls deliberately overlap asynchronous native initialization.
            for (int update = 0; update < 20; ++update) {
                backend.volume(10 + update); backend.mute((update % 2) == 0); backend.rate(0.75);
            }
            backend.volume(40); backend.mute(true); backend.rate(1.25);
            auto openMilliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
            waitFor([&] { auto snapshot = backend.poll(); if (snapshot.status == media::Status::error) { std::wcerr << snapshot.error << L'\n'; throw std::runtime_error("decode error"); }
                return snapshot.status == media::Status::playing; }, "playing");
            if (backend.poll().volume != 40 || !backend.poll().muted || std::abs(backend.poll().rate - 1.25) > 0.01)
                throw std::runtime_error("controls queued during open");
            auto tracks = backend.audioTracks();
            if (tracks.empty()) throw std::runtime_error("audio tracks");
            backend.pause();
            waitFor([&] { return backend.poll().status == media::Status::paused; }, "pause");
            backend.seek(2.0);
            backend.rate(1.25);
            backend.audioDelay(0);
            backend.play();
            waitFor([&] { auto snapshot = backend.poll(); return snapshot.status == media::Status::playing && snapshot.position >= 1.9; }, "seek/play");
            auto state = backend.poll();
            if (std::abs(state.rate - 1.25) > 0.01 || !state.muted) throw std::runtime_error("rate/mute");
            backend.stop();
            if (backend.poll().status != media::Status::stopped) throw std::runtime_error("stop");
            backend.shutdown();
            if (backend.hasNativePlayer() || backend.hasNativeInstance()) throw std::runtime_error("native resources retained");
            std::wcout << L"cycle=" << cycle + 1 << L" version=" << backend.nativeVersion() << L" openMs=" << openMilliseconds
                << L" audioTracks=" << tracks.size() << L" rate=" << state.rate << L" muted=" << state.muted << L" released=true\n";
        }
        if (argc >= 3) {
        media::VlcBackend incomplete(argv[2]);
        for (int attempt = 0; attempt < 2; ++attempt) {
            std::wstring error;
            if (!incomplete.open(wave.file.wstring(), window, window, error))
                throw std::runtime_error("incomplete runtime open rejected before load test");
            waitFor([&] { return incomplete.poll().status == media::Status::error; }, "incomplete runtime error");
            if (incomplete.hasNativePlayer() || incomplete.hasNativeInstance()) throw std::runtime_error("failed loader retained native objects");
            incomplete.shutdown();
        }
        std::cout << "INCOMPLETE_RUNTIME_RETRY_PASS\n";
        } else std::cout << "INCOMPLETE_RUNTIME_RETRY_SKIP (fixture not supplied)\n";
        DestroyWindow(window);
        std::cout << "NATIVE_VLC_SMOKE_PASS\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "NATIVE_VLC_SMOKE_FAIL " << exception.what() << '\n'; return 1;
    }
}

#include "playback_controller.h"
#include "directshow_backend.h"
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
namespace {
struct Context {
    media::PlaybackController* playback = nullptr;
    unsigned positionReceipts = 0;
    double nativePosition = -1;
    bool trace = GetEnvironmentVariableW(L"MEDIA_CONTROLLER_SMOKE_TRACE", nullptr, 0) != 0;
};
LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) SetWindowLongPtrW(window, GWLP_USERDATA,
        reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* context = reinterpret_cast<Context*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_COPYDATA && context && context->playback && lp) {
        const auto& data = *reinterpret_cast<COPYDATASTRUCT*>(lp);
        if (!context->playback->copyData(reinterpret_cast<HWND>(wp), data)) return FALSE;
        constexpr DWORD connect = 0x50000000, load = 0x50000001, mode = 0x50000002;
        constexpr DWORD position = 0x50000007, seeked = 0x50000008;
        if (data.lpData && data.cbData >= sizeof(wchar_t) && data.cbData <= 128 &&
            (data.dwData == position || (context->trace &&
            (data.dwData == connect || data.dwData == load || data.dwData == mode || data.dwData == seeked)))) {
            const std::wstring payload(static_cast<const wchar_t*>(data.lpData), data.cbData / sizeof(wchar_t));
            if (data.dwData == position) {
                ++context->positionReceipts;
                context->nativePosition = std::wcstod(payload.c_str(), nullptr);
            }
            if (context->trace)
                std::wcerr << L"MPC_NATIVE t=" << GetTickCount64() << L" message=" << (data.dwData-connect)
                    << L" value=" << payload.c_str() << std::endl;
        }
        return TRUE;
    }
    return DefWindowProcW(window, message, wp, lp);
}
void pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message != WM_QUIT) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
}
void check(bool condition, const char* description) { if (!condition) throw std::runtime_error(description); }
template<class Predicate> media::Snapshot waitFor(media::PlaybackController& playback, Predicate condition,
    const char* description, std::chrono::milliseconds timeout = 15s) {
    auto deadline = std::chrono::steady_clock::now() + timeout;
    media::Snapshot state;
    do {
        pump(); state = playback.poll();
        if (condition(state)) return state;
        if (state.status == media::Status::error) {
            std::wcerr << L"native error: " << state.error << std::endl;
            throw std::runtime_error(description);
        }
        std::this_thread::sleep_for(15ms);
    } while (std::chrono::steady_clock::now() < deadline);
    std::wcerr << L"last status=" << static_cast<int>(state.status) << L" pos=" << state.position
        << L" volume=" << state.volume << L" mute=" << state.muted << L" rate=" << state.rate
        << L" restoring=" << playback.restoring() << std::endl;
    throw std::runtime_error(description);
}
struct ProcessWatch {
    HANDLE handle = nullptr;
    explicit ProcessWatch(DWORD id) { if (id) handle = OpenProcess(SYNCHRONIZE, FALSE, id); }
    ~ProcessWatch() { if (handle) CloseHandle(handle); }
    bool exited() const { return !handle || WaitForSingleObject(handle, 0) == WAIT_OBJECT_0; }
};
}
int wmain(int argc, wchar_t** argv) {
    if (argc != 2) { std::cerr << "Usage: playback_controller_smoke <project-root>\n"; return 2; }
    HWND window = nullptr;
    try {
        const std::filesystem::path root = std::filesystem::absolute(argv[1]);
        Context context;
        media::PlaybackController playback(root);
        context.playback = &playback;
        WNDCLASSW type{}; type.hInstance = GetModuleHandleW(nullptr); type.lpfnWndProc = windowProc;
        type.lpszClassName = L"FluentMediaControllerRegression";
        RegisterClassW(&type);
        window = CreateWindowExW(0, type.lpszClassName, L"Native controller regression", WS_OVERLAPPEDWINDOW,
            0, 0, 640, 400, nullptr, nullptr, type.hInstance, &context);
        HWND video = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
            0, 0, 640, 360, window, nullptr, type.hInstance, nullptr);
        check(window && video, "native windows");
        const auto file = (root / L"tests" / L"media" / L"multitrack-test.mkv").wstring();
        check(std::filesystem::exists(file), "licensed synthetic fixture missing");
        std::wstring error;
        playback.volume(37); playback.mute(true); playback.rate(1.25);
        check(playback.open(file, video, window, L"vlc", error), "initial VLC accepted");
        waitFor(playback, [&](const auto& s) { return s.status == media::Status::playing && !playback.restoring(); }, "initial VLC playing");
        playback.pause(); playback.seek(4);
        waitFor(playback, [&](const auto& s) { return s.status == media::Status::paused && std::abs(s.position - 4) < .5; }, "initial pause seek");
        const auto* unchanged = playback.backend();
        check(!playback.switchBackend(L"unverified-auto-hdr", error) && playback.backend() == unchanged,
            "invalid choice replaced active backend");
        for (const auto* choice : {L"mpc", L"vlc", L"mpc", L"vlc"}) {
            ProcessWatch previous(playback.backend() ? playback.backend()->ownedProcessId() : 0);
            const auto beforeGeneration = playback.generation();
            const double requestedPosition = playback.poll().position;
            check(playback.switchBackend(choice, error), "switch accepted");
            check(playback.generation() > beforeGeneration, "generation changed");
            check(previous.exited(), "old owned MPC process survived handoff");
            check(playback.backend() && std::wstring(playback.backend()->id()) == choice, "single new backend identity");
            auto state = waitFor(playback, [&](const auto& s) {
                return !playback.restoring() && s.status == media::Status::paused && s.volume == 37 && s.muted &&
                    std::abs(s.rate - 1.25) < .01 && std::abs(s.position - 4) < .75;
            }, "handoff did not preserve paused position/volume/mute/rate");
            if (std::wstring_view(choice) == L"mpc") {
                const auto priorReceipts = context.positionReceipts;
                state = waitFor(playback, [&](const auto& s) {
                    return context.positionReceipts > priorReceipts && s.status == media::Status::paused &&
                        std::abs(s.position - context.nativePosition) <= .001;
                }, "a fresh paused native clock was not received");
            } else {
                // libVLC first returns the demux seek time, then the actual
                // decoded presentation time. A frame boundary can separate them.
                auto unchangedSince = std::chrono::steady_clock::now();
                double anchor = state.position;
                state = waitFor(playback, [&](const auto& s) {
                    check(s.status == media::Status::paused &&
                        std::abs(s.position - requestedPosition) < .1, "VLC moved while settling its paused picture");
                    if (s.position != anchor) {
                        anchor = s.position;
                        unchangedSince = std::chrono::steady_clock::now();
                    }
                    return std::chrono::steady_clock::now() - unchangedSince >= 300ms;
                }, "VLC paused picture never settled", 2s);
            }
            check(std::abs(state.position - requestedPosition) < .1, "settled handoff position missed its target");
            // A queued speed change used to resume MPC after it first acknowledged Pause.
            const auto until = std::chrono::steady_clock::now() + 750ms;
            const double pausedPicture = state.position;
            do {
                pump(); state = playback.poll();
                check(state.status == media::Status::paused && std::abs(state.position - pausedPicture) <= .001,
                    "paused handoff resumed after acknowledgement");
                std::this_thread::sleep_for(15ms);
            } while (std::chrono::steady_clock::now() < until);
            std::wcout << L"SWITCH_PASS engine=" << choice << L" pos=" << state.position << L" volume="
                << state.volume << L" mute=" << state.muted << L" rate=" << state.rate << L" paused=1 oldProcessExited=1" << std::endl;
        }
        check(playback.switchBackend(L"mpc", error), "switch for superseded pause");
        waitFor(playback, [&](const auto& s) {
            return playback.restoring() && s.status == media::Status::playing;
        }, "queued handoff pause was not observed");
        playback.play();
        waitFor(playback, [&](const auto& s) {
            return !playback.restoring() && s.status == media::Status::playing && s.position > 4.6;
        }, "later Play was lost behind a posted handoff Pause");
        playback.pause();
        waitFor(playback, [](const auto& s) {return s.status == media::Status::paused;}, "pause after supersession");
        playback.seek(4);
        waitFor(playback, [](const auto& s) {return std::abs(s.position - 4) < .15;}, "restore fixture position");
        std::cout << "SUPERSEDED_HANDOFF_PAUSE_PASS" << std::endl;
        for (const auto* choice : {L"directshow", L"vlc", L"directshow", L"vlc"}) {
            check(playback.switchBackend(choice, error), "directshow switch accepted");
            auto state = waitFor(playback, [&](const auto& s) {
                return !playback.restoring() && s.status == media::Status::paused && s.volume == 37 && s.muted &&
                    std::abs(s.rate - 1.25) < .01 && std::abs(s.position - 4) < .75;
            }, "DirectShow handoff did not preserve paused position/volume/mute/rate");
            check(playback.backend() && std::wstring(playback.backend()->id()) == choice &&
                playback.backend()->ownedProcessId() == 0, "in-process backend identity/ownership");
            std::wcout << L"DIRECTSHOW_SWITCH_PASS engine=" << choice << L" pos=" << state.position
                << L" volume=" << state.volume << L" mute=" << state.muted << L" rate=" << state.rate << L" paused=1" << std::endl;
        }
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
        check(playback.switchBackend(L"directshow", error), "rapid paused seek handoff accepted");
        playback.seek(6.25);
        waitFor(playback, [&](const auto& s) { return playback.restoring() && s.status == media::Status::paused; },
            "pending paused graph did not enter restore");
        check(playback.switchBackend(L"vlc", error), "replace graph during pending paused seek");
        waitFor(playback, [&](const auto& s) { return !playback.restoring() && s.status == media::Status::paused &&
            std::abs(s.position - 6.25) < .1; }, "rapid replacement lost the latest paused seek");
        playback.seek(4);
        waitFor(playback, [&](const auto& s) { return s.status == media::Status::paused &&
            std::abs(s.position - 4) < .1; }, "rapid replacement fixture reset");
        std::cout << "PENDING_PAUSED_SEEK_SWITCH_PASS" << std::endl;
        check(playback.switchBackend(L"directshow", error), "quarantine directshow accepted");
        auto heldState = waitFor(playback, [&](const auto& s) { return !playback.restoring() &&
            s.status == media::Status::paused && std::abs(s.position - 4) < .1; }, "quarantine graph ready");
        std::cout << "QUARANTINE_PAUSED_CLOCK " << heldState.position << std::endl;
        auto* held = playback.backend();
        media::directShowTestHold(*held, 10500);
        waitFor(playback, [&](const auto&) { return media::directShowTestIsHolding(*held); }, "graph hold not entered");
        const auto cleanupBegin = std::chrono::steady_clock::now();
        check(!playback.switchBackend(L"vlc", error), "unfinished graph cleanup allowed replacement");
        const double cleanupSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now()-cleanupBegin).count();
        check(cleanupSeconds >= 7.5 && cleanupSeconds < 10.5 && !error.empty(), "bounded shutdown timeout not observed");
        check(playback.backend() == held && playback.poll().status == media::Status::error,
            "unfinished graph was destroyed/hidden instead of quarantined");
        check(!playback.switchBackend(L"mpc", error) && playback.backend() == held,
            "second replacement bypassed cleanup quarantine");
        playback.play(); check(playback.backend() == held, "play bypassed quarantine");
        const auto cleanupDeadline = std::chrono::steady_clock::now()+8s;
        while(playback.backend() && std::chrono::steady_clock::now()<cleanupDeadline) {
            pump();playback.poll();std::this_thread::sleep_for(15ms);
        }
        check(!playback.backend(), "finished graph not released by cleanup poll");
        check(playback.switchBackend(L"vlc", error), "retry after completed cleanup rejected");
        waitFor(playback, [&](const auto& s) { return !playback.restoring() && s.status == media::Status::paused &&
            s.volume == 37 && s.muted && std::abs(s.rate-1.25)<.01 && std::abs(s.position-4)<.75; }, "cleanup retry lost preserved state");
        std::cout << "REAL_GRAPH_QUARANTINE_RECOVERY_PASS" << std::endl;
#endif
        check(playback.switchBackend(L"mpc", error), "pending controls switch");
        playback.seek(6); playback.volume(28); playback.mute(true); playback.rate(1.5); playback.pause();
        waitFor(playback, [&](const auto& s) { return !playback.restoring() && s.status == media::Status::paused &&
            s.volume == 28 && s.muted && std::abs(s.rate - 1.5) < .01 && std::abs(s.position - 6) < .75; }, "newer user controls lost during restore");
        std::cout << "PENDING_CONTROLS_PASS" << std::endl;
        check(playback.switchBackend(L"vlc", error), "rapid switch step1");
        check(playback.switchBackend(L"mpc", error), "rapid switch step2");
        ProcessWatch cancelled(playback.backend()->ownedProcessId());
        check(playback.switchBackend(L"vlc", error), "rapid switch step3");
        check(cancelled.exited(), "cancelled MPC survived");
        waitFor(playback, [&](const auto& s) { return !playback.restoring() && s.status == media::Status::paused &&
            s.volume == 28 && s.muted && std::abs(s.rate - 1.5) < .01 && std::abs(s.position - 6) < .75; }, "rapid handoff lost state");
        std::cout << "RAPID_HANDOFF_PASS" << std::endl;
        const auto missing = (root / L"tests" / L"media" / L"does-not-exist-controller-regression.mkv").wstring();
        check(!playback.open(missing, video, window, L"vlc", error), "missing local VLC file accepted");
        check(!playback.backend() && playback.poll().status == media::Status::error && !playback.restoring(), "failed open retained backend/restore");
        std::cout << "FAILED_OPEN_CLEANUP_PASS" << std::endl;
        check(playback.open(missing, video, window, L"mpc", error), "asynchronous MPC error accepted");
        ProcessWatch failed(playback.backend()->ownedProcessId());
        waitFor(playback, [&](const auto& s) { return s.status == media::Status::error && !playback.backend() &&
            !playback.restoring(); }, "asynchronous MPC failure did not clear backend");
        check(failed.exited(), "failed MPC open retained owned process");
        std::cout << "ASYNC_FAILED_OPEN_CLEANUP_PASS" << std::endl;
        check(playback.open(file, video, window, L"mpc", error), "stop-opening accepted");
        ProcessWatch stopped(playback.backend()->ownedProcessId());
        playback.stop();
        check(!playback.backend() && !playback.restoring() && playback.poll().status == media::Status::stopped, "stop during open did not cancel");
        check(stopped.exited(), "stop-opening owned process survived");
        playback.play();
        waitFor(playback, [&](const auto& s) { return !playback.restoring() && s.status == media::Status::playing &&
            s.volume == 28 && s.muted && std::abs(s.rate - 1.5) < .01; }, "replay after cancel lost controls");
        std::cout << "CANCEL_AND_REPLAY_PASS" << std::endl;
        playback.stop();
        waitFor(playback, [&](const auto& s) { return s.status == media::Status::stopped; }, "normal stop");
        ProcessWatch stoppedGraph(playback.backend()->ownedProcessId());
        check(playback.switchBackend(L"vlc", error), "stopped engine selection");
        check(!playback.backend() && !playback.restoring() && playback.poll().status == media::Status::stopped &&
            playback.poll().position == 0 && stoppedGraph.exited(), "switching a stopped source restarted decoding");
        playback.play();
        auto resumed = waitFor(playback, [&](const auto& s) { return !playback.restoring() && s.status == media::Status::playing; }, "explicit replay after stopped engine selection");
        check(resumed.muted && resumed.volume == 28 && std::abs(resumed.rate - 1.5) < .01, "stopped selection lost controls");
        std::cout << "STOPPED_SELECTION_STAYS_IDLE_PASS" << std::endl;
        playback.seek(std::max(0.0, resumed.duration - .15));
        waitFor(playback, [&](const auto& s) { return s.status == media::Status::ended; }, "VLC fixture EOF");
        check(playback.switchBackend(L"mpc", error), "ended engine selection");
        check(!playback.backend() && !playback.restoring() && playback.poll().status == media::Status::ended,
            "switching an ended source restarted playback");
        playback.play();
        waitFor(playback, [&](const auto& s) { return !playback.restoring() && s.status == media::Status::playing &&
            s.muted && s.volume == 28 && std::abs(s.rate - 1.5) < .01; }, "explicit replay after EOF engine selection");
        std::cout << "ENDED_SELECTION_STAYS_IDLE_PASS" << std::endl;
        COPYDATASTRUCT forged{}; const wchar_t fakeVolume[] = L"99";
        forged.dwData = 0x5000000E; forged.cbData = sizeof(fakeVolume); forged.lpData = const_cast<wchar_t*>(fakeVolume);
        check(!playback.copyData(window, forged), "foreign IPC sender accepted");
        std::cout << "FOREIGN_IPC_REJECTED_PASS" << std::endl;
        ProcessWatch last(playback.backend()->ownedProcessId());
        playback.shutdown();
        check(!playback.backend() && playback.poll().status == media::Status::stopped && !playback.restoring(), "shutdown state");
        check(last.exited(), "owned MPC process survived shutdown");
        std::unique_ptr<ProcessWatch> destructed;
        {
            media::PlaybackController scoped(root);
            context.playback = &scoped;
            scoped.mute(true);
            check(scoped.open(file, video, window, L"mpc", error), "destructor cleanup accepted");
            destructed = std::make_unique<ProcessWatch>(scoped.backend()->ownedProcessId());
        }
        context.playback = &playback;
        check(destructed->exited(), "destructor retained owned MPC process");
        std::cout << "DESTRUCTOR_CLEANUP_PASS" << std::endl;
        DestroyWindow(window); window = nullptr;
        std::cout << "PLAYBACK_CONTROLLER_SMOKE_PASS" << std::endl;
        return 0;
    } catch (const std::exception& failure) {
        if (window) DestroyWindow(window);
        std::cerr << "PLAYBACK_CONTROLLER_SMOKE_FAIL " << failure.what() << std::endl; return 1;
    }
}

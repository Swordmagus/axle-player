#include "self_test.h"
#include "../src/backend.h"
#include "../src/vlc_backend.h"
#include <tlhelp32.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace media {
namespace {
struct Check { std::wstring name, backend, status, detail; };
struct Context { Backend* active = nullptr; };
struct FileState { bool exists = false; bool readable = true; std::string data; };
struct ProcessState { DWORD id = 0; unsigned long long created = 0; std::wstring name; };
using DisplayState = std::map<std::wstring, std::wstring>;

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    int length = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(length, '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), length, nullptr, nullptr);
    return result;
}
std::string json(const std::wstring& value) {
    std::ostringstream out; out << '"';
    for (unsigned char ch : utf8(value)) {
        switch (ch) {
        case '"': out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (ch < 32) out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(ch) << std::dec;
            else out << ch;
        }
    }
    out << '"'; return out.str();
}
std::wstring utcNow() {
    SYSTEMTIME time{}; GetSystemTime(&time);
    wchar_t buffer[40]{};
    swprintf(buffer, 40, L"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds);
    return buffer;
}
void pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message != WM_QUIT) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
}
void pumpFor(DWORD milliseconds, Backend* backend = nullptr) {
    ULONGLONG end = GetTickCount64() + milliseconds;
    while (GetTickCount64() < end) { pump(); if (backend) backend->poll(); Sleep(10); }
    pump();
}
bool waitUntil(const std::function<bool()>& condition, DWORD timeoutMs = 6000) {
    ULONGLONG end = GetTickCount64() + timeoutMs;
    do { pump(); if (condition()) return true; Sleep(15); } while (GetTickCount64() < end);
    pump(); return condition();
}
LRESULT CALLBACK controllerProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* context = reinterpret_cast<Context*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_COPYDATA && context && context->active && lparam) {
        return context->active->copyData(reinterpret_cast<HWND>(wparam), *reinterpret_cast<COPYDATASTRUCT*>(lparam)) ? TRUE : FALSE;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
FileState readState(const std::filesystem::path& path) {
    FileState result;
    std::error_code error;
    result.exists = std::filesystem::exists(path, error);
    if (error) { result.readable = false; return result; }
    if (!result.exists) return result;
    std::ifstream input(path, std::ios::binary);
    result.readable = static_cast<bool>(input);
    if (input) result.data.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return result;
}
unsigned long long processCreated(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
    ULARGE_INTEGER number{}; number.LowPart = created.dwLowDateTime; number.HighPart = created.dwHighDateTime;
    return number.QuadPart;
}
std::vector<ProcessState> existingPlayers() {
    std::vector<ProcessState> result;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return result;
    PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) do {
        if (_wcsicmp(entry.szExeFile, L"vlc.exe") && _wcsicmp(entry.szExeFile, L"mpc-hc64.exe") && _wcsicmp(entry.szExeFile, L"mpc-hc.exe")) continue;
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.th32ProcessID);
        if (process) { result.push_back({entry.th32ProcessID, processCreated(process), entry.szExeFile}); CloseHandle(process); }
    } while (Process32NextW(snapshot, &entry));
    CloseHandle(snapshot); return result;
}
bool isSameRunningProcess(const ProcessState& state) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, state.id);
    if (!process) return false;
    bool same = WaitForSingleObject(process, 0) == WAIT_TIMEOUT && processCreated(process) == state.created;
    CloseHandle(process); return same;
}
DisplayState displayState() {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return {};
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS) return {};
    DisplayState result;
    for (UINT32 i = 0; i < pathCount; ++i) {
        const auto& target = paths[i].targetInfo;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO info{};
        info.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
        info.header.size = sizeof(info); info.header.adapterId = target.adapterId; info.header.id = target.id;
        if (DisplayConfigGetDeviceInfo(&info.header) == ERROR_SUCCESS) {
            std::wstring key = std::to_wstring(target.adapterId.HighPart) + L":" + std::to_wstring(target.adapterId.LowPart) + L":" + std::to_wstring(target.id);
            result[key] = std::to_wstring(info.value) + L":" + std::to_wstring(info.colorEncoding) + L":" + std::to_wstring(info.bitsPerColorChannel);
        }
    }
    return result;
}
std::wstring describe(const Snapshot& snapshot) {
    std::wostringstream out;
    out << L"status=" << static_cast<int>(snapshot.status) << L", position=" << snapshot.position << L"s, duration=" << snapshot.duration << L"s";
    if (!snapshot.error.empty()) out << L", error=" << snapshot.error;
    return out.str();
}
bool pngFrame(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    unsigned char bytes[24]{}; input.read(reinterpret_cast<char*>(bytes), sizeof(bytes));
    const unsigned char magic[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (input.gcount() < 24 || !std::equal(std::begin(magic), std::end(magic), bytes)) return false;
    auto big = [&](int offset) { return (static_cast<unsigned>(bytes[offset]) << 24) | (static_cast<unsigned>(bytes[offset + 1]) << 16) | (static_cast<unsigned>(bytes[offset + 2]) << 8) | bytes[offset + 3]; };
    return big(16) == 640 && big(20) == 360;
}
}

int runSelfTests(const std::filesystem::path& root, const std::filesystem::path& reportPath) {
    const std::wstring started = utcNow();
    std::vector<Check> checks;
    auto add = [&](const std::wstring& name, const std::wstring& backend, bool passed, const std::wstring& detail) {
        checks.push_back({name, backend, passed ? L"pass" : L"fail", detail});
    };
    std::map<std::wstring, FileState> vlcBefore;
    wchar_t appData[32768]{};
    DWORD appDataLength = GetEnvironmentVariableW(L"APPDATA", appData, 32768);
    if (appDataLength > 0 && appDataLength < 32768) {
        for (const auto* name : {L"vlcrc", L"vlc-qt-interface.ini"}) vlcBefore[name] = readState(std::filesystem::path(appData) / L"vlc" / name);
    }
    const auto originalPlayers = existingPlayers();
    const auto displayBefore = displayState();
    Context context;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass{}; windowClass.hInstance = instance; windowClass.lpfnWndProc = controllerProc; windowClass.lpszClassName = L"FluentMediaNativeSelfTest";
    RegisterClassW(&windowClass);
    HWND controller = CreateWindowExW(0, windowClass.lpszClassName, L"Native player self-test", WS_OVERLAPPEDWINDOW, 0, 0, 640, 400, nullptr, nullptr, instance, &context);
    HWND video = controller ? CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 640, 360, controller, nullptr, instance, nullptr) : nullptr;
    add(L"native-window", L"shell", controller && video, L"Created hidden Win32 controller and video child; no WPF/.NET UI.");
    if (controller && video) {
        for (const std::wstring backendId : {L"vlc", L"mpc"}) {
            std::unique_ptr<Backend> backend;
            try {
                backend = backendId == L"vlc" ? makeVlc(root / L"runtimes" / L"vlc-x64") : makeMpc(root / L"runtimes" / L"mpc-hc-x64", root / L"config" / L"mpc-self-test");
                context.active = backend.get();
                if (backendId == L"vlc") {
                    auto* vlc = static_cast<VlcBackend*>(backend.get());
                    add(L"lazy-runtime", backendId, !vlc->hasNativeInstance() && !vlc->hasNativePlayer(), L"Constructing an inactive VLC backend does not create a native decoder instance/player.");
                }
                std::wstring error;
                auto openFile = [&](const wchar_t* file) {
                    error.clear();
                    bool accepted = backend->open((root / L"tests" / L"media" / file).wstring(), video, controller, error);
                    return accepted && waitUntil([&] { auto state = backend->poll(); return (state.status == Status::playing || state.status == Status::paused) && state.duration > 15.0; }, 18000);
                };
                bool opened = openFile(L"sdr-test.mp4");
                add(L"open", backendId, opened, error.empty() ? describe(backend->poll()) : error);
                if (opened) {
                    backend->play();
                    double startPosition = backend->poll().position;
                    bool advancing = waitUntil([&] { auto state = backend->poll(); return state.status == Status::playing && state.position > startPosition + 0.15; }, 7000);
                    add(L"play", backendId, advancing, describe(backend->poll()));
                    if (backendId == L"vlc") {
                        std::filesystem::create_directories(reportPath.parent_path());
                        auto frame = reportPath.parent_path() / L"vlc-sdr-frame.png";
                        bool requested = backend->snapshot(frame.wstring());
                        bool captured = requested && waitUntil([&] { return pngFrame(frame); });
                        add(L"video-frame", backendId, captured, L"Native snapshot produced a 640x360 PNG from the SDR video; this verifies a decoded frame, not monitor colour accuracy.");
                        add(L"runtime-version", backendId, !static_cast<VlcBackend*>(backend.get())->nativeVersion().empty(), static_cast<VlcBackend*>(backend.get())->nativeVersion());
                    }

                    backend->pause();
                    bool paused = waitUntil([&] { return backend->poll().status == Status::paused; });
                    pumpFor(300, backend.get());
                    double pausedPosition = backend->poll().position;
                    pumpFor(650, backend.get());
                    double pausedDrift = std::abs(backend->poll().position - pausedPosition);
                    add(L"pause", backendId, paused && pausedDrift < 0.35, L"Paused position drift: " + std::to_wstring(pausedDrift) + L"s.");

                    backend->seek(5.0);
                    bool sought = waitUntil([&] { return std::abs(backend->poll().position - 5.0) < 0.8; });
                    add(L"seek", backendId, sought, describe(backend->poll()));

                    backend->volume(37);
                    bool volume = waitUntil([&] { return backend->poll().volume == 37; });
                    add(L"volume", backendId, volume, L"Observed backend volume: " + std::to_wstring(backend->poll().volume));
                    backend->mute(true);
                    bool muted = waitUntil([&] { return backend->poll().muted; });
                    backend->mute(false);
                    bool unmuted = waitUntil([&] { return !backend->poll().muted; });
                    add(L"mute", backendId, muted && unmuted, L"Observed both mute and unmute states.");

                    backend->seek(2.0); backend->rate(2.0); backend->play();
                    bool rateAccepted = waitUntil([&] { auto state = backend->poll(); return state.status == Status::playing && std::abs(state.rate - 2.0) < 0.05 && state.position > 2.1; });
                    double rateStart = backend->poll().position;
                    ULONGLONG rateWallStart = GetTickCount64(); pumpFor(1800, backend.get());
                    double mediaAdvance = backend->poll().position - rateStart;
                    double wallAdvance = (GetTickCount64() - rateWallStart) / 1000.0;
                    double measuredRate = wallAdvance > 0 ? mediaAdvance / wallAdvance : 0;
                    add(L"rate", backendId, rateAccepted && measuredRate > 1.45 && measuredRate < 2.7, L"2x request; observed media/wall progression ratio: " + std::to_wstring(measuredRate));
                    backend->rate(1.0);

                    backend->stop();
                    bool stopped = waitUntil([&] { return backend->poll().status == Status::stopped; });
                    add(L"stop", backendId, stopped, describe(backend->poll()));
                    bool reopened = openFile(L"sdr-test.mp4");
                    add(L"reopen", backendId, reopened, describe(backend->poll()));

                    bool audioOpened = openFile(L"audio-test.wav");
                    double audioStart = backend->poll().position;
                    bool audioProgress = audioOpened && waitUntil([&] { return backend->poll().position > audioStart + 0.15; }, 7000);
                    add(L"audio-open", backendId, audioProgress, L"PCM WAV playback: " + describe(backend->poll()));

                    bool hdrOpened = openFile(L"hdr10-test.mkv");
                    double hdrStart = backend->poll().position;
                    bool hdrProgress = hdrOpened && waitUntil([&] { return backend->poll().position > hdrStart + 0.15; }, 7000);
                    add(L"hdr10-readiness", backendId, hdrProgress, L"Synthetic HEVC Main10/PQ file opens and advances. Clock/audio progression alone is not proof of rendered HDR pixels or output accuracy.");
                    if (backendId == L"vlc") {
                        auto frame = reportPath.parent_path() / L"vlc-hdr10-frame.png";
                        bool requested = backend->snapshot(frame.wstring());
                        bool captured = requested && waitUntil([&] { return pngFrame(frame); });
                        add(L"hdr10-video-frame", backendId, captured, L"Native snapshot produced a 640x360 frame from the HEVC Main10/PQ file. Captured PNG is not evidence of on-panel HDR signalling or colour accuracy.");
                    }

                    bool multiOpened = openFile(L"multitrack-test.mkv");
                    std::vector<Track> audioTracks;
                    bool audioList = multiOpened && waitUntil([&] { audioTracks = backend->audioTracks(); return std::count_if(audioTracks.begin(), audioTracks.end(), [](const Track& track) { return track.id >= 0; }) >= 2; });
                    std::vector<Track> realAudio;
                    for (const auto& track : audioTracks) if (track.id >= 0) realAudio.push_back(track);
                    bool audioSelected = false;
                    if (audioList) {
                        int requested = realAudio[1].id; backend->audioTrack(requested);
                        audioSelected = waitUntil([&] { auto tracks = backend->audioTracks(); return std::any_of(tracks.begin(), tracks.end(), [&](const Track& track) { return track.id == requested && track.selected; }); });
                    }
                    add(L"audio-track", backendId, audioList && audioSelected, L"Two real audio tracks listed and second track selected through backend state.");
                    std::vector<Track> subtitles;
                    bool subtitleList = multiOpened && waitUntil([&] { subtitles = backend->subtitleTracks(); return std::any_of(subtitles.begin(), subtitles.end(), [](const Track& track) { return track.id >= 0; }); });
                    bool subtitleSelected = false;
                    if (subtitleList) {
                        auto selected = std::find_if(subtitles.begin(), subtitles.end(), [](const Track& track) { return track.id >= 0; });
                        int requested = selected->id; backend->subtitleTrack(requested);
                        subtitleSelected = waitUntil([&] { auto tracks = backend->subtitleTracks(); return std::any_of(tracks.begin(), tracks.end(), [&](const Track& track) { return track.id == requested && track.selected; }); });
                    }
                    add(L"subtitle-track", backendId, subtitleList && subtitleSelected, L"Embedded SRT track listed and selected through backend state; visual subtitle rendering still needs manual QA.");
                }
                DWORD childId = backend->ownedProcessId();
                HANDLE child = childId ? OpenProcess(SYNCHRONIZE, FALSE, childId) : nullptr;
                backend->shutdown();
                bool stoppedAfterShutdown = backend->poll().status == Status::stopped;
                if (backendId == L"vlc") {
                    auto* vlc = static_cast<VlcBackend*>(backend.get());
                    stoppedAfterShutdown = stoppedAfterShutdown && !vlc->hasNativeInstance() && !vlc->hasNativePlayer();
                }
                bool childExited = !child || waitUntil([&] { return WaitForSingleObject(child, 0) != WAIT_TIMEOUT; }, 8000);
                if (child) CloseHandle(child);
                add(L"shutdown", backendId, stoppedAfterShutdown && childExited,
                    childId ? L"Owned MPC process " + std::to_wstring(childId) + L" exited; backend stopped." : L"LibVLC instance and player pointers released and backend stopped. No external VLC process used.");
                backend.reset(); context.active = nullptr; pumpFor(100);
            } catch (const std::exception& exception) {
                std::string message = exception.what();
                add(L"exception", backendId, false, std::wstring(message.begin(), message.end()));
                if (backend) { backend->shutdown(); backend.reset(); }
                context.active = nullptr;
            } catch (...) {
                add(L"exception", backendId, false, L"Unhandled C++ exception while testing backend.");
                if (backend) { backend->shutdown(); backend.reset(); }
                context.active = nullptr;
            }
        }
        DestroyWindow(video); DestroyWindow(controller);
    }
    bool normalVlcUnchanged = true;
    for (const auto& [name, before] : vlcBefore) {
        auto after = readState(std::filesystem::path(appData) / L"vlc" / name);
        bool same = before.readable && after.readable && before.exists == after.exists && before.data == after.data;
        normalVlcUnchanged = normalVlcUnchanged && same;
        add(L"normal-vlc-" + name, L"preservation", same, L"Compared normal VLC config existence and bytes before/after; contents are not included in the report.");
    }
    bool externalPlayersPreserved = true;
    for (const auto& player : originalPlayers) {
        bool same = isSameRunningProcess(player); externalPlayersPreserved = externalPlayersPreserved && same;
        add(L"external-process-" + std::to_wstring(player.id), L"preservation", same, player.name + L" existing before test remains alive with the same creation time.");
    }
    const auto displayAfter = displayState();
    bool displayObserved = !displayBefore.empty() && !displayAfter.empty();
    bool displayUnchanged = displayObserved && displayBefore == displayAfter;
    checks.push_back({L"display-state", L"preservation", displayObserved ? (displayUnchanged ? L"pass" : L"fail") : L"skip", displayObserved ? L"Read-only active display advanced-colour flags, colour encoding and bit depth compared before/after." : L"Windows did not expose advanced-colour state; no HDR switch was requested, but equality could not be observed."});
    checks.push_back({L"dolby-vision-fel", L"both", L"skip", L"No independently validated Dolby Vision Profile 7 FEL fixture. Native DV/FEL fidelity is not claimed."});
    checks.push_back({L"atmos-bitstream", L"both", L"skip", L"Synthetic fixtures have AAC/PCM only; Atmos transport and receiver output need a suitable source and HDMI receiver."});
    checks.push_back({L"visual-acceptance", L"shell", L"skip", L"Hidden integration tests do not prove visible rendering, WMP pixel parity or UI accessibility."});
    bool passed = std::none_of(checks.begin(), checks.end(), [](const Check& check) { return check.status == L"fail"; });
    std::error_code error; if (reportPath.has_parent_path()) std::filesystem::create_directories(reportPath.parent_path(), error);
    std::ofstream output(reportPath, std::ios::binary);
    if (!output) return 3;
    output << "{\n\"schemaVersion\":1,\n\"startedUtc\":" << json(started) << ",\n\"completedUtc\":" << json(utcNow()) << ",\n\"status\":" << json(passed ? L"pass" : L"fail") << ",\n\"tests\":[\n";
    for (size_t i = 0; i < checks.size(); ++i) {
        const auto& check = checks[i];
        if (i) output << ",\n";
        output << "{\"name\":" << json(check.name) << ",\"backend\":" << json(check.backend) << ",\"status\":" << json(check.status) << ",\"detail\":" << json(check.detail) << "}";
    }
    output << "\n],\n\"preservation\":{\"normalVlcUnchanged\":" << (normalVlcUnchanged ? "true" : "false") << ",\"externalPlayersPreserved\":" << (externalPlayersPreserved ? "true" : "false");
    if (displayObserved) output << ",\"displayStateUnchanged\":" << (displayUnchanged ? "true" : "false");
    output << "},\n\"limitations\":[\"Functional integration evidence only. No colourimeter, HDMI analyser, Atmos receiver or visual pixel comparison was used.\",\"No global HDR, NVIDIA, monitor or colour-profile settings were intentionally changed.\"]\n}\n";
    return output.good() ? (passed ? 0 : 1) : 3;
}
}

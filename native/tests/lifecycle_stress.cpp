#include "playback_controller.h"
#include <objbase.h>
#include <psapi.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;
namespace {
struct Context { media::PlaybackController *playback = nullptr; };
struct Metrics {
  unsigned long long privateBytes = 0, workingSetBytes = 0;
  DWORD handles = 0, gdi = 0, user = 0;
  bool valid = false;
};
struct Cycle {
  std::wstring backend, fixture, error;
  int index = 0;
  DWORD ownedPid = 0;
  bool ownedExited = true, pass = false;
  ULONGLONG openReturnMs = 0, readyMs = 0, shutdownMs = 0, elapsedMs = 0;
  Metrics metrics;
};
ULONGLONG deadline = 0;
LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) {
  if (message == WM_NCCREATE)
    SetWindowLongPtrW(window, GWLP_USERDATA,
                     reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams));
  auto context = reinterpret_cast<Context *>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (message == WM_COPYDATA && context && context->playback && lp)
    return context->playback->copyData(reinterpret_cast<HWND>(wp),
                                       *reinterpret_cast<COPYDATASTRUCT *>(lp));
  return DefWindowProcW(window, message, wp, lp);
}
void pump() {
  MSG message{};
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
    if (message.message != WM_QUIT) { TranslateMessage(&message); DispatchMessageW(&message); }
}
bool waitFor(const std::function<bool()> &condition, DWORD milliseconds) {
  ULONGLONG until = std::min(deadline, GetTickCount64() + milliseconds);
  do { pump(); if (condition()) return true; Sleep(10); } while (GetTickCount64() < until);
  return false;
}
bool settle(DWORD milliseconds) {
  ULONGLONG until = GetTickCount64() + milliseconds;
  while (GetTickCount64() < until && GetTickCount64() < deadline) { pump(); Sleep(10); }
  return GetTickCount64() >= until;
}
Metrics resources() {
  Metrics result;
  PROCESS_MEMORY_COUNTERS_EX memory{};
  memory.cb = sizeof(memory);
  result.valid = GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&memory),
                                      sizeof(memory)) && GetProcessHandleCount(GetCurrentProcess(), &result.handles);
  result.privateBytes = memory.PrivateUsage;
  result.workingSetBytes = memory.WorkingSetSize;
  result.gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
  result.user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
  return result;
}
std::string utf8(const std::wstring &text) {
  int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string result(size, 0);
  WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
  return result;
}
std::string json(const std::wstring &text) {
  std::string result = "\"";
  for (unsigned char c : utf8(text)) {
    if (c == '"' || c == '\\') result += '\\';
    if (c == '\n') result += "\\n";
    else if (c == '\r') result += "\\r";
    else if (c >= 32) result += static_cast<char>(c);
  }
  return result + '"';
}
void metricsJson(std::ostream &out, const Metrics &value) {
  out << "{\"valid\":" << (value.valid ? "true" : "false") << ",\"privateBytes\":" << value.privateBytes
      << ",\"workingSetBytes\":" << value.workingSetBytes << ",\"handleCount\":" << value.handles
      << ",\"gdiObjects\":" << value.gdi << ",\"userObjects\":" << value.user << '}';
}
void save(const fs::path &file, const Metrics &baseline, const std::vector<Cycle> &cycles, bool complete,
          const std::wstring &error, int requested) {
  std::ofstream out(file, std::ios::trunc);
  out << "{\n\"schemaVersion\":1,\"test\":\"bounded-lifecycle-resource-stress\",\"status\":"
      << json(complete && error.empty() ? L"pass" : L"incomplete-or-fail")
      << ",\"requestedCyclesPerBackend\":" << requested << ",\"baseline\":";
  metricsJson(out, baseline);
  out << ",\"error\":" << json(error) << ",\"cycles\":[\n";
  for (size_t i = 0; i < cycles.size(); ++i) {
    if (i) out << ",\n";
    const auto &cycle = cycles[i];
    out << "{\"backend\":" << json(cycle.backend) << ",\"cycle\":" << cycle.index
        << ",\"fixture\":" << json(cycle.fixture) << ",\"status\":" << json(cycle.pass ? L"pass" : L"fail")
        << ",\"openReturnMs\":" << cycle.openReturnMs << ",\"readyMs\":" << cycle.readyMs
        << ",\"shutdownMs\":" << cycle.shutdownMs << ",\"elapsedMs\":" << cycle.elapsedMs
        << ",\"ownedMpcPid\":" << cycle.ownedPid << ",\"ownedMpcExited\":";
    if (cycle.ownedPid) out << (cycle.ownedExited ? "true" : "false"); else out << "null";
    out << ",\"error\":" << json(cycle.error) << ",\"postShutdown\":";
    metricsJson(out, cycle.metrics);
    out << '}';
  }
  out << "\n],\"limitations\":[\"Post-shutdown process metrics after short synthetic-media cycles; no leak-free or superiority certification.\","
         "\"First-use COM/driver/library caches and allocator retention can affect trends. No fixed memory-growth pass threshold is invented.\","
         "\"Clock advancement is a lifecycle assertion, not displayed-pixel or HDR/Atmos accuracy validation.\","
         "\"MPC process exit is checked with the specific owned process handle; other players are not stopped.\"]}\n";
}
}

int wmain(int argc, wchar_t **argv) {
  fs::path root, report;
  int count = 20;
  DWORD maximumSeconds = 115;
  for (int index = 1; index < argc; ++index) {
    std::wstring arg = argv[index];
    if (arg == L"--root" && index + 1 < argc) root = argv[++index];
    else if (arg == L"--report" && index + 1 < argc) report = argv[++index];
    else if (arg == L"--cycles" && index + 1 < argc) count = std::clamp(_wtoi(argv[++index]), 1, 20);
    else if (arg == L"--deadline-seconds" && index + 1 < argc)
      maximumSeconds = std::clamp(_wtoi(argv[++index]), 1, 120);
  }
  if (root.empty() || report.empty()) { std::cerr << "Use --root <project> --report <new-file>\n"; return 2; }
  fs::create_directories(report.parent_path());
  if (fs::exists(report)) { std::cerr << "Refusing to overwrite an existing lifecycle report.\n"; return 2; }
  deadline = GetTickCount64() + maximumSeconds * 1000;
  HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(initialized)) return 2;
  Context context;
  WNDCLASSW klass{};
  klass.lpszClassName = L"MediaPlayerProject.LifecycleStress";
  klass.hInstance = GetModuleHandleW(nullptr);
  klass.lpfnWndProc = procedure;
  RegisterClassW(&klass);
  HWND window = CreateWindowW(klass.lpszClassName, L"Bounded lifecycle stress", WS_POPUP | WS_CLIPCHILDREN,
                              -2400, -1400, 640, 360, nullptr, nullptr, klass.hInstance, &context);
  HWND video = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 640, 360,
                             window, nullptr, klass.hInstance, nullptr);
  ShowWindow(window, SW_SHOWNOACTIVATE);
  std::vector<Cycle> cycles;
  Metrics baseline = resources();
  std::wstring error;
  bool complete = false, cleanupFinished = true;
  {
    media::PlaybackController playback(root);
    context.playback = &playback;
    try {
      if (!window || !video) throw std::runtime_error("Native stress windows could not be created.");
      for (const wchar_t *choice : {L"vlc", L"mpc", L"directshow"}) {
        for (int index = 1; index <= count; ++index) {
          Cycle cycle;
          cycle.backend = choice;
          cycle.index = index;
          cycle.fixture = index % 2 ? L"sdr-test.mp4" : L"audio-test.wav";
          ULONGLONG start = GetTickCount64();
          HANDLE owned = nullptr;
          try {
            if (start + 1000 >= deadline) throw std::runtime_error("The bounded run deadline was reached.");
            playback.volume(0);
            playback.mute(true);
            playback.rate(1);
            std::wstring nativeError;
            bool accepted = playback.open((root / L"tests" / L"media" / cycle.fixture).wstring(), video,
                                          window, choice, nativeError);
            cycle.openReturnMs = GetTickCount64() - start;
            if (playback.backend()) cycle.ownedPid = playback.backend()->ownedProcessId();
            if (cycle.ownedPid) {
              owned = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, cycle.ownedPid);
              if (!owned) throw std::runtime_error("The owned MPC process handle could not be captured.");
            }
            if (!accepted) { cycle.error = nativeError; throw std::runtime_error("Native open was rejected."); }
            bool ready = waitFor([&] {
              const auto snapshot = playback.poll();
              if (snapshot.status == media::Status::error) {
                cycle.error = snapshot.error;
                throw std::runtime_error("A backend reported a playback error.");
              }
              return !playback.restoring() && snapshot.status == media::Status::playing && snapshot.position > .12;
            }, 8000);
            cycle.readyMs = GetTickCount64() - start;
            if (!ready) throw std::runtime_error("Native playback did not advance within its bounded wait.");
            ULONGLONG closeStart = GetTickCount64();
            playback.shutdown();
            cleanupFinished = waitFor([&] { playback.poll(); return playback.backend() == nullptr; }, 3000);
            cycle.shutdownMs = GetTickCount64() - closeStart;
            if (!cleanupFinished) throw std::runtime_error("Backend cleanup is pending; refusing another pipeline.");
            cycle.ownedExited = !owned || WaitForSingleObject(owned, 0) == WAIT_OBJECT_0;
            if (owned) { CloseHandle(owned); owned = nullptr; }
            if (!cycle.ownedExited) throw std::runtime_error("The specifically owned MPC process is still alive.");
            if (!settle(120)) throw std::runtime_error("The run deadline expired during post-shutdown settling.");
            cycle.metrics = resources();
            if (!cycle.metrics.valid) throw std::runtime_error("Process resource metrics could not be collected.");
            cycle.elapsedMs = GetTickCount64() - start;
            cycle.pass = true;
          } catch (const std::exception &failure) {
            if (owned) CloseHandle(owned);
            if (cycle.error.empty()) {
              std::string text = failure.what();
              cycle.error.assign(text.begin(), text.end());
            }
            cycle.elapsedMs = GetTickCount64() - start;
            cycles.push_back(cycle);
            save(report, baseline, cycles, false, cycle.error, count);
            throw;
          }
          cycles.push_back(cycle);
          save(report, baseline, cycles, false, L"", count);
          std::wcout << L"LIFECYCLE_CYCLE_PASS backend=" << choice << L" cycle=" << index
                     << L" private=" << cycle.metrics.privateBytes << L" handles=" << cycle.metrics.handles
                     << L" shutdownMs=" << cycle.shutdownMs << std::endl;
        }
      }
      complete = true;
    } catch (const std::exception &failure) {
      std::string text = failure.what();
      error.assign(text.begin(), text.end());
    }
    playback.shutdown();
    cleanupFinished = waitFor([&] { playback.poll(); return playback.backend() == nullptr; }, 3000);
    if (!cleanupFinished && error.empty()) error = L"Final native cleanup remains pending.";
    context.playback = nullptr;
  }
  if (cleanupFinished) DestroyWindow(window); // Keep the owner alive until native graph release.
  CoUninitialize();
  save(report, baseline, cycles, complete, error, count);
  if (complete && error.empty()) {
    std::cout << "LIFECYCLE_STRESS_PASS\n";
    return 0;
  }
  std::wcerr << L"LIFECYCLE_STRESS_FAIL: " << error << std::endl;
  return 1;
}

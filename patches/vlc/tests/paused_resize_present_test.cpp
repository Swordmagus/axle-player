#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <stdexcept>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vlc/vlc.h>
#include <windows.h>
namespace fs = std::filesystem;
static long long ticks() {
  LARGE_INTEGER n;
  QueryPerformanceCounter(&n);
  return n.QuadPart;
}
static void pump(DWORD ms) {
  ULONGLONG end = GetTickCount64() + ms;
  do {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    if (GetTickCount64() >= end)
      break;
    MsgWaitForMultipleObjectsEx(0, nullptr, 2, QS_ALLINPUT,
                                MWMO_INPUTAVAILABLE);
  } while (true);
}
static std::string utf(const std::wstring &text) {
  int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()),
                              nullptr, 0, nullptr, nullptr);
  if (n<=0) throw std::runtime_error("UTF-8 path conversion failed");
  std::string value(n, 0);
  if (WideCharToMultiByte(CP_UTF8,0,text.data(),int(text.size()),value.data(),n,nullptr,nullptr)!=n)
    throw std::runtime_error("UTF-8 path conversion changed");
  return value;
}
struct Exports {
#define SYMBOLS(X) \
    X(libvlc_new) \
    X(libvlc_release) \
    X(libvlc_media_new_path) \
    X(libvlc_media_player_new_from_media) \
    X(libvlc_media_release) \
    X(libvlc_media_player_set_hwnd) \
    X(libvlc_media_player_play) \
    X(libvlc_media_player_set_pause) \
    X(libvlc_media_player_get_state) \
    X(libvlc_media_player_get_time) \
    X(libvlc_media_player_stop) \
    X(libvlc_media_player_release)
#define MEMBER(s) decltype(&::s) s{};
  SYMBOLS(MEMBER)
#undef MEMBER
  bool load(HMODULE module) {
#define LOAD(s)                                                                \
  if (!(s = reinterpret_cast<decltype(s)>(GetProcAddress(module, #s))))        \
    return false;
    SYMBOLS(LOAD)
#undef LOAD
    return true;
  }
};
template<class F> struct OnExit {
  F clean;
  ~OnExit() { clean(); }
};
static int run(int argc, wchar_t **argv) {
  if (argc != 5)
    return 2;
  const std::wstring mode = argv[4];
  if (mode != L"auto" && mode != L"software")
    return 2;
  const fs::path runtime = fs::absolute(argv[1]), clip = fs::absolute(argv[2]),
                 output = fs::absolute(argv[3]);
  std::wstring eventName = L"Local\\MediaPlayer.HiddenResize." +
                           std::to_wstring(GetCurrentProcessId());
  HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, eventName.c_str());
  if (!wake) return 3;
  OnExit closeWake{[&]{CloseHandle(wake);}};
  std::wstring prefix = L"Local\\MediaPlayer.ResizeProbe." +
                        std::to_wstring(GetCurrentProcessId()) + L".";
  auto event = [&](const wchar_t *suffix, bool manual) {
    return CreateEventW(nullptr, manual, FALSE, (prefix + suffix).c_str());
  };
  HANDLE arm = event(L"arm", false), waiting = event(L"waiting", false),
         released = event(L"released", false), fault = event(L"fault", true);
  OnExit closeEvents{[&]{for (auto h:{arm,waiting,released,fault}) if(h) CloseHandle(h);}};
  if (!arm || !waiting || !released || !fault)
    return 16;
  SetEnvironmentVariableW(L"MEDIA_PLAYER_VLC_ACCEPTED_SIZE_EVENT",
                          eventName.c_str());
  SetEnvironmentVariableW(L"MEDIA_PLAYER_VLC_RESIZE_TRACE_DIR", output.c_str());
  SetEnvironmentVariableW(L"VLC_PLUGIN_PATH", (runtime / L"plugins").c_str());
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  const auto search=AddDllDirectory(runtime.c_str());
  if (!search) return 4;
  OnExit removeSearch{[&]{RemoveDllDirectory(search);}};
  constexpr DWORD flags =
      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
  HMODULE core =
      LoadLibraryExW((runtime / L"libvlccore.dll").c_str(), nullptr, flags);
  HMODULE lib =
      LoadLibraryExW((runtime / L"libvlc.dll").c_str(), nullptr, flags);
  OnExit unload{[&]{if(lib) FreeLibrary(lib);if(core) FreeLibrary(core);}};
  Exports api;
  if (!core || !lib || !api.load(lib))
    return 4;
  // Hidden top level restricts every actual VLC child and its swap chain.
  HWND owner = CreateWindowExW(
      WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 2200,
      1400, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  HWND host = CreateWindowExW(
      0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 1384,
      892, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
  OnExit closeWindows{[&]{if(owner) DestroyWindow(owner);}};
  if (!host || IsWindowVisible(host) || IsWindowVisible(owner))
    return 5;
  const char *args[] = {"--ignore-config",
                        "--no-media-library",
                        "--no-video-title-show",
                        "--no-osd",
                        "--vout=direct3d11",
                        mode == L"auto" ? "--avcodec-hw=any"
                                        : "--avcodec-hw=none",
                        "--no-audio",
                        "--no-plugins-scan"};
  auto *app = api.libvlc_new(int(std::size(args)), args);
  if (!app)
    return 6;
  OnExit closeInstance{[&]{api.libvlc_release(app);}};
  auto *media = api.libvlc_media_new_path(app, utf(clip.wstring()).c_str());
  if (!media)
    return 6;
  auto *player = api.libvlc_media_player_new_from_media(media);
  api.libvlc_media_release(media);
  if (!player)
    return 7;
  OnExit closePlayer{[&]{
    // A VLC thread can synchronously close its child windows. Keep this
    // owning thread dispatching messages until stop and release finish.
    ResetEvent(fault);
    SetEvent(released);
    std::atomic<bool> stopped=false;
    std::thread stop([&]{
      api.libvlc_media_player_stop(player);
      api.libvlc_media_player_release(player);
      stopped.store(true);
    });
    for (auto end=GetTickCount64()+6000; !stopped.load(); ) {
      if(GetTickCount64()>=end) {
        std::fputs("Timed out retiring the probe's private VLC player.\n",stderr);
        std::fflush(stderr);
        std::_Exit(18);
      }
      pump(5);
    }
    stop.join();
  }};
  api.libvlc_media_player_set_hwnd(player, host);
  if (api.libvlc_media_player_play(player))
    return 8;
  for (auto end = GetTickCount64() + 12000;
       GetTickCount64() < end &&
       api.libvlc_media_player_get_time(player) < 1000;)
    pump(10);
  if (api.libvlc_media_player_get_time(player) < 1000)
    return 9;
  const UINT fit = RegisterWindowMessageW(L"MediaPlayer.VlcAcceptedHost.v1");
  HWND main = GetWindow(host, GW_CHILD),
       picture = main ? GetWindow(main, GW_CHILD) : nullptr;
  if (!picture || GetPropW(main, L"MediaPlayer.VlcAcceptedHost.v1") !=
                      reinterpret_cast<HANDLE>(UINT_PTR(fit)))
    return 10;
  HMODULE plugin = GetModuleHandleW(L"libdirect3d11_plugin.dll");
  wchar_t path[32768]{};
  std::error_code ec;
  if (!plugin || !GetModuleFileNameW(plugin, path, 32768) ||
      !fs::equivalent(
          runtime / L"plugins/video_output/libdirect3d11_plugin.dll", path, ec))
    return 11;
  std::wcout << L"loaded " << path << L'\n';
  api.libvlc_media_player_set_pause(player, 1);
  for (auto end = GetTickCount64() + 3000;
       GetTickCount64() < end &&
       api.libvlc_media_player_get_state(player) != libvlc_Paused;)
    pump(10);
  if (api.libvlc_media_player_get_state(player)!=libvlc_Paused) return 19;
  pump(225);
  auto pts = api.libvlc_media_player_get_time(player);
  bool good = true;
  std::ofstream records(output / "events.csv");
  if (!records) return 20;
  records << "sequence,width,height,begin,accept,send,settled,picture_width,"
             "picture_height,pts_before,pts_after,fault_clear\n";
  for (int i = 0; i < 20; ++i) {
    if (!SetEvent(arm)) return 13;
    bool prepared = false;
    for (auto end = GetTickCount64() + 2200; GetTickCount64() < end;) {
      if (WaitForSingleObject(waiting, 0) == WAIT_OBJECT_0) {
        prepared = true;
        break;
      }
      pump(1);
    }
    if (!prepared)
      return 17;
    bool fail = i == 8;
    if (fail)
      SetEvent(fault);
    const int w = i % 2 ? 1384 : 804, h = i % 2 ? 892 : 443;
    const auto begin = ticks();
    if (!SetWindowPos(host, nullptr, 0, 0, w, h,
                      SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER))
      return 12;
    const auto accepted = ticks();
    if (!SetEvent(wake))
      return 13;
    const auto sent = ticks();
    SetEvent(released);
    long long clear = 0;
    if (fail) {
      pump(52);
      clear = ticks();
      ResetEvent(fault);
    }
    // Maintain an ordinary pumping UI thread throughout the run.
    pump(130);
    RECT r{};
    if (!GetClientRect(picture,&r)) return 12;
    auto after = api.libvlc_media_player_get_time(player);
    records << i << ',' << w << ',' << h << ',' << begin << ',' << accepted
            << ',' << sent << ',' << ticks() << ',' << r.right << ','
            << r.bottom << ',' << pts << ',' << after << ',' << clear << '\n';
    records.flush();
    if (!records) return 20;
    int pw = std::min(w, int(std::lround(h * 16. / 9.))),
        ph = std::min(h, int(std::lround(w * 9. / 16.)));
    good = good && std::abs(pw - r.right) <= 1 &&
           std::abs(ph - r.bottom) <= 1 && pts == after &&
           !IsWindowVisible(picture) && !IsWindowVisible(owner);
  }
  api.libvlc_media_player_set_pause(player, 0);
  pump(1300);
  good = good && api.libvlc_media_player_get_time(player) > pts &&
         api.libvlc_media_player_get_state(player) == libvlc_Playing;
  records.close();
  if (!records) return 20;
  std::cout << "paused_resizes=20 distinct_tested_sizes=2 resumed=" << good
            << " pts=" << pts << '\n';
  return good ? 0 : 14;
}

int wmain(int argc,wchar_t **argv) {
  try { return run(argc,argv); }
  catch (const std::exception& error) {
    std::cerr<<error.what()<<'\n';
    return 21;
  }
}

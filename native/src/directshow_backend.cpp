// clang-format off
#include "directshow_backend.h"
#include "directshow_command_queue.h"
#include "backend_debug.h"
#include "disc_folder.h"
#include "directshow_text_subtitles.h"
#include "media_address.h"
#include "mpc_backend_composition.h"
#include "mpc_picture_clock.h"
#include "utf_conversion.h"
#include <dshow.h>
#include <dvdmedia.h>
#include <d3d9.h>
#include <versionhelpers.h>
#include <wincodec.h>
#include <shlwapi.h>
#include <initguid.h>
#include "../../upstream/mpc-hc/src/thirdparty/LAVFilters/src/include/LAVVideoSettings.h"
#include "../../upstream/mpc-hc/src/thirdparty/LAVFilters/src/include/LAVAudioSettings.h"
#include "../../upstream/mpc-hc/src/thirdparty/LAVFilters/src/include/LAVSplitterSettings.h"
#include "../../upstream/mpc-video-renderer/Source/IVideoRenderer.h"
#include "../../upstream/mpc-video-renderer/Include/FilterInterfaces.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <functional>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <utility>
// clang-format on

namespace media {
namespace {
constexpr GUID sourceClass = {0xb98d13e7, 0x55db, 0x4385, {0xa3, 0x3d, 0x09, 0xfd, 0x1b, 0xa2, 0x63, 0x38}};
constexpr GUID videoClass = {0xee30215d, 0x164f, 0x4a92, {0xa4, 0xeb, 0x9d, 0x4c, 0x13, 0x39, 0x0f, 0x9f}};
constexpr GUID audioClass = {0xe8e73b6b, 0x4cb3, 0x44a4, {0xbe, 0x99, 0x4f, 0x7b, 0xcb, 0x96, 0xe4, 0x91}};
constexpr GUID rendererClass = {0x71f080aa, 0x8661, 0x4093, {0xb1, 0x5e, 0x4f, 0x69, 0x03, 0xe7, 0x7d, 0x0a}};
constexpr GUID rendererSettingsId = {
    0x1ab00f10, 0x5f55, 0x42ac, {0xb5, 0x3f, 0x38, 0x64, 0x9f, 0x11, 0xbe, 0x3e}};
constexpr GUID rendererConfigId = {
    0x37cbdf10, 0xd65e, 0x4e5a, {0x8f, 0x37, 0x40, 0xe0, 0xc8, 0xea, 0x16, 0x95}};
template <class T> struct Release {
  void operator()(T *pointer) const {
    if (pointer)
      pointer->Release();
  }
};
template <class T> using Com = std::unique_ptr<T, Release<T>>;
struct Module {
  HMODULE value;
  explicit Module(HMODULE p) : value(p) {}
  Module(Module &&other) noexcept : value(other.value) { other.value = nullptr; }
  ~Module() {
    if (value)
      FreeLibrary(value);
  }
};
HMODULE loadFilterModule(const std::filesystem::path &file, DWORD& error) {
  auto module = LoadLibraryExW(file.c_str(), nullptr,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!module) { error=GetLastError(); return nullptr; }
  // These fixed app-local dependencies can adopt the foreign media worker in
  // their TLS runtime. They must remain mapped through native thread detach,
  // including a timed-out graph cleanup. Pin once in the OS module table;
  // graph-owned LoadLibrary references remain balanced, and no filter is
  // registered or kept alive. The bounded DLL set is released by process exit.
  HMODULE pinned = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                          reinterpret_cast<LPCWSTR>(module), &pinned)) {
    error=GetLastError();
    FreeLibrary(module);
    return nullptr;
  }
  return module;
}
class GraphFailure final : public std::runtime_error {
public:
  diagnostic::Origin origin;
  GraphFailure(const std::string& message, diagnostic::Origin observation)
      : std::runtime_error(message), origin(observation) {}
};
diagnostic::Origin failureOrigin(const std::exception& error, diagnostic::Origin fallback) {
  const auto* failure=dynamic_cast<const GraphFailure*>(&error);
  return failure ? failure->origin : fallback;
}
void requireAt(HRESULT result, const wchar_t *operation, diagnostic::Origin origin) {
  if (FAILED(result)) {
    std::wostringstream text;
    text << operation << L" failed (0x" << std::hex << static_cast<unsigned long>(result) << L").";
    throw GraphFailure(media::utf8(text.str()),origin.with(diagnostic::Code::hresult,static_cast<std::uint32_t>(result)));
  }
}
#define require(result, operation) requireAt((result),(operation),MEDIA_ORIGIN(graphOperation))
std::wstring widen(const char *text) {
  int length = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
  if (length <= 1)
    return L"Native playback failed.";
  std::wstring result(length, 0);
  MultiByteToWideChar(CP_UTF8, 0, text, -1, result.data(), length);
  result.resize(length - 1);
  return result;
}
template <class T> Com<T> query(IUnknown *object, REFIID iid) {
  T *pointer = nullptr;
  require(object->QueryInterface(iid, reinterpret_cast<void **>(&pointer)), L"QueryInterface");
  return Com<T>(pointer);
}
void freeType(AM_MEDIA_TYPE *type) {
  if (!type)
    return;
  if (type->cbFormat)
    CoTaskMemFree(type->pbFormat);
  if (type->pUnk)
    type->pUnk->Release();
  CoTaskMemFree(type);
}
Com<IPin> findPin(IBaseFilter *filter, PIN_DIRECTION wanted, const GUID *major = nullptr) {
  IEnumPins *raw = nullptr;
  require(filter->EnumPins(&raw), L"EnumPins");
  Com<IEnumPins> list(raw);
  IPin *pointer = nullptr;
  while (list->Next(1, &pointer, nullptr) == S_OK) {
    Com<IPin> pin(pointer);
    PIN_DIRECTION direction;
    pointer->QueryDirection(&direction);
    if (direction != wanted)
      continue;
    IPin *peer = nullptr;
    if (SUCCEEDED(pointer->ConnectedTo(&peer))) {
      peer->Release();
      continue;
    }
    if (!major)
      return pin;
    IEnumMediaTypes *rawTypes = nullptr;
    if (FAILED(pointer->EnumMediaTypes(&rawTypes)))
      continue;
    Com<IEnumMediaTypes> types(rawTypes);
    AM_MEDIA_TYPE *type = nullptr;
    while (types->Next(1, &type, nullptr) == S_OK) {
      bool match = IsEqualGUID(type->majortype, *major);
      freeType(type);
      if (match)
        return pin;
    }
  }
  return {};
}
void connect(IGraphBuilder *graph, IBaseFilter *source, IBaseFilter *target, const GUID *major = nullptr) {
  auto from = findPin(source, PINDIR_OUTPUT, major), to = findPin(target, PINDIR_INPUT);
  if (!from || !to)
    throw std::runtime_error("A required media pin is unavailable.");
  require(graph->ConnectDirect(from.get(), to.get(), nullptr), L"Connect media pins");
}

Com<IPin> namedPin(IBaseFilter* filter, LPCWSTR name) {
  IPin* pin = nullptr;
  require(filter->FindPin(name, &pin), L"Find the DVD output");
  return Com<IPin>(pin);
}

void connectDvdPin(IGraphBuilder* graph, IBaseFilter* source, LPCWSTR name, IBaseFilter* target) {
  auto from = namedPin(source, name);
  auto to = findPin(target, PINDIR_INPUT);
  if (!to) throw std::runtime_error("A required DVD input is unavailable.");
  require(graph->ConnectDirect(from.get(), to.get(), nullptr), L"Connect a DVD output");
}

double dvdSeconds(const DVD_HMSF_TIMECODE& time, ULONG flags) {
  const double fps = flags & DVD_TC_FLAG_25fps ? 25.0 : flags & DVD_TC_FLAG_DropFrame ? 30000.0 / 1001.0 : 30.0;
  return time.bHours * 3600.0 + time.bMinutes * 60.0 + time.bSeconds + time.bFrames / fps;
}

std::wstring dvdTrackLabel(const wchar_t* category, ULONG index, LCID language) {
  wchar_t label[128]{};
  if (language && GetLocaleInfoW(language, LOCALE_SENGLANGUAGE, label, std::size(label)) > 1)
    return std::wstring(label) + L" (" + std::to_wstring(index + 1) + L")";
  return std::wstring(category) + L" " + std::to_wstring(index + 1);
}

struct NativeGraph {
  struct DestroyWindow {
    void operator()(HWND window) const noexcept { ::DestroyWindow(window); }
  };
  // The worker owns this message site for as long as the graph can render.
  std::unique_ptr<HWND__, DestroyWindow> compositionHost;
  mpc_picture::Mapping pictureClock;
  // Declaration order keeps every loaded module alive until all COM references are released.
  std::vector<Module> modules;
  Com<IGraphBuilder> graph;
  Com<IBaseFilter> source, video, audio, renderer, output, textSink;
  Com<IMediaControl> control;
  Com<IMediaSeeking> seeking;
  Com<IMediaEvent> events;
  Com<IBasicAudio> basicAudio;
  Com<IVideoWindow> videoWindow;
  Com<IBasicVideo> basicVideo;
  Com<IBasicVideo2> aspectVideo;
  Com<IAMStreamSelect> streams;
  Com<IDvdControl2> dvdControl;
  Com<IDvdInfo2> dvdInfo;
  NavigationChoices discChoices;
  std::shared_ptr<text_subtitles::Timeline> textTimeline;
  std::vector<Track> textTracks;
  SIZE compositionSize{};
  bool ended = false;

  ~NativeGraph() {
    if (videoWindow) {
      videoWindow->put_Visible(OAFALSE);
      videoWindow->put_Owner(0);
    }
    if (control)
      control->Stop();
    if (textSink) {
      IPin* raw = nullptr;
      if (SUCCEEDED(textSink->FindPin(L"Input", &raw))) {
        Com<IPin> input(raw);
        IPin* peer = nullptr;
        if (SUCCEEDED(input->ConnectedTo(&peer))) {
          graph->Disconnect(peer);
          peer->Release();
          graph->Disconnect(input.get());
        }
      }
      graph->RemoveFilter(textSink.get());
    }
  }
  Com<IBaseFilter> load(const std::filesystem::path &file, REFCLSID clsid) {
    DWORD loadError=0;
    Module module(loadFilterModule(file,loadError));
    if (!module.value)
      throw GraphFailure("An app-local filter or its dependency could not be loaded.", MEDIA_ORIGIN(runtimeMissing).with(diagnostic::Code::win32,loadError));
    modules.push_back(std::move(module));
    using Getter = HRESULT(STDAPICALLTYPE *)(REFCLSID, REFIID, void **);
    auto get = reinterpret_cast<Getter>(GetProcAddress(modules.back().value, "DllGetClassObject"));
    if (!get)
      throw GraphFailure("Filter class-factory export is missing.", MEDIA_ORIGIN(runtimeMissing).with(diagnostic::Code::win32,GetLastError()));
    IClassFactory *raw = nullptr;
    require(get(clsid, IID_IClassFactory, reinterpret_cast<void **>(&raw)), L"Get filter class factory");
    Com<IClassFactory> factory(raw);
    IBaseFilter *filter = nullptr;
    require(factory->CreateInstance(nullptr, IID_IBaseFilter, reinterpret_cast<void **>(&filter)),
            L"Create filter");
    return Com<IBaseFilter>(filter);
  }

  HWND attachCompositionHost(HWND host) {
    using namespace mpc_composition;
    const wchar_t* const names[]{surfaceProperty, readyProperty, extentProperty};
    HANDLE inputs[]{GetPropW(host, names[0]), GetPropW(host, names[1]), GetPropW(host, names[2])};
    if (!inputs[0] && !inputs[1] && !inputs[2]) return host;
    if (!inputs[0] || !inputs[1] || !inputs[2] || !ownedBy(host, GetCurrentProcessId()))
      throw std::runtime_error("The video composition contract is incomplete.");
    // MPCVR finds the three handles on its native root. The graph and host
    // share a process, so the graph borrows them through its own hidden site.
    compositionHost.reset(CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"",
        WS_POPUP | WS_DISABLED, 0, 0, 16, 16, GetAncestor(host, GA_ROOT), nullptr, nullptr, nullptr));
    if (!compositionHost)
      throw std::runtime_error("Could not create the MPC composition site.");
    for (std::size_t i = 0; i < std::size(names); ++i) {
      if (!SetPropW(compositionHost.get(), names[i], inputs[i]))
        throw std::runtime_error("Could not publish the MPC composition surface.");
    }
    if (!SetPropW(compositionHost.get(), noticeHostProperty, host))
      throw std::runtime_error("Could not publish the MPC composition notice endpoint.");
    return compositionHost.get();
  }

  Com<IBaseFilter> loadRenderer(const std::filesystem::path& path) {
    if (!compositionHost) return load(path, rendererClass);

    GUID session{};
    require(CoCreateGuid(&session), L"Create the native MPC picture session");
    wchar_t name[39]{};
    if (StringFromGUID2(session, name, std::size(name)) != std::size(name))
      throw std::runtime_error("Could not format the native MPC picture session.");
    pictureClock.attach(GetCurrentProcessId(), true, name);
    if (!pictureClock.get())
      throw std::runtime_error("Could not attach the native MPC picture clock.");

    // This pinned renderer reads its private session token in the class
    // factory constructor. Expose it only for construction, as the external
    // adapter does in the MPC child environment.
    static std::mutex environmentMutex;
    const std::lock_guard lock(environmentMutex);
    struct RestoreSession {
      std::wstring value;
      bool hadValue{};
      ~RestoreSession() {
        SetEnvironmentVariableW(mpc_picture::sessionVariable, hadValue ? value.c_str() : nullptr);
      }
    } previous;
    const auto size = GetEnvironmentVariableW(mpc_picture::sessionVariable, nullptr, 0);
    if (size) {
      previous.value.resize(size);
      const auto copied = GetEnvironmentVariableW(mpc_picture::sessionVariable, previous.value.data(), size);
      if (copied >= size) throw std::runtime_error("The MPC picture session changed during initialization.");
      previous.value.resize(copied);
      previous.hadValue = true;
    }
    if (!SetEnvironmentVariableW(mpc_picture::sessionVariable, name))
      throw std::runtime_error("Could not publish the native MPC picture session.");
    return load(path, rendererClass);
  }

  HRESULT updateCompositionSize() {
    if (!compositionHost) return S_FALSE;
    long width = 0, height = 0;
    if (FAILED(basicVideo->GetVideoSize(&width, &height)) || width <= 0 || height <= 0)
      return S_FALSE;
    long ratioW = 0, ratioH = 0;
    if (aspectVideo && SUCCEEDED(aspectVideo->GetPreferredAspectRatio(&ratioW, &ratioH)) &&
        ratioW > 0 && ratioH > 0)
      width = MulDiv(height, ratioW, ratioH);

    if (width < 8 || height < 8 || width > 65535 || height > 65535)
      return S_FALSE;
    if (width == compositionSize.cx && height == compositionSize.cy)
      return S_OK;
    if (!SetWindowPos(compositionHost.get(), nullptr, 0, 0, width, height,
                      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
      return HRESULT_FROM_WIN32(GetLastError());
    auto result = videoWindow->SetWindowPosition(0, 0, width, height);
    if (SUCCEEDED(result)) result = basicVideo->SetDestinationPosition(0, 0, width, height);
    if (SUCCEEDED(result)) compositionSize = {width, height};
    return result;
  }

  void open(const std::filesystem::path &runtime, const std::wstring &path, HWND host,
            const std::function<void()> &cancelled) {
    IGraphBuilder *raw = nullptr;
    require(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_IGraphBuilder,
                             reinterpret_cast<void **>(&raw)),
            L"Create DirectShow graph");
    graph.reset(raw);
    const bool disc = path.starts_with(L"dvd:///");
    if (disc) {
      const auto directory = dvdFolderFromUrl(path);
      if (directory.empty()) throw std::runtime_error("The authored DVD folder is unavailable.");
      IBaseFilter* navigator = nullptr;
      require(CoCreateInstance(CLSID_DVDNavigator, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter,
                               reinterpret_cast<void**>(&navigator)), L"Create DVD Navigator");
      source.reset(navigator);
      dvdControl = query<IDvdControl2>(source.get(), IID_IDvdControl2);
      dvdInfo = query<IDvdInfo2>(source.get(), IID_IDvdInfo2);
      require(graph->AddFilter(source.get(), L"DVD Navigator"), L"Add DVD Navigator");
      require(dvdControl->SetDVDDirectory(directory.c_str()), L"Open DVD folder");
      require(dvdControl->SetOption(DVD_ResetOnStop, FALSE), L"Keep DVD position on stop");
      require(dvdControl->SetOption(DVD_HMSF_TimeCodeEvents, TRUE), L"Select DVD time format");
    } else {
      source = load(runtime / L"LAVFilters64" / L"LAVSplitter.ax", sourceClass);
      auto sourceSettings = query<ILAVFSettings>(source.get(), IID_ILAVFSettings);
      require(sourceSettings->SetRuntimeConfig(TRUE), L"Set splitter runtime configuration");
      require(sourceSettings->SetSubtitleMode(LAVSubtitleMode_Default), L"Enable local subtitle tracks");
      require(graph->AddFilter(source.get(), L"App-local LAV Splitter Source"), L"Add splitter");
      auto file = query<IFileSourceFilter>(source.get(), IID_IFileSourceFilter);
      cancelled();
      requireAt(file->Load(path.c_str(), nullptr), L"Open media source", MEDIA_ORIGIN(sourceRejected));
    }
    cancelled();
    const bool hasVideo = disc || findPin(source.get(), PINDIR_OUTPUT, &MEDIATYPE_Video);
    if (hasVideo) {
      auto helper = runtime / L"D3DX9_43.dll";
      if (std::filesystem::exists(helper)) {
        DWORD loadError=0;
        auto module = loadFilterModule(helper,loadError);
        if (module)
          modules.emplace_back(module);
      }
      video = load(runtime / L"LAVFilters64" / L"LAVVideo.ax", videoClass);
      auto settings = query<ILAVVideoSettings>(video.get(), IID_ILAVVideoSettings);
      require(settings->SetRuntimeConfig(TRUE), L"Set video runtime configuration");
      require(settings->SetHWAccel(HWAccel_D3D11), L"Choose D3D11 decoding");
      require(settings->SetHWAccelResolutionFlags(LAVHWResFlag_SD | LAVHWResFlag_HD | LAVHWResFlag_UHD),
              L"Choose hardware resolution classes");
      require(graph->AddFilter(video.get(), L"App-local LAV Video"), L"Add video decoder");
      const HWND target = attachCompositionHost(host);
      renderer = loadRenderer(runtime / L"MPCVR" / L"MpcVideoRenderer64.ax");
      auto rendererSettings = query<IVideoRenderer>(renderer.get(), rendererSettingsId);
      Settings_t configured;
      configured.bUseD3D11 = true;
      configured.iHdrToggleDisplay = HDRTD_Disabled;
      configured.bVPRTXVideoHDR = false;
      configured.iVPSuperRes = SUPERRES_Disable;
      configured.bHdrLocalToneMapping = false;
      rendererSettings->SetSettings(configured);
      require(graph->AddFilter(renderer.get(), L"App-local MPC Video Renderer"), L"Add video renderer");
      videoWindow = query<IVideoWindow>(renderer.get(), IID_IVideoWindow);
      basicVideo = query<IBasicVideo>(renderer.get(), IID_IBasicVideo);
      IBasicVideo2 *aspect = nullptr;
      if (SUCCEEDED(basicVideo->QueryInterface(IID_IBasicVideo2, reinterpret_cast<void **>(&aspect))))
        aspectVideo.reset(aspect);
      require(videoWindow->put_Owner(reinterpret_cast<OAHWND>(target)), L"Attach native video host");
      if (disc)
        connectDvdPin(graph.get(), source.get(), L"Video", video.get());
      else
        connect(graph.get(), source.get(), video.get(), &MEDIATYPE_Video);
      connect(graph.get(), video.get(), renderer.get());
      if (disc)
        connectDvdPin(graph.get(), source.get(), L"SubPicture", video.get());
      RECT rect{};
      GetClientRect(target, &rect);
      resize(std::max<LONG>(1, rect.right), std::max<LONG>(1, rect.bottom));
      cancelled();
    }
    const GUID* audioMajor = disc ? nullptr : &MEDIATYPE_Audio;
    const bool hasAudio = static_cast<bool>(findPin(source.get(), PINDIR_OUTPUT, audioMajor));
    if (!hasVideo && !hasAudio)
      throw GraphFailure("No supported audio or video stream was found.",MEDIA_ORIGIN(decoderOrOutput));
    if (hasAudio) {
      audio = load(runtime / L"LAVFilters64" / L"LAVAudio.ax", audioClass);
      auto settings = query<ILAVAudioSettings>(audio.get(), IID_ILAVAudioSettings);
      require(settings->SetRuntimeConfig(TRUE), L"Set audio runtime configuration");
      require(graph->AddFilter(audio.get(), L"App-local LAV Audio"), L"Add audio decoder");
      IBaseFilter *filter = nullptr;
      require(CoCreateInstance(CLSID_DSoundRender, nullptr, CLSCTX_INPROC_SERVER, IID_IBaseFilter,
                               reinterpret_cast<void **>(&filter)),
              L"Create Windows audio output");
      output.reset(filter);
      require(graph->AddFilter(output.get(), L"Windows DirectSound Output"), L"Add audio output");
      connect(graph.get(), source.get(), audio.get(), audioMajor);
      connect(graph.get(), audio.get(), output.get());
    }
    cancelled();
    control = query<IMediaControl>(graph.get(), IID_IMediaControl);
    if (!disc)
      seeking = query<IMediaSeeking>(graph.get(), IID_IMediaSeeking);
    events = query<IMediaEvent>(graph.get(), IID_IMediaEvent);
    IBasicAudio *audioControl = nullptr;
    if (SUCCEEDED(graph->QueryInterface(IID_IBasicAudio, reinterpret_cast<void **>(&audioControl))))
      basicAudio.reset(audioControl);
    IAMStreamSelect *streamControl = nullptr;
    if (SUCCEEDED(source->QueryInterface(IID_IAMStreamSelect, reinterpret_cast<void **>(&streamControl))))
      streams.reset(streamControl);
    if (!disc && hasVideo) attachTextSubtitles(runtime / L"LAVFilters64");
  }
  void attachTextSubtitles(const std::filesystem::path& lavRuntime) {
    textTimeline = std::make_shared<text_subtitles::Timeline>();
    if (!streams) return;
    DWORD count = 0;
    if (FAILED(streams->Count(&count))) return;
    int preferred = -1;
    for (DWORD i = 0; i < std::min<DWORD>(count, 512); ++i) {
      AM_MEDIA_TYPE* type = nullptr;
      WCHAR* label = nullptr;
      DWORD flags = 0;
      const auto status = streams->Info(i, &type, &flags, nullptr, nullptr, &label, nullptr, nullptr);
      std::unique_ptr<AM_MEDIA_TYPE, decltype(&freeType)> mediaType(type, &freeType);
      std::unique_ptr<WCHAR, decltype(&CoTaskMemFree)> name(label, &CoTaskMemFree);
      if (FAILED(status) || !mediaType || !text_subtitles::accepts(*mediaType) || !label) continue;
      const std::wstring_view nameText(label);
      const auto labelText = nameText.starts_with(L"S: ") ? nameText.substr(3) : nameText;
      // LAV publishes its synthetic disabled stream as a UTF-8 subtitle.
      if (!_wcsicmp(labelText.data(), L"No subtitles")) continue;
      textTracks.push_back({static_cast<int>(i), std::wstring(labelText)});
      if (flags & AMSTREAMSELECTINFO_ENABLED) preferred = static_cast<int>(i);
    }
    if (textTracks.empty()) return;
    const bool initiallySelected = preferred >= 0;
    if (!initiallySelected) {
      preferred = textTracks.front().id;
      if (FAILED(streams->Enable(preferred, AMSTREAMSELECTENABLE_ENABLE))) {
        textTracks.clear();
        return;
      }
    }
    auto from = findPin(source.get(), PINDIR_OUTPUT, &text_subtitles::subtitleType);
    if (!from) from = findPin(source.get(), PINDIR_OUTPUT, &MEDIATYPE_Text);
    if (from) {
      auto* sink = new text_subtitles::Sink(textTimeline, lavRuntime);
      Com<IBaseFilter> owned(sink);
      if (SUCCEEDED(graph->AddFilter(owned.get(), L"Media Player subtitles"))) {
        if (SUCCEEDED(graph->ConnectDirect(from.get(), static_cast<IPin*>(sink), nullptr))) {
          textSink = std::move(owned);
          if (initiallySelected) textTimeline->select(preferred);
          return;
        }
        graph->RemoveFilter(owned.get());
      }
    }
    textTracks.clear();
  }
  HRESULT resize(int width, int height) {
    if (!videoWindow || !basicVideo)
      return S_FALSE;
    if (compositionHost) return updateCompositionSize();
    width = std::max(1, width);
    height = std::max(1, height);
    HRESULT hr=videoWindow->SetWindowPosition(0, 0, width, height);
    if (FAILED(hr)) return hr;
    long nativeWidth = 0, nativeHeight = 0;
    if (!aspectVideo || FAILED(aspectVideo->GetPreferredAspectRatio(&nativeWidth,&nativeHeight)) ||
        nativeWidth<=0 || nativeHeight<=0) {
      hr=basicVideo->GetVideoSize(&nativeWidth,&nativeHeight);
      if (FAILED(hr)) return hr;
    }
    if (nativeWidth <= 0 || nativeHeight <= 0)
      return S_FALSE;
    double factor =
        std::min(static_cast<double>(width) / nativeWidth, static_cast<double>(height) / nativeHeight);
    int fittedWidth = std::max(1, static_cast<int>(nativeWidth * factor)),
        fittedHeight = std::max(1, static_cast<int>(nativeHeight * factor));
    return basicVideo->SetDestinationPosition((width-fittedWidth)/2,(height-fittedHeight)/2,fittedWidth,fittedHeight);
  }
  HRESULT seek(double seconds) {
    if (!std::isfinite(seconds) || seconds >= double(INT64_MAX) / 1e7) return E_INVALIDARG;
    if (dvdControl) {
      const auto whole = static_cast<unsigned>(std::clamp(seconds, 0.0, 255 * 3600.0));
      DVD_HMSF_TIMECODE time{static_cast<BYTE>(whole / 3600), static_cast<BYTE>(whole / 60 % 60),
                            static_cast<BYTE>(whole % 60), 0};
      return dvdControl->PlayAtTime(&time, DVD_CMD_FLAG_Flush, nullptr);
    }
    LONGLONG position = static_cast<LONGLONG>(std::max(0.0, seconds) * 1e7);
    const HRESULT hr=seeking->SetPositions(&position, AM_SEEKING_AbsolutePositioning, nullptr, AM_SEEKING_NoPositioning);
    if (SUCCEEDED(hr)) ended=false;
    return hr;
  }
  HRESULT setVolume(int value, bool muted) {
    if (basicAudio) {
      long db =
          muted || value <= 0 ? -10000 : static_cast<long>(std::round(2000 * std::log10(value / 100.0)));
      return basicAudio->put_Volume(std::clamp(db, -10000L, 0L));
    }
    return S_FALSE;
  }
  HRESULT setRate(double rate) {
    return dvdControl ? dvdControl->PlayForwards(rate, DVD_CMD_FLAG_None, nullptr)
                      : seeking->SetRate(rate);
  }
  std::vector<Track> audioTracks() {
    std::vector<Track> result;
    if (dvdInfo) {
      ULONG count = 0, selected = 0;
      if (SUCCEEDED(dvdInfo->GetCurrentAudio(&count, &selected))) {
        for (ULONG i = 0; i < std::min<ULONG>(count, 8); ++i) {
          LCID language = 0;
          dvdInfo->GetAudioLanguage(i, &language);
          result.push_back({static_cast<int>(i), dvdTrackLabel(L"Audio", i, language), i == selected});
        }
      }
      return result;
    }
    if (!streams)
      return result;
    DWORD count = 0;
    if (FAILED(streams->Count(&count)))
      return result;
    count = std::min<DWORD>(count, 256);
    for (DWORD index = 0; index < count; ++index) {
      AM_MEDIA_TYPE *type = nullptr;
      DWORD flags = 0, group = 0;
      LCID language = 0;
      WCHAR *name = nullptr;
      HRESULT status = streams->Info(index, &type, &flags, &language, &group, &name, nullptr, nullptr);
      std::unique_ptr<AM_MEDIA_TYPE, decltype(&freeType)> ownedType(type, &freeType);
      std::unique_ptr<WCHAR, decltype(&CoTaskMemFree)> ownedName(name, &CoTaskMemFree);
      if (SUCCEEDED(status) && type && IsEqualGUID(type->majortype, MEDIATYPE_Audio))
        result.push_back({static_cast<int>(index), name ? name : L"Audio",
                          (flags & (AMSTREAMSELECTINFO_ENABLED | AMSTREAMSELECTINFO_EXCLUSIVE)) != 0});
    }
    return result;
  }
  void audioTrack(int id) {
    if (dvdControl && id >= 0)
      require(dvdControl->SelectAudioStream(id, DVD_CMD_FLAG_None, nullptr), L"Select DVD audio");
    else if (streams && id >= 0)
      require(streams->Enable(static_cast<long>(id), AMSTREAMSELECTENABLE_ENABLE), L"Select audio stream");
  }
  std::vector<Track> subtitleTracks() const {
    std::vector<Track> choices;
    if (textTimeline) {
      const auto [selected, external] = textTimeline->selection();
      choices.push_back({-1, L"Off", selected == -1});
      for (auto track : textTracks) {
        track.selected = track.id == selected;
        choices.push_back(std::move(track));
      }
      if (!external.empty())
        choices.push_back({text_subtitles::Timeline::externalId, external,
                           selected == text_subtitles::Timeline::externalId});
      return choices;
    }
    if (!dvdInfo) return choices;
    ULONG count = 0, selected = 0;
    BOOL disabled = TRUE;
    if (FAILED(dvdInfo->GetCurrentSubpicture(&count, &selected, &disabled))) return choices;
    choices.push_back({-1, L"Off", disabled != FALSE});
    for (ULONG i = 0; i < std::min<ULONG>(count, 32); ++i) {
      LCID language = 0;
      dvdInfo->GetSubpictureLanguage(i, &language);
      choices.push_back({static_cast<int>(i), dvdTrackLabel(L"Subtitle", i, language),
                         i == selected && !disabled});
    }
    return choices;
  }
  void subtitleTrack(int id) {
    if (textTimeline) {
      if (id == -1 || (id == text_subtitles::Timeline::externalId && !textTimeline->selection().second.empty())) {
        textTimeline->select(id);
      } else if (streams && std::ranges::any_of(textTracks, [id](const Track& value) { return value.id == id; })) {
        const HRESULT result = streams->Enable(id, AMSTREAMSELECTENABLE_ENABLE);
        require(result, L"Select subtitle stream");
        textTimeline->select(id);
      }
      return;
    }
    if (!dvdControl) return;
    if (id >= 0)
      require(dvdControl->SelectSubpictureStream(id, DVD_CMD_FLAG_None, nullptr), L"Select DVD subtitles");
    require(dvdControl->SetSubpictureState(id >= 0, DVD_CMD_FLAG_None, nullptr), L"Set DVD subtitles");
  }
  const NavigationChoices& navigation() {
    if (!dvdInfo) return discChoices;
    DVD_DOMAIN domain{};
    DVD_PLAYBACK_LOCATION2 location{};
    if (FAILED(dvdInfo->GetCurrentDomain(&domain))) return discChoices;
    const bool canSeek = domain == DVD_DOMAIN_Title && SUCCEEDED(dvdInfo->GetCurrentLocation(&location));
    const bool menu = domain == DVD_DOMAIN_VideoTitleSetMenu || domain == DVD_DOMAIN_VideoManagerMenu;
    const int title = canSeek ? static_cast<int>(location.TitleNum) : menu ? 0 : -1;
    const bool changed = title != discChoices.title;
    discChoices.title = title;
    discChoices.interactiveMenu = 0;
    discChoices.seekable = canSeek;
    if (discChoices.titles.empty()) {
      ULONG volumes = 0, volume = 0, titles = 0;
      DVD_DISC_SIDE side{};
      if (SUCCEEDED(dvdInfo->GetDVDVolumeInfo(&volumes, &volume, &side, &titles))) {
        for (ULONG i = 1; i <= std::min<ULONG>(titles, 99); ++i)
          discChoices.titles.push_back({static_cast<int>(i), L"Title " + std::to_wstring(i)});
      }
    }
    for (auto& entry : discChoices.titles) entry.selected = entry.id == title;
    if (changed) discChoices.chapters.clear();
    if (canSeek && discChoices.chapters.empty()) {
      ULONG chapters = 0;
      if (SUCCEEDED(dvdInfo->GetNumberOfChapters(location.TitleNum, &chapters))) {
        for (ULONG i = 1; i <= std::min<ULONG>(chapters, 999); ++i)
          discChoices.chapters.push_back({static_cast<int>(i), L"Chapter " + std::to_wstring(i)});
      }
    }
    for (auto& entry : discChoices.chapters) entry.selected = entry.id == static_cast<int>(location.ChapterNum);
    return discChoices;
  }
  HRESULT selectNavigation(NavigationKind kind, int id, int title) {
    if (!dvdControl) return E_NOTIMPL;
    const auto& choices = navigation();
    if (kind == NavigationKind::title &&
        std::ranges::any_of(choices.titles, [id](const Track& entry) { return entry.id == id; }))
      return dvdControl->PlayTitle(id, DVD_CMD_FLAG_Flush, nullptr);
    if (kind == NavigationKind::chapter && title == choices.title &&
        std::ranges::any_of(choices.chapters, [id](const Track& entry) { return entry.id == id; }))
      return dvdControl->PlayChapter(id, DVD_CMD_FLAG_Flush, nullptr);
    if (kind != NavigationKind::discMenu) return E_INVALIDARG;
    const auto action = static_cast<DiscAction>(id);
    if (action == DiscAction::open) {
      const auto rootMenu = dvdControl->ShowMenu(DVD_MENU_Root, DVD_CMD_FLAG_Flush, nullptr);
      return FAILED(rootMenu) ? dvdControl->ShowMenu(DVD_MENU_Title, DVD_CMD_FLAG_Flush, nullptr) : rootMenu;
    }
    if (title != choices.interactiveMenu || choices.title != title) return E_INVALIDARG;
    switch (action) {
    case DiscAction::activate: return dvdControl->ActivateButton();
    case DiscAction::up: return dvdControl->SelectRelativeButton(DVD_Relative_Upper);
    case DiscAction::down: return dvdControl->SelectRelativeButton(DVD_Relative_Lower);
    case DiscAction::left: return dvdControl->SelectRelativeButton(DVD_Relative_Left);
    case DiscAction::right: return dvdControl->SelectRelativeButton(DVD_Relative_Right);
    case DiscAction::open: break;
    }
    return E_INVALIDARG;
  }
  HRESULT chapter(int direction) {
    if (!dvdControl) return E_NOTIMPL;
    return direction < 0 ? dvdControl->PlayPrevChapter(DVD_CMD_FLAG_Flush, nullptr)
                         : dvdControl->PlayNextChapter(DVD_CMD_FLAG_Flush, nullptr);
  }
  Snapshot poll(Snapshot snapshot) {
    if (compositionHost) require(updateCompositionSize(), L"Fit the MPC composition source");
    long event = 0;
    LONG_PTR one = 0, two = 0;
    while (events && events->GetEvent(&event, &one, &two, 0) == S_OK) {
      events->FreeEventParams(event, one, two);
      if (event == EC_COMPLETE)
        ended = true;
      else if (event == EC_ERRORABORT)
        requireAt(static_cast<HRESULT>(one), L"Native graph event", MEDIA_ORIGIN(graphErrorEvent));
    }
    OAFilterState state = State_Stopped;
    if (control && SUCCEEDED(control->GetState(0, &state))) {
      if (ended)
        snapshot.status = Status::ended;
      else if (state == State_Running)
        snapshot.status = Status::playing;
      else if (state == State_Paused)
        snapshot.status = Status::paused;
      else if (snapshot.status != Status::opening)
        snapshot.status = Status::stopped;
    }
    LONGLONG position = 0, duration = 0;
    if (dvdInfo) {
      DVD_PLAYBACK_LOCATION2 location{};
      DVD_HMSF_TIMECODE total{};
      ULONG flags = 0;
      if (navigation().seekable.value_or(false)) {
        if (SUCCEEDED(dvdInfo->GetCurrentLocation(&location)))
          snapshot.position = dvdSeconds(location.TimeCode, location.TimeCodeFlags);
        if (SUCCEEDED(dvdInfo->GetTotalTitleTime(&total, &flags)))
          snapshot.duration = dvdSeconds(total, flags);
      } else {
        snapshot.position = 0;
        snapshot.duration = 0;
      }
    } else if (seeking) {
      if (SUCCEEDED(seeking->GetCurrentPosition(&position)))
        snapshot.position = std::max(0.0, position / 1e7);
      if (SUCCEEDED(seeking->GetDuration(&duration)))
        snapshot.duration = std::max(0.0, duration / 1e7);
      double rate = 1;
      if (SUCCEEDED(seeking->GetRate(&rate)))
        snapshot.rate = rate;
    }
    return snapshot;
  }
  void savePng(const std::wstring &path) {
    if (!renderer)
      throw std::runtime_error("Audio-only media has no video snapshot.");
    auto config = query<IExFilterConfig>(renderer.get(), rendererConfigId);
    void *dib = nullptr;
    unsigned size = 0;
    const HRESULT imageResult=config->Flt_GetBin("displayedImage", &dib, &size);
    struct FreeDib {
      void *value;
      ~FreeDib() {
        if (value)
          LocalFree(value);
      }
    } free{dib};
    require(imageResult, L"Read native video image");
    if (!dib || size < sizeof(BITMAPINFOHEADER))
      throw std::runtime_error("The renderer returned an empty image.");
    const auto* header = static_cast<const BITMAPINFOHEADER *>(dib);
    const auto layout=directshow_detail::snapshotLayout(*header,size);
    if (!layout)
      throw std::runtime_error("The renderer snapshot format or size is invalid.");
    const auto& [width,height,stride]=*layout;
    IWICImagingFactory *rawFactory = nullptr;
    require(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                             reinterpret_cast<void **>(&rawFactory)),
            L"Create PNG imaging factory");
    Com<IWICImagingFactory> factory(rawFactory);
    IWICBitmap *rawBitmap = nullptr;
    require(factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGRA, stride,
                                            stride * height, static_cast<BYTE *>(dib) + header->biSize,
                                            &rawBitmap),
            L"Create snapshot bitmap");
    Com<IWICBitmap> bitmap(rawBitmap);
    IStream *rawStream = nullptr;
    require(SHCreateStreamOnFileEx(path.c_str(), STGM_CREATE | STGM_WRITE | STGM_SHARE_EXCLUSIVE,
                                   FILE_ATTRIBUTE_NORMAL, TRUE, nullptr, &rawStream),
            L"Create snapshot file");
    Com<IStream> stream(rawStream);
    IWICBitmapEncoder *rawEncoder = nullptr;
    require(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &rawEncoder), L"Create PNG encoder");
    Com<IWICBitmapEncoder> encoder(rawEncoder);
    require(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache), L"Initialize PNG encoder");
    IWICBitmapFrameEncode *rawFrame = nullptr;
    require(encoder->CreateNewFrame(&rawFrame, nullptr), L"Create PNG frame");
    Com<IWICBitmapFrameEncode> frame(rawFrame);
    require(frame->Initialize(nullptr), L"Initialize PNG frame");
    require(frame->SetSize(width, height), L"Set PNG dimensions");
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    require(frame->SetPixelFormat(&format), L"Set PNG format");
    require(frame->WriteSource(bitmap.get(), nullptr), L"Write PNG frame");
    require(frame->Commit(), L"Commit PNG frame");
    require(encoder->Commit(), L"Commit PNG");
  }
};

using directshow_detail::Command;
using directshow_detail::Kind;
struct Shared {
  diagnostic::Sink diagnosticSink;
  std::mutex mutex;
  Snapshot snapshot;
  std::vector<Track> audio, subtitles;
  NavigationChoices navigation;
  std::shared_ptr<text_subtitles::Timeline> textTimeline;
  std::deque<Command> commands;
  std::atomic<bool> stopping{false};
  std::atomic<bool> cleanupComplete{true};
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
  std::atomic<bool> testHolding{false};
  std::atomic<bool> testStartupFailure{false};
#endif
  std::atomic<unsigned> generation{0};
  std::atomic<DWORD> workerId{0};
  HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  int desiredVolume = 70;
  bool desiredMute = false;
  double desiredRate = 1;
  bool hasVideo = false;
  std::filesystem::path runtime;
  explicit Shared(std::filesystem::path path) : runtime(std::move(path)) {}
  ~Shared() {
    if (wake)
      CloseHandle(wake);
  }
  void publish(unsigned generationId, Snapshot value, const std::vector<Track> &tracks = {}) {
    std::lock_guard lock(mutex);
    if (generationId != generation.load())
      return;
    snapshot = std::move(value);
    audio = tracks;
  }
  void publishNavigation(unsigned generationId, NavigationChoices choices, std::vector<Track> tracks,
                         std::shared_ptr<text_subtitles::Timeline> timeline = {}) {
    std::lock_guard lock(mutex);
    if (generationId != generation.load()) return;
    navigation = std::move(choices);
    subtitles = std::move(tracks);
    textTimeline = std::move(timeline);
  }
  void finish() {
    std::lock_guard lock(mutex);
    if (stopping) {
      snapshot.status = Status::stopped;
      snapshot.position = 0;
    }
    audio.clear();
    subtitles.clear();
    navigation = {};
    textTimeline.reset();
    hasVideo = false;
    workerId = 0;
    cleanupComplete = true;
  }
  void workerFailure(const wchar_t* message, diagnostic::Origin origin) noexcept {
    try {
      std::lock_guard lock(mutex);
      snapshot.status=Status::error;
      snapshot.error=message;
      snapshot.origin=origin;
      diagnosticSink.publish(snapshot.origin);
    } catch (...) { debugCaughtBackendException("DirectShow failure report: "); }
  }
};
DWORD WINAPI worker(void *argument) noexcept {
  std::unique_ptr<std::shared_ptr<Shared>> incoming(static_cast<std::shared_ptr<Shared> *>(argument));
  auto state = *incoming;
  incoming.reset();
  state->workerId = GetCurrentThreadId();
  struct Finish {
    Shared& state;
    ~Finish() { state.finish(); }
  } finish{*state};
  HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(initialized)) {
    state->workerFailure(L"The native media worker could not initialize COM.",MEDIA_ORIGIN(initialization).with(diagnostic::Code::hresult,initialized));
    return 0;
  }
  struct Apartment {
    bool cancellation;
    ~Apartment() {
      if (cancellation) CoDisableCallCancellation(nullptr);
      CoUninitialize();
    }
  } apartment{SUCCEEDED(CoEnableCallCancellation(nullptr))};
  try {
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
    if (state->testStartupFailure.exchange(false)) throw E_FAIL;
#endif
    std::unique_ptr<NativeGraph> graph;
    unsigned activeGeneration = 0;
    Snapshot snapshot;
    std::vector<Track> trackCache;
    while (!state->stopping) {
      std::deque<Command> commands;
      {
        std::lock_guard lock(state->mutex);
        commands.swap(state->commands);
      }
      for (auto &command : commands) {
        if (state->stopping)
          break;
        if (command.generation != state->generation.load() ||
            (command.kind != Kind::open && command.generation != activeGeneration))
          continue;
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
        if (command.kind == Kind::testHold) {
          state->testHolding = true;
          Sleep(static_cast<DWORD>(command.value));
          state->testHolding = false;
          continue;
        }
#endif
        try {
          if (command.kind == Kind::open) {
            graph.reset();
            activeGeneration = command.generation;
            snapshot = {};
            snapshot.path = command.text;
            snapshot.title = std::filesystem::path(command.text).filename().wstring();
            snapshot.status = Status::opening;
            int volume;
            bool muted;
            double speed;
            {
              std::lock_guard lock(state->mutex);
              volume = state->desiredVolume;
              muted = state->desiredMute;
              speed = state->desiredRate;
            }
            snapshot.volume = volume;
            snapshot.muted = muted;
            snapshot.rate = speed;
            auto cancelled = [&] {
              if (state->stopping || activeGeneration != state->generation.load())
                throw std::runtime_error("Media opening was cancelled.");
            };
            auto next = std::make_unique<NativeGraph>();
            next->open(state->runtime, command.text, command.video, cancelled);
            cancelled();
            next->setVolume(volume, muted);
            if (speed != 1 && !next->dvdInfo)
              require(next->setRate(speed), L"Set initial rate");
            else if (next->dvdInfo)
              snapshot.rate = 1;
            require(next->control->Run(), L"Start media");
            cancelled();
            trackCache = next->audioTracks();
            {
              std::lock_guard lock(state->mutex);
              state->hasVideo = static_cast<bool>(next->renderer);
            }
            graph = std::move(next);
          } else if (graph) {
            switch (command.kind) {
            case Kind::play:
              if (graph->ended && !graph->dvdInfo)
                graph->seek(0);
              require(graph->control->Run(), L"Play");
              break;
            case Kind::pause:
              require(graph->control->Pause(), L"Pause");
              break;
            case Kind::stop:
              require(graph->control->Stop(), L"Stop");
              if (!graph->dvdInfo) graph->seek(0);
              snapshot.status = Status::stopped;
              break;
            case Kind::preview:
            case Kind::seek:
              require(graph->seek(std::min(command.value, snapshot.duration > 0 ? snapshot.duration : command.value)),L"Seek");
              break;
            case Kind::volume:
              require(graph->setVolume(static_cast<int>(command.value), snapshot.muted), L"Set audio level");
              snapshot.volume = static_cast<int>(command.value);
              break;
            case Kind::mute:
              require(graph->setVolume(snapshot.volume, command.value != 0), L"Set mute");
              snapshot.muted = command.value != 0;
              break;
            case Kind::rate:
              require(graph->setRate(command.value), L"Set playback rate");
              snapshot.rate = command.value;
              break;
            case Kind::audio:
              graph->audioTrack(static_cast<int>(command.value));
              trackCache = graph->audioTracks();
              break;
            case Kind::subtitle:
              graph->subtitleTrack(static_cast<int>(command.value));
              break;
            case Kind::subtitleFile:
              if (!graph->textTimeline || !graph->textTimeline->external(command.text))
                throw std::runtime_error("The subtitle file has no readable SRT, WebVTT or ASS text cues.");
              break;
            case Kind::subtitleDelay:
              if (graph->textTimeline) graph->textTimeline->delay(command.value);
              break;
            case Kind::navigation:
              require(graph->selectNavigation(command.navigation, static_cast<int>(command.value),
                                              command.title), L"Select DVD navigation");
              break;
            case Kind::chapter:
              require(graph->chapter(static_cast<int>(command.value)), L"Change DVD chapter");
              break;
            case Kind::resize:
              require(graph->resize(command.width, command.height),L"Resize video");
              break;
            case Kind::snapshot:
              graph->savePng(command.text);
              break;
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
            case Kind::testHold:
              break;
#endif
            case Kind::open:
              break;
            }
            snapshot.error.clear();
            snapshot.origin={};
          }
        } catch (const std::exception &failure) {
          if (activeGeneration != state->generation.load() || state->stopping) {
            graph.reset();
            continue;
          }
          if (graph && command.kind != Kind::open) {
            // A rejected control leaves the graph alive. The next poll still
            // reports its true transport state and any separate EC_ERRORABORT.
            snapshot.error = widen(failure.what());
            snapshot.origin = failureOrigin(failure,MEDIA_ORIGIN(transportRejected)).warning(diagnostic::Cause::transportRejected);
            state->diagnosticSink.publish(snapshot.origin);
          } else {
            graph.reset();
            snapshot.status = Status::error;
            snapshot.error = widen(failure.what());
            snapshot.origin = failureOrigin(failure,MEDIA_ORIGIN(graphOpen));
            state->diagnosticSink.publish(snapshot.origin);
          }
        }
      }
      if (graph && !state->stopping) {
        try {
          snapshot = graph->poll(snapshot);
          if (graph->dvdInfo) {
            trackCache = graph->audioTracks();
            state->publishNavigation(activeGeneration, graph->navigation(), graph->subtitleTracks());
          } else if (graph->textTimeline) {
            state->publishNavigation(activeGeneration, {}, graph->subtitleTracks(), graph->textTimeline);
          }
          state->publish(activeGeneration, snapshot, trackCache);
        } catch (const std::exception &failure) {
          graph.reset();
          snapshot.status = Status::error;
          snapshot.error = widen(failure.what());
          snapshot.origin = failureOrigin(failure,MEDIA_ORIGIN(backendError));
          if (activeGeneration==state->generation.load() && !state->stopping) state->diagnosticSink.publish(snapshot.origin);
          state->publishNavigation(activeGeneration, {}, {});
          state->publish(activeGeneration, snapshot);
        }
      } else if (activeGeneration)
        state->publish(activeGeneration, snapshot);
      if (state->stopping)
        break;
      DWORD timeout = graph ? (snapshot.status == Status::playing ? 100 : 500) : INFINITE;
      HANDLE wake = state->wake;
      if (MsgWaitForMultipleObjects(1, &wake, FALSE, timeout, QS_ALLINPUT)==WAIT_FAILED)
        throw std::runtime_error("The native media worker wait failed.");
      MSG message{};
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message != WM_QUIT) {
          TranslateMessage(&message);
          DispatchMessageW(&message);
        }
      }
    }
    graph.reset();
  } catch (...) {
    debugCaughtBackendException("DirectShow worker: ");
    state->workerFailure(L"The native media worker stopped unexpectedly.",MEDIA_ORIGIN(backendError));
  }
  return 0;
}

class DirectShowBackend final : public Backend {
  static constexpr DWORD shutdownBudgetMs = 8000;
  std::shared_ptr<Shared> state_;
  HANDLE thread_ = nullptr;
  bool shuttingDown_ = false;
  std::optional<ULONGLONG> retirementStarted_;
  bool waitForWorker(DWORD waitMs) const {
    // The graph's apartment may send synchronous window messages to this thread
    // during Stop or detach. Service those without dispatching queued UI work.
    const auto started = GetTickCount64();
    for (;;) {
      const auto elapsed = GetTickCount64() - started;
      if (waitMs != INFINITE && elapsed >= waitMs)
        return WaitForSingleObject(thread_, 0) == WAIT_OBJECT_0;
      const DWORD remaining = waitMs == INFINITE ? INFINITE : waitMs - static_cast<DWORD>(elapsed);
      const auto result = MsgWaitForMultipleObjects(1, &thread_, FALSE, remaining, QS_SENDMESSAGE);
      if (result == WAIT_OBJECT_0) return true;
      if (result != WAIT_OBJECT_0 + 1) return false;
      MSG message{};
      PeekMessageW(&message, nullptr, WM_NULL, WM_NULL, PM_NOREMOVE);
    }
  }
  void requestStop() noexcept {
    if (retirementStarted_)
      return;
    retirementStarted_ = GetTickCount64();
    state_->stopping = true;
    ++state_->generation;
    SetEvent(state_->wake);
    CancelSynchronousIo(thread_);
    if (const DWORD id = state_->workerId.load())
      CoCancelCall(id, 0);
  }
  bool ensureThread() {
    if (thread_) {
      const DWORD status=WaitForSingleObject(thread_,0);
      if (status==WAIT_TIMEOUT) return true;
      if (status!=WAIT_OBJECT_0) return false;
      CloseHandle(std::exchange(thread_,nullptr));
    }
    if (!state_->wake)
      return false;
    auto context = std::make_unique<std::shared_ptr<Shared>>(state_);
    state_->stopping = false;
    state_->cleanupComplete = false;
    thread_ = CreateThread(nullptr, 0, worker, context.get(), 0, nullptr);
    if (!thread_) {
      state_->cleanupComplete = true;
      return false;
    }
    context.release();
    return true;
  }
  bool pushLocked(Command command) {
    if (shuttingDown_ || state_->stopping)
      return false;
    command.generation = state_->generation.load();
    if (!directshow_detail::enqueueCommand(state_->commands, std::move(command)))
      return false;
    SetEvent(state_->wake);
    return true;
  }
  void push(Command command) {
    std::lock_guard lock(state_->mutex);
    pushLocked(std::move(command));
  }

public:
  explicit DirectShowBackend(const std::filesystem::path &runtime)
      : state_(std::make_shared<Shared>(runtime)) {}
  ~DirectShowBackend() override {
    shutdown();
    if (thread_) {
      // Final destruction also owns the host lifetime. A timed-out graph
      // cannot safely be detached from its in-process COM apartment.
      shuttingDown_ = true;
      waitForWorker(INFINITE);
      CloseHandle(thread_);
    }
  }
  void setDiagnosticSink(diagnostic::Sink sink) override {
    Backend::setDiagnosticSink(sink);
    state_->diagnosticSink=std::move(sink);
  }
  const wchar_t *id() const override { return L"directshow"; }
  const wchar_t *name() const override { return L"DirectShow (experimental)"; }
  Capabilities capabilities() const override {
    std::lock_guard lock(state_->mutex);
    const bool text = static_cast<bool>(state_->textTimeline);
    return {text, true, false, state_->navigation.interactiveMenu >= 0, text, false};
  }
  bool open(const std::wstring &path, HWND video, HWND, std::wstring &error) override {
    error.clear();
    if (retirementStarted_) {
      if (requestCooperativeRetirement() != BackendRetirement::useShutdown) {
        error = L"The previous graph has not finished cleanup; this backend cannot be reused.";
        return false;
      }
      shutdown();
    }
    if (shuttingDown_ || !IsWindow(video)) {
      error = L"A valid video host is required.";
      return false;
    }
    const bool authoredDisc = path.starts_with(L"dvd:///") && !dvdFolderFromUrl(path).empty();
    if (!authoredDisc && (path.empty() || path.find(L'\0') != std::wstring::npos ||
        path.find(L"://") != std::wstring::npos || isNetworkOrDevicePath(path))) {
      error = L"The native MPC engine supports local files and authored DVD folders.";
      return false;
    }
    if (!ensureThread()) {
      openingOrigin_=MEDIA_ORIGIN(workerLaunch);
      error = L"The native media worker could not start.";
      return false;
    }
    {
      std::lock_guard lock(state_->mutex);
      if (state_->cleanupComplete && state_->snapshot.status == Status::error) {
        openingOrigin_=state_->snapshot.origin;
        error = state_->snapshot.error;
        return false;
      }
      const unsigned generation = ++state_->generation;
      state_->commands.clear();
      state_->audio.clear();
      state_->subtitles.clear();
      state_->navigation = {};
      state_->textTimeline.reset();
      state_->hasVideo = false;
      state_->snapshot = {};
      state_->snapshot.path = path;
      state_->snapshot.title = std::filesystem::path(path).filename().wstring();
      state_->snapshot.status = Status::opening;
      state_->snapshot.volume = state_->desiredVolume;
      state_->snapshot.muted = state_->desiredMute;
      state_->snapshot.rate = state_->desiredRate;
      state_->commands.push_back({Kind::open, path, 0, 0, 0, video, generation});
    }
    SetEvent(state_->wake);
    return true;
  }
  Snapshot poll() override {
    std::lock_guard lock(state_->mutex);
    return state_->snapshot;
  }
  bool submitPaused(bool paused) override {
    std::lock_guard lock(state_->mutex);
    return pushLocked({paused ? Kind::pause : Kind::play, {}});
  }
  void play() override { submitPaused(false); }
  void pause() override { submitPaused(true); }
  void stop() override { push({Kind::stop, {}}); }
  void seek(double seconds) override {
    if (std::isfinite(seconds))
      push({Kind::seek, {}, std::max(0.0, seconds)});
  }
  bool scrub(double seconds, bool final) override {
    if (!std::isfinite(seconds)) return false;
    std::lock_guard lock(state_->mutex);
    return pushLocked({final ? Kind::seek : Kind::preview, {}, std::max(0.0, seconds)});
  }
  void volume(int value) override {
    value = std::clamp(value, 0, 100);
    std::lock_guard lock(state_->mutex);
    state_->desiredVolume = value;
    if (!thread_)
      state_->snapshot.volume = value;
    pushLocked({Kind::volume, {}, static_cast<double>(value)});
  }
  void mute(bool value) override {
    std::lock_guard lock(state_->mutex);
    state_->desiredMute = value;
    if (!thread_)
      state_->snapshot.muted = value;
    pushLocked({Kind::mute, {}, value ? 1.0 : 0.0});
  }
  void rate(double value) override {
    if (!std::isfinite(value) || value < .25 || value > 4)
      return;
    std::lock_guard lock(state_->mutex);
    state_->desiredRate = value;
    pushLocked({Kind::rate, {}, value});
  }
  std::vector<Track> audioTracks() override {
    std::lock_guard lock(state_->mutex);
    return state_->audio;
  }
  std::vector<Track> subtitleTracks() override {
    std::lock_guard lock(state_->mutex);
    return state_->subtitles;
  }
  void audioTrack(int id) override { push({Kind::audio, {}, static_cast<double>(id)}); }
  void subtitleTrack(int id) override { push({Kind::subtitle, {}, static_cast<double>(id)}); }
  bool addSubtitle(const std::wstring& path) override {
    if (path.empty() || path.find(L'\0') != std::wstring::npos || isNetworkOrDevicePath(path)) return false;
    std::lock_guard lock(state_->mutex);
    return state_->textTimeline && pushLocked({Kind::subtitleFile, path});
  }
  timing::Outcome setTimingDelay(timing::Target target, std::int64_t microseconds) override {
    if (target != timing::Target::subtitles) return timing::Outcome::unsupported;
    if (!timing::validMicroseconds(microseconds)) return timing::Outcome::invalidArgument;
    std::lock_guard lock(state_->mutex);
    return state_->textTimeline && pushLocked({Kind::subtitleDelay, {}, microseconds / 1e6})
        ? timing::Outcome::submitted : timing::Outcome::unavailable;
  }
  std::shared_ptr<text_subtitles::Timeline> subtitles() const {
    std::lock_guard lock(state_->mutex);
    return state_->textTimeline;
  }
  void chapter(int direction) override { push({Kind::chapter, {}, static_cast<double>(direction)}); }
  std::shared_future<NavigationChoices> requestNavigation() override {
    std::lock_guard lock(state_->mutex);
    if (state_->navigation.interactiveMenu < 0) return {};
    std::promise<NavigationChoices> result;
    result.set_value(state_->navigation);
    return result.get_future().share();
  }
  bool selectNavigation(NavigationKind kind, int id, int title) override {
    std::lock_guard lock(state_->mutex);
    if (kind == NavigationKind::videoTrack || state_->navigation.interactiveMenu < 0) return false;
    Command command{Kind::navigation, {}, static_cast<double>(id)};
    command.navigation = kind;
    command.title = title;
    return pushLocked(std::move(command));
  }
  void resize(int width, int height) override { push({Kind::resize, {}, 0, width, height}); }
  void settings(HWND) override {}
  bool snapshot(const std::wstring &path) override {
    if (path.empty() || path.find(L'\0')!=std::wstring::npos)
      return false;
    std::lock_guard lock(state_->mutex);
    if (!state_->hasVideo || state_->snapshot.status == Status::opening ||
        state_->snapshot.status == Status::error)
      return false;
    return pushLocked({Kind::snapshot, path});
  }
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
  void testHold(DWORD milliseconds) {
    if (ensureThread()) push({Kind::testHold, {}, static_cast<double>(std::min<DWORD>(milliseconds, 30000))});
  }
  bool testHolding() const { return state_->testHolding.load(); }
  void testQueueSnapshot() { push({Kind::snapshot, {}}); }
  bool testFailedStartup() {
    if (thread_) return false;
    state_->testStartupFailure=true;
    return ensureThread() && waitForWorker(2500) && poll().status==Status::error;
  }
#endif
  BackendRetirement requestCooperativeRetirement() noexcept override {
    if (shuttingDown_)
      return BackendRetirement::pending;
    if (!thread_ || WaitForSingleObject(thread_, 0) == WAIT_OBJECT_0)
      return BackendRetirement::useShutdown;
    requestStop();
    return GetTickCount64() - *retirementStarted_ >= shutdownBudgetMs
        ? BackendRetirement::overdue : BackendRetirement::pending;
  }
  void shutdown() override {
    if (!thread_)
      return;
    if (shuttingDown_) return;
    shuttingDown_ = true;
    struct Reset { bool& value; ~Reset() { value=false; } } reset{shuttingDown_};
    requestStop();
    const auto elapsed = GetTickCount64() - *retirementStarted_;
    const DWORD remaining = elapsed < shutdownBudgetMs ? shutdownBudgetMs - static_cast<DWORD>(elapsed) : 0;
    if (!waitForWorker(remaining)) {
      state_->workerFailure(L"Waiting for the previous native graph to finish cleanup.",MEDIA_ORIGIN(retirement));
      return;
    }
    {
      std::lock_guard lock(state_->mutex);
      state_->snapshot.status = Status::stopped;
      state_->snapshot.position = 0;
    }
    CloseHandle(std::exchange(thread_, nullptr));
    retirementStarted_.reset();
  }
};
} // namespace
std::unique_ptr<Backend> makeDirectShow(const std::filesystem::path &runtime) {
  return std::make_unique<DirectShowBackend>(runtime);
}
std::wstring directShowSubtitleAt(const Backend& backend, double seconds) {
  if (const auto* player = dynamic_cast<const DirectShowBackend*>(&backend))
    if (const auto timeline = player->subtitles()) return timeline->at(seconds);
  return {};
}
std::shared_ptr<const bitmap_subtitles::Picture> directShowBitmapAt(const Backend& backend, double seconds) {
  if (const auto* player = dynamic_cast<const DirectShowBackend*>(&backend))
    if (const auto timeline = player->subtitles()) return timeline->bitmapAt(seconds);
  return {};
}
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
void directShowTestHold(Backend &backend, DWORD milliseconds) {
  if (auto direct = dynamic_cast<DirectShowBackend *>(&backend))
    direct->testHold(milliseconds);
}
void directShowTestQueueSnapshot(Backend &backend) {
  if (auto direct = dynamic_cast<DirectShowBackend *>(&backend))
    direct->testQueueSnapshot();
}
bool directShowTestIsHolding(const Backend &backend) {
  if (auto direct = dynamic_cast<const DirectShowBackend *>(&backend))
    return direct->testHolding();
  return false;
}
bool directShowTestFailedStartup(Backend &backend) {
  if (auto direct=dynamic_cast<DirectShowBackend *>(&backend))
    return direct->testFailedStartup();
  return false;
}
#endif
} // namespace media

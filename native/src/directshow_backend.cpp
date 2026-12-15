// clang-format off
#include "directshow_backend.h"
#include "audio_reference.h"
#include "audio_endpoint.h"
#include "directshow_command_queue.h"
#include "backend_debug.h"
#include "backend_runtime.h"
#include "disc_folder.h"
#include "directshow_text_subtitles.h"
#include "media_address.h"
#include "mpc_backend_composition.h"
#include "mpc_picture_clock.h"
#include "rtx_adapter.h"
#include "utf_conversion.h"
#include "win32_handle.h"
#include <dshow.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <dvdmedia.h>
#include <d3d9.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dxgi1_6.h>
#include <versionhelpers.h>
#include <wincodec.h>
#include <shlwapi.h>
#include <initguid.h>
#include "../../upstream/mpc-hc/src/thirdparty/LAVFilters/src/include/LAVVideoSettings.h"
#include "../../upstream/mpc-hc/src/thirdparty/LAVFilters/src/include/LAVAudioSettings.h"
#include "../../upstream/mpc-hc/src/thirdparty/LAVFilters/src/include/LAVSplitterSettings.h"
#include "../../upstream/mpc-video-renderer/Source/IVideoRenderer.h"
#include "../../upstream/mpc-video-renderer/Include/FilterInterfaces.h"
#include "../../upstream/mpc-video-renderer/Include/ID3DVideoMemoryConfiguration.h"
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
constexpr GUID nativeD3D11InputId = {
    0x2bb66002, 0x46b7, 0x4f13, {0x90, 0x36, 0x70, 0x53, 0x32, 0x87, 0x42, 0xbe}};

struct DisplayColorMetrics {
  bool isHdr{false};
  int maxLuminanceNits{HDR_NITS_DEF};
  int sdrWhiteNits{SDR_NITS_DEF};
};

// Read-only display HDR/white-level inspection for MPCVR configuration.
// Dynamically loads dxgi.dll so minimal unit-test targets need no -ldxgi link.
DisplayColorMetrics queryDisplayColor(HWND window) noexcept {
  DisplayColorMetrics metrics{};
  const HMONITOR monitor = window
      ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)
      : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  if (!monitor) return metrics;

  MONITORINFOEXW mi{};
  mi.cbSize = sizeof(mi);
  if (GetMonitorInfoW(monitor, &mi)) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) == ERROR_SUCCESS &&
        pathCount > 0) {
      std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
      std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
      if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
                             &modeCount, modes.data(), nullptr) == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < pathCount; ++i) {
          DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
          sourceName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
          sourceName.header.size = sizeof(sourceName);
          sourceName.header.adapterId = paths[i].sourceInfo.adapterId;
          sourceName.header.id = paths[i].sourceInfo.id;
          if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS) continue;
          if (_wcsicmp(sourceName.viewGdiDeviceName, mi.szDevice) != 0) continue;

          DISPLAYCONFIG_SDR_WHITE_LEVEL whiteLevel{};
          whiteLevel.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
          whiteLevel.header.size = sizeof(whiteLevel);
          whiteLevel.header.adapterId = paths[i].targetInfo.adapterId;
          whiteLevel.header.id = paths[i].targetInfo.id;
          if (DisplayConfigGetDeviceInfo(&whiteLevel.header) == ERROR_SUCCESS &&
              whiteLevel.SDRWhiteLevel >= 1000) {
            const double rawNits = (static_cast<double>(whiteLevel.SDRWhiteLevel) * 80.0) / 1000.0;
            const int stepped = static_cast<int>(std::lround(rawNits / SDR_NITS_STEP)) * SDR_NITS_STEP;
            metrics.sdrWhiteNits = std::clamp(stepped, SDR_NITS_MIN, SDR_NITS_MAX);
          }

          DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO colorInfo{};
          colorInfo.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
          colorInfo.header.size = sizeof(colorInfo);
          colorInfo.header.adapterId = paths[i].targetInfo.adapterId;
          colorInfo.header.id = paths[i].targetInfo.id;
          if (DisplayConfigGetDeviceInfo(&colorInfo.header) == ERROR_SUCCESS &&
              colorInfo.advancedColorEnabled) {
            metrics.isHdr = true;
          }
          break;
        }
      }
    }
  }

  win32::UniqueModule dxgi(LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (!dxgi) return metrics;
  using CreateFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
  const auto createFactory = dxgi.proc<CreateFactoryFn>("CreateDXGIFactory1");
  if (!createFactory) return metrics;
  void* rawFactory = nullptr;
  if (FAILED(createFactory(__uuidof(IDXGIFactory1), &rawFactory)) || !rawFactory) return metrics;
  auto factory = win32::ComPtr<IDXGIFactory1>::attach(static_cast<IDXGIFactory1*>(rawFactory));
  for (UINT i = 0; i < 32; ++i) {
    win32::ComPtr<IDXGIAdapter1> adapter;
    if (factory->EnumAdapters1(i, adapter.put()) != S_OK || !adapter) break;
    for (UINT j = 0; j < 32; ++j) {
      win32::ComPtr<IDXGIOutput> output;
      if (adapter->EnumOutputs(j, output.put()) != S_OK || !output) break;
      DXGI_OUTPUT_DESC desc{};
      if (FAILED(output->GetDesc(&desc)) || desc.Monitor != monitor) continue;
      win32::ComPtr<IDXGIOutput6> output6;
      if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6),
                                           reinterpret_cast<void**>(output6.put()))) && output6) {
        DXGI_OUTPUT_DESC1 desc1{};
        if (SUCCEEDED(output6->GetDesc1(&desc1))) {
          if (desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
            metrics.isHdr = true;
          if (desc1.MaxLuminance > 0.0f) {
            metrics.maxLuminanceNits = std::clamp(
                static_cast<int>(std::lround(desc1.MaxLuminance)), HDR_NITS_MIN, HDR_NITS_MAX);
          }
        }
      }
      return metrics;
    }
  }
  return metrics;
}

inline UINT compositionChangedMessage() noexcept {
  static const UINT message = RegisterWindowMessageW(vlc_composition::changedMessage);
  return message;
}

inline void notifyShellComposition(HWND shell) noexcept {
  const UINT msg = compositionChangedMessage();
  if (msg && shell && mpc_composition::ownedBy(shell, GetCurrentProcessId()))
    PostMessageW(shell, msg, 0, 0);
}

// Intercepts MPCVR's ready/extent signals so paused-dwell retirement can tear
// down the heavy DirectShow graph and hand off the exact same DirectComposition
// surface to a lightweight 1-frame still without ever dropping shell extent to 0.
struct CompositionProxy {
  HANDLE realSurface{nullptr};
  HANDLE realReady{nullptr};
  HANDLE realExtentSection{nullptr};
  volatile LONG* realExtent{nullptr};
  HWND realHost{nullptr};
  HWND realShell{nullptr};
  win32::UniqueHandle proxyReady;
  win32::UniqueHandle proxyExtentSection;
  volatile LONG* proxyExtent{nullptr};
  bool suppressWithdraw{false};
  LONG lastPublishedExtent{0};

  CompositionProxy() = default;
  CompositionProxy(const CompositionProxy&) = delete;
  CompositionProxy& operator=(const CompositionProxy&) = delete;

  ~CompositionProxy() {
    if (!suppressWithdraw && lastPublishedExtent != 0 && realReady && realExtent) {
      ResetEvent(realReady);
      InterlockedExchange(realExtent, 0);
      notifyShellComposition(realShell);
    }
    if (proxyExtent) UnmapViewOfFile(const_cast<LONG*>(proxyExtent));
    if (realExtent) UnmapViewOfFile(const_cast<LONG*>(realExtent));
  }

  bool initialize(HWND host, HANDLE surface, HANDLE ready, HANDLE extentSection,
                  bool initiallySuppressWithdraw) noexcept {
    realHost = host;
    realShell = GetAncestor(host, GA_ROOT);
    realSurface = surface;
    realReady = ready;
    realExtentSection = extentSection;
    suppressWithdraw = initiallySuppressWithdraw;
    realExtent = static_cast<volatile LONG*>(
        MapViewOfFile(realExtentSection, FILE_MAP_WRITE, 0, 0, sizeof(LONG)));
    if (!realExtent) return false;
    if (initiallySuppressWithdraw)
      lastPublishedExtent = InterlockedCompareExchange(realExtent, 0, 0);

    proxyReady.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    proxyExtentSection.reset(
        CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(LONG), nullptr));
    if (!proxyReady || !proxyExtentSection) return false;
    proxyExtent = static_cast<volatile LONG*>(
        MapViewOfFile(proxyExtentSection.get(), FILE_MAP_WRITE, 0, 0, sizeof(LONG)));
    if (!proxyExtent) return false;
    InterlockedExchange(proxyExtent, 0);
    return true;
  }

  void syncFromRenderer() noexcept {
    if (!proxyReady || !proxyExtent || !realReady || !realExtent) return;
    const LONG ext = InterlockedCompareExchange(proxyExtent, 0, 0);
    const bool ready = WaitForSingleObject(proxyReady.get(), 0) == WAIT_OBJECT_0;
    if (ready && ext != 0) {
      suppressWithdraw = false;
      if (lastPublishedExtent != ext || WaitForSingleObject(realReady, 0) != WAIT_OBJECT_0) {
        InterlockedExchange(realExtent, ext);
        SetEvent(realReady);
        lastPublishedExtent = ext;
        notifyShellComposition(realShell);
      }
    } else if (!suppressWithdraw) {
      if (lastPublishedExtent != 0 || WaitForSingleObject(realReady, 0) == WAIT_OBJECT_0) {
        ResetEvent(realReady);
        InterlockedExchange(realExtent, 0);
        lastPublishedExtent = 0;
        notifyShellComposition(realShell);
      }
    }
  }

  static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) noexcept {
    if (msg == compositionChangedMessage() && msg != 0) {
      if (auto* proxy = reinterpret_cast<CompositionProxy*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)))
        proxy->syncFromRenderer();
      return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
  }

  static LPCWSTR windowClassName() noexcept {
    static const wchar_t* const name = []() -> LPCWSTR {
      WNDCLASSEXW wc{};
      wc.cbSize = sizeof(wc);
      wc.lpfnWndProc = wndProc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.lpszClassName = L"AxleDShowCompProxy";
      if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return L"STATIC";
      return wc.lpszClassName;
    }();
    return name;
  }
};

struct CapturedFrame {
  UINT width{0}, height{0}, stride{0};
  std::vector<std::uint8_t> pixels;
};

// Lightweight 1-frame still presenter that holds the last displayed frame on
// the DirectComposition surface while the DirectShow/LAV/MPCVR decoder pool is
// retired during long (>120s) background pauses (BUG-047).
class DormantStillPresenter {
  win32::UniqueModule d3d11Module_;
  win32::ComPtr<ID3D11Device> device_;
  win32::ComPtr<ID3D11DeviceContext> context_;
  win32::ComPtr<IDXGISwapChain1> swapChain_;

public:
  ~DormantStillPresenter() { reset(); }

  void reset() noexcept {
    swapChain_.reset();
    if (context_) {
      context_->ClearState();
      context_->Flush();
    }
    context_.reset();
    device_.reset();
    d3d11Module_.reset();
  }

  bool present(HANDLE surfaceHandle, const CapturedFrame& frame) noexcept {
    reset();
    if (!surfaceHandle || !frame.width || !frame.height ||
        frame.pixels.size() < static_cast<std::size_t>(frame.stride) * frame.height)
      return false;

    d3d11Module_.reset(LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (!d3d11Module_) return false;
    using CreateDeviceFn = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT,
                                            const D3D_FEATURE_LEVEL*, UINT, UINT,
                                            ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    const auto createDevice = d3d11Module_.proc<CreateDeviceFn>("D3D11CreateDevice");
    if (!createDevice) return false;

    constexpr D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                            D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = createDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                              D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                              static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                              device_.put(), nullptr, context_.put());
    if (FAILED(hr) || !device_ || !context_) {
      hr = createDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                        static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                        device_.put(), nullptr, context_.put());
      if (FAILED(hr) || !device_ || !context_) { reset(); return false; }
    }

    win32::ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(device_->QueryInterface(__uuidof(IDXGIDevice),
                                       reinterpret_cast<void**>(dxgiDevice.put()))) || !dxgiDevice) {
      reset(); return false;
    }
    win32::ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice->GetAdapter(adapter.put())) || !adapter) { reset(); return false; }
    win32::ComPtr<IDXGIFactoryMedia> mediaFactory;
    if (FAILED(adapter->GetParent(__uuidof(IDXGIFactoryMedia),
                                  reinterpret_cast<void**>(mediaFactory.put()))) || !mediaFactory) {
      reset(); return false;
    }

    // Cap still buffer to 1280x720 preserving aspect ratio (~7 MB double-buffered VRAM max).
    UINT dstW = frame.width, dstH = frame.height;
    constexpr UINT maxW = 1280, maxH = 720;
    if (dstW > maxW || dstH > maxH) {
      const double scale = std::min(static_cast<double>(maxW) / dstW,
                                    static_cast<double>(maxH) / dstH);
      dstW = std::max<UINT>(8, static_cast<UINT>(std::lround(dstW * scale)));
      dstH = std::max<UINT>(8, static_cast<UINT>(std::lround(dstH * scale)));
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = dstW;
    desc.Height = dstH;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    if (FAILED(mediaFactory->CreateSwapChainForCompositionSurfaceHandle(
            device_.get(), surfaceHandle, &desc, nullptr, swapChain_.put())) || !swapChain_) {
      reset();
      return false;
    }

    win32::ComPtr<ID3D11Texture2D> backBuffer;
    if (FAILED(swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                     reinterpret_cast<void**>(backBuffer.put()))) || !backBuffer) {
      reset();
      return false;
    }

    if (dstW == frame.width && dstH == frame.height) {
      context_->UpdateSubresource(backBuffer.get(), 0, nullptr, frame.pixels.data(),
                                  frame.stride, frame.stride * frame.height);
    } else {
      std::vector<std::uint8_t> scaled(static_cast<std::size_t>(dstW) * dstH * 4u);
      const UINT dstStride = dstW * 4u;
      for (UINT y = 0; y < dstH; ++y) {
        const UINT srcY = std::min<UINT>(frame.height - 1, static_cast<UINT>((static_cast<std::uint64_t>(y) * frame.height) / dstH));
        const auto* srcRow = frame.pixels.data() + static_cast<std::size_t>(srcY) * frame.stride;
        auto* dstRow = scaled.data() + static_cast<std::size_t>(y) * dstStride;
        for (UINT x = 0; x < dstW; ++x) {
          const UINT srcX = std::min<UINT>(frame.width - 1, static_cast<UINT>((static_cast<std::uint64_t>(x) * frame.width) / dstW));
          std::memcpy(dstRow + static_cast<std::size_t>(x) * 4u,
                      srcRow + static_cast<std::size_t>(srcX) * 4u, 4u);
        }
      }
      context_->UpdateSubresource(backBuffer.get(), 0, nullptr, scaled.data(),
                                  dstStride, dstStride * dstH);
    }

    DXGI_PRESENT_PARAMETERS params{};
    if (FAILED(swapChain_->Present1(0, 0, &params))) {
      reset();
      return false;
    }
    context_->Flush();
    return true;
  }
};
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
  auto module = backend_runtime::loadModule(file);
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
    void operator()(HWND window) const noexcept {
      if (window) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        ::DestroyWindow(window);
      }
    }
  };
  // Declared before compositionHost and COM filters so proxy handles remain
  // valid until MpcCompositionOutput detaches during graph teardown.
  std::unique_ptr<CompositionProxy> compositionProxy;
  // The worker owns this message site for as long as the graph can render.
  std::unique_ptr<HWND__, DestroyWindow> compositionHost;
  mpc_picture::Mapping pictureClock;
  // Declaration order keeps every loaded module alive until all COM references are released.
  std::vector<Module> modules;
  Com<IGraphBuilder> graph;
  Com<IBaseFilter> source, video, audio, renderer, output, textSink;
  Com<IVideoRenderer> videoSettings;
  rtx::Output rtxOutput;
  HWND playerWindow = nullptr;
  ULONGLONG nextRtxCheck = 0;
  std::uint32_t rtxFlags = 0;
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
  bool stereoFold = false;
  int layoutChecks = 0;
  directshow_detail::ActiveFormats formats;
  int formatChecks = 4;
  ULONGLONG nextFormatCheck = 0;

  // Only native D3D11 shares the decoder's actual device with the renderer.
  // Never identify a device from a preferred index or the hidden 16x16
  // composition site alone. NV12 keeps high-depth/HDR paths unchanged.
  bool rtxEligible(const Settings_t& settings) noexcept {
    long width = 0, height = 0;
    if (!settings.bUseD3D11 || !settings.bVPScaling || !settings.VPFmts.bNV12 ||
        settings.bVPRTXVideoHDR || !videoSettings->GetActive() || !basicVideo || !video ||
        basicVideo->GetVideoSize(&width, &height) != S_OK || !rtx::supportsSize(width, height)) return false;

    ILAVVideoStatus* rawStatus = nullptr;
    if (FAILED(video->QueryInterface(IID_ILAVVideoStatus, reinterpret_cast<void**>(&rawStatus))) || !rawStatus)
      return false;
    Com<ILAVVideoStatus> decoder(rawStatus);
    const auto mode = decoder->GetActiveDecoderName();
    if (!mode || wcscmp(mode, L"d3d11 native")) return false;
    BSTR device = nullptr;
    const auto hr = decoder->GetHWAccelActiveDevice(&device);
    std::unique_ptr<OLECHAR, decltype(&SysFreeString)> name(device, SysFreeString);
    if (hr != S_OK || !name || !rtx::supportedModel({device, SysStringLen(device)})) return false;

    IEnumPins* rawPins = nullptr;
    if (FAILED(renderer->EnumPins(&rawPins)) || !rawPins) return false;
    Com<IEnumPins> pins(rawPins);
    IPin* nextPin = nullptr;
    while (pins->Next(1, &nextPin, nullptr) == S_OK) {
      Com<IPin> pin(nextPin);
      PIN_DIRECTION direction{};
      if (FAILED(pin->QueryDirection(&direction)) || direction != PINDIR_INPUT) continue;
      ID3D11DecoderConfiguration* rawInput = nullptr;
      if (FAILED(pin->QueryInterface(nativeD3D11InputId, reinterpret_cast<void**>(&rawInput))) || !rawInput)
        return false;
      Com<ID3D11DecoderConfiguration> input(rawInput);
      AM_MEDIA_TYPE type{};
      if (pin->ConnectionMediaType(&type) != S_OK) return false;
      const bool nv12 = type.majortype == MEDIATYPE_Video && type.subtype == MEDIASUBTYPE_NV12;
      CoTaskMemFree(type.pbFormat);
      if (type.pUnk) type.pUnk->Release();
      return nv12 && rtxOutput.permitted(playerWindow, input->GetD3D11AdapterIndex(), {device, SysStringLen(device)});
    }
    return false;
  }

  // Graph apartment only. An explicit command revalidates the output and
  // driver preference even if the last published status is still recent.
  bool refreshRtx(std::optional<bool> command = {}) noexcept {
    if (!videoSettings) return false;
    const auto now = GetTickCount64();
    if (!command && now < nextRtxCheck) return true;
    nextRtxCheck = now + 3000;
    Settings_t current;
    videoSettings->GetSettings(current);
    const bool eligible = rtxEligible(current);
    const bool want = eligible && command.value_or((rtxFlags & rtx::requested) != 0);
    // The 1440p setting is MPCVR's input-size limit, never a quality level.
    const int target = want ? SUPERRES_1440p : SUPERRES_Disable;
    // Do not silently retry an enable that the renderer rejected.
    if (current.iVPSuperRes != target && (command || !want)) {
      current.iVPSuperRes = target;
      videoSettings->SetSettings(current);
      Settings_t confirmed;
      videoSettings->GetSettings(confirmed);
      current = confirmed;
    }
    // Readback establishes only the renderer request. MPCVR does not expose
    // the driver's per-frame execution status over this interface.
    rtxFlags = eligible ? rtx::available | (want ? rtx::requested : 0u) |
               (current.iVPSuperRes == SUPERRES_1440p ? rtx::rendererEnabled : 0u) : 0u;
    return current.iVPSuperRes == target && (!command.value_or(false) || eligible);
  }

  template<class Char, size_t N>
  static void copyFormat(char (&dest)[N], const Char *name) noexcept {
    if (!name) return;
    for (size_t i = 0; i < N; ++i) {
      const auto c = name[i];
      if (!c) { dest[i] = 0; return; }
      if (c < 32 || c > 126 || c == '/' || c == '\\' || c == ':') break;
      dest[i] = static_cast<char>(c);
    }
    dest[0] = 0;
  }

  // LAV initializes asynchronously. Sample briefly on open and track changes,
  // then publish the cached value with each snapshot. Never transfer COM pointers.
  void sampleFormats() noexcept {
    if (!formatChecks || GetTickCount64() < nextFormatCheck) return;
    nextFormatCheck = GetTickCount64() + 120;
    --formatChecks;
    ILAVVideoStatus *v = nullptr;
    if (video && SUCCEEDED(video->QueryInterface(IID_ILAVVideoStatus, reinterpret_cast<void **>(&v))) && v) {
      Com<ILAVVideoStatus> status(v);
      copyFormat(formats.decoder, status->GetActiveDecoderName());
    }
    ILAVAudioStatus *a = nullptr;
    if (audio && SUCCEEDED(audio->QueryInterface(IID_ILAVAudioStatus, reinterpret_cast<void **>(&a))) && a) {
      Com<ILAVAudioStatus> status(a);
      LPCSTR codec = nullptr;
      int channels = 0, rate = 0;
      if (status->GetDecodeDetails(&codec, nullptr, &channels, &rate, nullptr) == S_OK) {
        copyFormat(formats.codec, codec);
        formats.decodedChannels = channels;
        formats.sampleRate = rate;
        formats.stereoFold = stereoFold ? 1 : 0;
      }
      formats.outputChannels = status->GetOutputDetails(nullptr, &channels, nullptr, nullptr) == S_OK ? channels : 0;
    }
  }

  void configureStereoFold(bool newTrack = true) {
    if (!audio || dvdControl) return;
    // LAV publishes its decoded channel mask after the first audio frame.
    // Retry at most 20 worker polls, never from the UI or after it settles.
    if (newTrack) {
      layoutChecks = 20;
      formats = {};
      formatChecks = 4;
      nextFormatCheck = 0;
    }
    if (layoutChecks <= 0) return;
    --layoutChecks;
    ILAVAudioStatus *info = nullptr;
    if (FAILED(audio->QueryInterface(IID_ILAVAudioStatus, reinterpret_cast<void **>(&info))) || !info) return;
    Com<ILAVAudioStatus> status(info);
    int channels = 0;
    DWORD mask = 0;
    // Only standard 5.1 and 7.1 PCM layouts need explicit folding. Avoid
    // upmix, LFE injection, normalization and changes to encoded bitstreams.
    const bool decoded = status->GetDecodeDetails(nullptr, nullptr, &channels, nullptr, &mask) == S_OK;
    if (decoded && mask) layoutChecks = 0;
    const auto levels = decoded ? audio_reference::surroundLevel(channels, mask) : 0;
    const auto surround = levels && audio_endpoint::stereoDefaults() ? levels : 0;
    if (!surround && !stereoFold) return;
    auto settings = query<ILAVAudioSettings>(audio.get(), IID_ILAVAudioSettings);
    if (stereoFold) {
      require(settings->SetMixingEnabled(FALSE), L"Release previous stereo mix");
      stereoFold = false;
    }
    // All changes are runtime-only. Enable the mix last so that an
    // unsupported setting leaves normal output negotiation available.
    if (surround && settings->SetMixingLayout(0x3) == S_OK &&
        settings->SetMixingMode(MatrixEncoding_None) == S_OK &&
        settings->SetMixingFlags(LAV_MIXING_FLAG_UNTOUCHED_STEREO | LAV_MIXING_FLAG_CLIP_PROTECTION) == S_OK &&
        settings->SetMixingLevels(7071, surround, 0) == S_OK)
      stereoFold = settings->SetMixingEnabled(TRUE) == S_OK;
  }

  ~NativeGraph() {
    // Stop accepting new cues and drop buffered pixels before any blocking
    // COM call. Graph, filter modules and the window remain worker-owned.
    if (textTimeline) textTimeline->retire();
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

  HWND attachCompositionHost(HWND host, bool initiallySuppressWithdraw = false) {
    using namespace mpc_composition;
    const wchar_t* const names[]{surfaceProperty, readyProperty, extentProperty};
    HANDLE inputs[]{GetPropW(host, names[0]), GetPropW(host, names[1]), GetPropW(host, names[2])};
    if (!inputs[0] && !inputs[1] && !inputs[2]) return host;
    if (!inputs[0] || !inputs[1] || !inputs[2] || !ownedBy(host, GetCurrentProcessId()))
      throw std::runtime_error("The video composition contract is incomplete.");

    auto proxy = std::make_unique<CompositionProxy>();
    if (!proxy->initialize(host, inputs[0], inputs[1], inputs[2], initiallySuppressWithdraw))
      throw std::runtime_error("Could not initialize the MPC composition proxy.");

    // Place the hidden site on the player window's actual monitor so MPCVR's
    // FillDisplayParams() and IDXGISwapChain1::GetContainingOutput() bind to
    // the real display output instead of hardcoding primary-monitor (0, 0) (R01).
    const HWND root = GetAncestor(host, GA_ROOT);
    int originX = 0, originY = 0;
    if (const HMONITOR monitor = MonitorFromWindow(root ? root : host, MONITOR_DEFAULTTONEAREST)) {
      MONITORINFO mi{};
      mi.cbSize = sizeof(mi);
      if (GetMonitorInfoW(monitor, &mi)) {
        originX = mi.rcMonitor.left;
        originY = mi.rcMonitor.top;
      }
    }

    // MPCVR finds the three handles on its native root. The graph borrows the
    // real DirectComposition surface handle while proxying ready/extent through
    // its worker-owned window so paused-dwell retirement never flashes extent=0.
    compositionHost.reset(CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, CompositionProxy::windowClassName(), L"",
        WS_POPUP | WS_DISABLED, originX, originY, 16, 16, root, nullptr,
        GetModuleHandleW(nullptr), nullptr));
    if (!compositionHost)
      throw std::runtime_error("Could not create the MPC composition site.");
    SetWindowLongPtrW(compositionHost.get(), GWLP_USERDATA, reinterpret_cast<LONG_PTR>(proxy.get()));

    HANDLE proxyInputs[]{inputs[0], proxy->proxyReady.get(), proxy->proxyExtentSection.get()};
    for (std::size_t i = 0; i < std::size(names); ++i) {
      if (!SetPropW(compositionHost.get(), names[i], proxyInputs[i]))
        throw std::runtime_error("Could not publish the MPC composition surface.");
    }
    if (!SetPropW(compositionHost.get(), noticeHostProperty, compositionHost.get()))
      throw std::runtime_error("Could not publish the MPC composition notice endpoint.");
    compositionProxy = std::move(proxy);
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
            const std::function<void()> &cancelled, bool initiallySuppressWithdraw = false) {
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
      directshow_detail::configureBoundedQueue(*sourceSettings, local_read::boundedPrefetch(path));
      require(sourceSettings->SetSubtitleMode(LAVSubtitleMode_Default), L"Enable local subtitle tracks");
      require(graph->AddFilter(source.get(), L"App-local LAV Splitter Source"), L"Add splitter");
      auto file = query<IFileSourceFilter>(source.get(), IID_IFileSourceFilter);
      cancelled();
      requireAt(file->Load(path.c_str(), nullptr), L"Open media source", MEDIA_ORIGIN(sourceRejected));
    }
    cancelled();
    const bool hasVideo = disc || findPin(source.get(), PINDIR_OUTPUT, &MEDIATYPE_Video);
    if (hasVideo) {
      // MPC Video Renderer runs strictly in D3D11 mode (`bUseD3D11 = true`), so
      // skip eagerly loading and pinning legacy DirectX 9 `D3DX9_43.dll` (~3 MB).
      video = load(runtime / L"LAVFilters64" / L"LAVVideo.ax", videoClass);
      auto settings = query<ILAVVideoSettings>(video.get(), IID_ILAVVideoSettings);
      require(settings->SetRuntimeConfig(TRUE), L"Set video runtime configuration");
      // Use 1 FFmpeg feeder thread when D3D11VA hardware decode is supported so
      // hardware decoding avoids duplicating multi-thread DPB staging pools (BUG-001).
      const DWORD decodeThreads = settings->CheckHWAccelSupport(HWAccel_D3D11) != 0
          ? directshow_detail::lavVideoHardwareThreads
          : directshow_detail::lavVideoDecodeThreads;
      settings->SetNumThreads(decodeThreads);
      require(settings->SetHWAccel(HWAccel_D3D11), L"Choose D3D11 decoding");
      require(settings->SetHWAccelResolutionFlags(LAVHWResFlag_SD | LAVHWResFlag_HD | LAVHWResFlag_UHD),
              L"Choose hardware resolution classes");
      require(graph->AddFilter(video.get(), L"App-local LAV Video"), L"Add video decoder");
      const HWND target = attachCompositionHost(host, initiallySuppressWithdraw);
      playerWindow = GetAncestor(host, GA_ROOT);
      const auto display = queryDisplayColor(playerWindow ? playerWindow : host);
      renderer = loadRenderer(runtime / L"MPCVR" / L"MpcVideoRenderer64.ax");
      videoSettings = query<IVideoRenderer>(renderer.get(), rendererSettingsId);
      Settings_t configured;
      configured.bUseD3D11 = true;
      configured.bShowStats = false;
      // Keep internal processing at 4 B/px (8-bit on SDR, 10-bit on HDR) instead
      // of 8 B/px FP16 (BUG-001).
      configured.iTexFormat = display.isHdr ? TEXFMT_10INT : TEXFMT_8INT;
      // Fix R01: eliminate the hidden-HWND Flip swap chain on SDR (MpcCompositionOutput
      // owns its own FLIP_SEQUENTIAL composition swap chain) and pace Present1 with
      // kernel IDXGIOutput::WaitForVBlank() (0% CPU) instead of letting unpaced
      // Present1(1, 0) enter NVIDIA nvwgf2umx's user-mode Sleep(0)/QPC busy-wait loop.
      configured.iSwapEffect = SWAPEFFECT_Discard;
      configured.bExclusiveFS = false;
      configured.bVBlankBeforePresent = true;
      configured.bAdjustPresentTime = false;
      configured.bReinitByDisplay = false;
      // Configure HDR/Dolby Vision accurately without altering system display settings.
      configured.iHdrToggleDisplay = HDRTD_Disabled;
      configured.bHdrPassthrough = display.isHdr;
      configured.bHdrPreferDoVi = true;
      configured.bHdrLocalToneMapping = false;
      configured.iHdrDoviToneMappingType = 6; // ST 2094-10
      configured.iHdrDisplayMaxNits = display.maxLuminanceNits;
      configured.bConvertToSdr = !display.isHdr;
      configured.iSDRDisplayNits = display.sdrWhiteNits;
      configured.bVPRTXVideoHDR = false;
      configured.iVPSuperRes = SUPERRES_Disable;
      videoSettings->SetSettings(configured);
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
      if (!disc) configureStereoFold();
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
    return directshow_detail::applyGraphVolume(static_cast<bool>(output), [&]() -> HRESULT {
      if (!basicAudio) return E_NOINTERFACE;
      return basicAudio->put_Volume(audio_reference::directShow(value, muted));
    });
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
    else if (streams && id >= 0) {
      require(streams->Enable(static_cast<long>(id), AMSTREAMSELECTENABLE_ENABLE), L"Select audio stream");
      configureStereoFold();
    }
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
    case DiscAction::open:
    case DiscAction::popup: break;
    }
    return E_INVALIDARG;
  }
  HRESULT chapter(int direction) {
    if (!dvdControl) return E_NOTIMPL;
    return direction < 0 ? dvdControl->PlayPrevChapter(DVD_CMD_FLAG_Flush, nullptr)
                         : dvdControl->PlayNextChapter(DVD_CMD_FLAG_Flush, nullptr);
  }
  Snapshot poll(Snapshot snapshot) {
    if (layoutChecks > 0) configureStereoFold(false);
    if (compositionProxy) compositionProxy->syncFromRenderer();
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
  std::optional<CapturedFrame> captureDisplayedImage() noexcept {
    if (!renderer) return {};
    IExFilterConfig* rawConfig = nullptr;
    if (FAILED(renderer->QueryInterface(rendererConfigId, reinterpret_cast<void**>(&rawConfig))) || !rawConfig)
      return {};
    Com<IExFilterConfig> config(rawConfig);
    void* dib = nullptr;
    unsigned size = 0;
    const HRESULT hr = config->Flt_GetBin("displayedImage", &dib, &size);
    win32::UniqueLocalMem freeDib(dib);
    if (FAILED(hr) || !dib || size < sizeof(BITMAPINFOHEADER)) return {};
    const auto* header = static_cast<const BITMAPINFOHEADER*>(dib);
    const auto layout = directshow_detail::snapshotLayout(*header, size);
    if (!layout) return {};
    const auto byteCount = static_cast<std::size_t>(layout->stride) * layout->height;
    try {
      CapturedFrame frame{layout->width, layout->height, layout->stride, std::vector<std::uint8_t>(byteCount)};
      std::memcpy(frame.pixels.data(), static_cast<const std::uint8_t*>(dib) + header->biSize, byteCount);
      return frame;
    } catch (...) {
      return {};
    }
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
using directshow_detail::Outcome;
using TrackList = std::shared_ptr<const std::vector<Track>>;
TrackList updatedTracks(TrackList previous, std::vector<Track> tracks) {
  if (previous && std::ranges::equal(*previous, tracks, [](const Track& a, const Track& b) {
      return a.id == b.id && a.selected == b.selected && a.name == b.name;
  })) return previous;
  return std::make_shared<const std::vector<Track>>(std::move(tracks));
}
struct Shared {
  diagnostic::Sink diagnosticSink;
  std::mutex mutex;
  Backend::StateChangedCallback stateChanged;
  Snapshot snapshot;
  TrackList audio, subtitles;
  directshow_detail::ActiveFormats formats;
  std::uint32_t rtxFlags = 0;
  NavigationChoices navigation;
  std::shared_ptr<text_subtitles::Timeline> textTimeline;
  std::deque<Command> commands;
  std::optional<Command> geometry;
  std::uint64_t nextToken = 0;
  directshow_detail::CommandHistory history;
  std::optional<Kind> lastApplied;
  struct Warning {
    std::wstring message;
    diagnostic::Origin origin;
  };
  std::deque<Warning> warnings;
  std::uint64_t missedWarnings = 0;
  std::atomic<bool> stopping{false};
  std::atomic<bool> cleanupComplete{true};
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
  std::atomic<bool> testHolding{false};
  std::atomic<bool> testStartupFailure{false};
#endif
  std::atomic<unsigned> generation{0};
  std::atomic<DWORD> workerId{0};
  win32::UniqueHandle wake{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
  int desiredVolume = 70;
  bool desiredMute = false;
  double desiredRate = 1;
  bool hasVideo = false;
  std::filesystem::path runtime;
  explicit Shared(std::filesystem::path path) : runtime(std::move(path)) {}
  void notifyStateChanged() noexcept {
    Backend::StateChangedCallback callback;
    {
      std::lock_guard lock(mutex);
      callback = stateChanged;
    }
    if (!callback) return;
    try { callback(); } catch (...) {}
  }
  void publish(unsigned generationId, Snapshot value, TrackList tracks = {},
               directshow_detail::ActiveFormats current = {}, std::uint32_t rtxReport = 0) {
    bool changed = false;
    {
      std::lock_guard lock(mutex);
      if (generationId != generation.load())
        return;
      changed = snapshot.status != value.status ||
                std::fabs(snapshot.position - value.position) >= 0.05 ||
                std::fabs(snapshot.duration - value.duration) >= 0.05 ||
                snapshot.error != value.error ||
                rtxFlags != rtxReport;
      snapshot = std::move(value);
      audio = std::move(tracks);
      formats = current;
      rtxFlags = rtxReport;
    }
    if (changed) notifyStateChanged();
  }
  void publishNavigation(unsigned generationId, NavigationChoices choices, TrackList tracks,
                         std::shared_ptr<text_subtitles::Timeline> timeline = {}) {
    std::lock_guard lock(mutex);
    if (generationId != generation.load()) return;
    navigation = std::move(choices);
    subtitles = std::move(tracks);
    textTimeline = std::move(timeline);
  }
  void cancelPendingLocked() {
    for (const auto& command : commands) history.finish(command, Outcome::cancelled);
    commands.clear();
    if (geometry) history.finish(*geometry, Outcome::cancelled);
    geometry.reset();
    warnings.clear();
    missedWarnings = 0;
  }
  void complete(Command& command, Outcome outcome, diagnostic::Origin origin = {}, std::wstring warning = {}) {
    {
      std::lock_guard lock(mutex);
      history.finish(command, outcome, origin);
      command.token = 0;
      if (outcome == Outcome::applied && command.generation == generation.load() && !stopping) {
        lastApplied = command.kind;
        if (command.kind == Kind::volume) desiredVolume = static_cast<int>(command.value);
        if (command.kind == Kind::mute) desiredMute = command.value != 0;
        if (command.kind == Kind::rate) desiredRate = command.value;
      }
      if (!warning.empty() && !stopping && command.generation == generation.load()) {
        // Resize and other successes cannot erase a warning before the UI polls.
        if (warnings.size() == 128) {
          warnings.pop_front();
          ++missedWarnings;
        }
        warnings.push_back({std::move(warning), origin});
      }
    }
    notifyStateChanged();
  }
  void finish() {
    {
      std::lock_guard lock(mutex);
      if (stopping) {
        snapshot.status = Status::stopped;
        snapshot.position = 0;
      }
      cancelPendingLocked();
      audio.reset();
      subtitles.reset();
      navigation = {};
      textTimeline.reset();
      hasVideo = false;
      rtxFlags = 0;
      workerId = 0;
      cleanupComplete = true;
    }
    notifyStateChanged();
  }
  void workerFailure(const wchar_t* message, diagnostic::Origin origin) noexcept {
    try {
      {
        std::lock_guard lock(mutex);
        snapshot.status=Status::error;
        snapshot.error=message;
        snapshot.origin=origin;
        diagnosticSink.publish(snapshot.origin);
      }
      notifyStateChanged();
    } catch (...) { debugCaughtBackendException("DirectShow failure report: "); }
  }
};

struct DormantSession {
  std::wstring path;
  HWND videoHost{nullptr};
  double position{0.0};
  double duration{0.0};
  double rate{1.0};
  int volume{70};
  bool muted{false};
  int activeAudioTrack{-1};
  int activeSubtitleTrack{-1};
  std::wstring externalSubtitlePath;
  double subtitleDelay{0.0};
  bool rtxRequested{false};
  bool hasVideo{false};
  HANDLE realReady{nullptr};
  HANDLE realExtentSection{nullptr};
  HWND realShell{nullptr};
  directshow_detail::ActiveFormats formats{};
  std::uint32_t rtxFlags{0};
  std::unique_ptr<DormantStillPresenter> still;

  void releaseSurfaceOwnershipWithoutWithdraw() noexcept {
    still.reset();
    realReady = nullptr;
    realExtentSection = nullptr;
    realShell = nullptr;
  }

  void withdrawRealSurface() noexcept {
    still.reset();
    if (realReady && realExtentSection) {
      if (auto* ext = static_cast<volatile LONG*>(
              MapViewOfFile(realExtentSection, FILE_MAP_WRITE, 0, 0, sizeof(LONG)))) {
        ResetEvent(realReady);
        InterlockedExchange(ext, 0);
        UnmapViewOfFile(const_cast<LONG*>(ext));
        notifyShellComposition(realShell);
      }
    }
    realReady = nullptr;
    realExtentSection = nullptr;
    realShell = nullptr;
  }

  ~DormantSession() { withdrawRealSurface(); }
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
    std::unique_ptr<DormantSession> dormant;
    unsigned activeGeneration = 0;
    Snapshot snapshot;
    TrackList trackCache, subtitleCache;
    bool subtitlesChanged = false;
    std::wstring openPath;
    HWND openHost = nullptr;
    std::wstring externalSubPath;
    double externalSubDelay = 0.0;
    ULONGLONG pausedSinceMs = 0;

    auto cancelled = [&] {
      if (state->stopping || activeGeneration != state->generation.load())
        throw std::runtime_error("Media opening was cancelled.");
    };

    auto wakeDormant = [&](bool startPlaying, std::optional<double> overrideSeek) {
      if (!dormant) return;
      auto saved = std::move(dormant);
      // Unbind the 1-frame still from the DirectComposition surface handle before
      // MPCVR creates its composition swap chain, without ever dropping extent to 0.
      saved->releaseSurfaceOwnershipWithoutWithdraw();
      auto next = std::make_unique<NativeGraph>();
      next->open(state->runtime, saved->path, saved->videoHost, cancelled, saved->hasVideo);
      cancelled();
      require(next->setVolume(saved->volume, saved->muted), L"Restore audio level");
      if (saved->rate != 1.0 && !next->dvdInfo)
        require(next->setRate(saved->rate), L"Restore playback rate");
      if (saved->activeAudioTrack >= 0) {
        try { next->audioTrack(saved->activeAudioTrack); } catch (...) {}
      }
      if (next->textTimeline) {
        if (!saved->externalSubtitlePath.empty())
          next->textTimeline->external(saved->externalSubtitlePath);
        if (saved->subtitleDelay != 0.0)
          next->textTimeline->delay(saved->subtitleDelay);
        try { next->subtitleTrack(saved->activeSubtitleTrack); } catch (...) {}
      }
      const double resumePos = overrideSeek.value_or(saved->position);
      if (next->seeking && resumePos > 0.0) {
        const double clamped = saved->duration > 0.0
            ? std::clamp(resumePos, 0.0, saved->duration)
            : std::max(0.0, resumePos);
        require(next->seek(clamped), L"Restore paused position");
      }
      if (startPlaying) {
        require(next->control->Run(), L"Resume playback");
      } else {
        require(next->control->Pause(), L"Preroll resumed frame");
        OAFilterState prerollState = State_Stopped;
        next->control->GetState(500, &prerollState);
      }
      cancelled();
      if (saved->rtxRequested) next->refreshRtx(true);
      trackCache = updatedTracks(trackCache, next->audioTracks());
      subtitlesChanged = true;
      {
        std::lock_guard lock(state->mutex);
        state->hasVideo = static_cast<bool>(next->renderer);
      }
      openPath = saved->path;
      openHost = saved->videoHost;
      externalSubPath = saved->externalSubtitlePath;
      externalSubDelay = saved->subtitleDelay;
      snapshot.position = resumePos;
      snapshot.status = startPlaying ? Status::playing : Status::paused;
      pausedSinceMs = startPlaying ? 0 : GetTickCount64();
      graph = std::move(next);
    };

    while (!state->stopping) {
      std::deque<Command> commands;
      struct BatchGuard {
        Shared& state;
        std::deque<Command>& batch;
        ~BatchGuard() {
          if (std::none_of(batch.begin(), batch.end(), [](const auto& c) { return c.token; })) return;
          std::lock_guard lock(state.mutex);
          for (const auto& command : batch) state.history.finish(command, Outcome::cancelled);
        }
      } batchGuard{*state, commands};
      {
        std::lock_guard lock(state->mutex);
        commands.swap(state->commands);
        if (state->geometry) {
          commands.push_back(std::move(*state->geometry));
          state->geometry.reset();
        }
      }
      for (auto &command : commands) {
        if (state->stopping)
          break;
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
        if (command.kind == Kind::testSilentGraph && command.generation == state->generation.load()) {
          // An inert graph exercises the real savePng audio-only refusal and
          // subsequent silent volume and resize handlers without a renderer.
          dormant.reset();
          activeGeneration = command.generation;
          graph = std::make_unique<NativeGraph>();
          snapshot = {};
          snapshot.status = Status::paused;
          pausedSinceMs = 0;
          state->complete(command, Outcome::applied);
          continue;
        }
#endif
        if (command.generation != state->generation.load() ||
            (command.kind != Kind::open && command.generation != activeGeneration)) {
          state->complete(command, Outcome::cancelled);
          continue;
        }
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
        if (command.kind == Kind::testHold) {
          state->testHolding = true;
          Sleep(static_cast<DWORD>(command.value));
          state->testHolding = false;
          state->complete(command, Outcome::applied);
          continue;
        }
#endif
        try {
          if (command.kind == Kind::open) {
            dormant.reset();
            graph.reset();
            trackCache.reset();
            subtitleCache.reset();
            externalSubPath.clear();
            externalSubDelay = 0.0;
            pausedSinceMs = 0;
            openPath = command.text;
            openHost = command.video;
            activeGeneration = command.generation;
            snapshot = {};
            snapshot.path = command.text;
            snapshot.title = std::filesystem::path(command.text).filename().wstring();
            snapshot.status = Status::opening;
            auto next = std::make_unique<NativeGraph>();
            next->open(state->runtime, command.text, command.video, cancelled);
            cancelled();
            int volume;
            bool muted;
            double speed;
            {
              std::lock_guard lock(state->mutex);
              volume = state->desiredVolume;
              muted = state->desiredMute;
              speed = state->desiredRate;
            }
            require(next->setVolume(volume, muted), L"Set initial audio level");
            snapshot.volume = volume;
            snapshot.muted = muted;
            snapshot.rate = speed;
            if (speed != 1 && !next->dvdInfo)
              require(next->setRate(speed), L"Set initial rate");
            else if (next->dvdInfo)
              snapshot.rate = 1;
            require(next->control->Run(), L"Start media");
            cancelled();
            trackCache = updatedTracks({}, next->audioTracks());
            subtitlesChanged = true;
            {
              std::lock_guard lock(state->mutex);
              state->hasVideo = static_cast<bool>(next->renderer);
            }
            graph = std::move(next);
          } else if (dormant && !graph) {
            // Serve non-decoding updates directly while keeping the decoder pool
            // retired, and transparently wake at exact PTS on play/seek/scrub/track.
            switch (command.kind) {
            case Kind::pause:
              break;
            case Kind::volume:
              dormant->volume = static_cast<int>(command.value);
              snapshot.volume = dormant->volume;
              break;
            case Kind::mute:
              dormant->muted = command.value != 0;
              snapshot.muted = dormant->muted;
              break;
            case Kind::resize:
              // DirectComposition stretches the retained still surface automatically.
              break;
            case Kind::stop:
              dormant.reset();
              snapshot.status = Status::stopped;
              snapshot.position = 0;
              break;
            case Kind::play:
              wakeDormant(true, std::nullopt);
              break;
            case Kind::preview:
            case Kind::seek: {
              const double target = std::min(
                  command.value, snapshot.duration > 0 ? snapshot.duration : command.value);
              wakeDormant(false, target);
              break;
            }
            case Kind::rate:
              wakeDormant(false, std::nullopt);
              require(graph->setRate(command.value), L"Set playback rate");
              snapshot.rate = command.value;
              break;
            case Kind::audio:
              wakeDormant(false, std::nullopt);
              graph->audioTrack(static_cast<int>(command.value));
              trackCache = updatedTracks(trackCache, graph->audioTracks());
              break;
            case Kind::subtitle:
              wakeDormant(false, std::nullopt);
              graph->subtitleTrack(static_cast<int>(command.value));
              subtitlesChanged = true;
              break;
            case Kind::subtitleFile:
              wakeDormant(false, std::nullopt);
              if (!graph->textTimeline || !graph->textTimeline->external(command.text))
                throw std::runtime_error("The subtitle file has no readable SRT, WebVTT or ASS text cues.");
              externalSubPath = command.text;
              subtitlesChanged = true;
              break;
            case Kind::subtitleDelay:
              wakeDormant(false, std::nullopt);
              if (!graph->textTimeline) throw std::runtime_error("Subtitle timing is unavailable.");
              graph->textTimeline->delay(command.value);
              externalSubDelay = command.value;
              break;
            case Kind::snapshot:
              wakeDormant(false, std::nullopt);
              graph->savePng(command.text);
              break;
            case Kind::rtx:
              wakeDormant(false, std::nullopt);
              if (!graph->refreshRtx(command.value != 0))
                throw std::runtime_error("RTX Video Super Resolution is unavailable for this video or display.");
              break;
            case Kind::navigation:
            case Kind::chapter:
              wakeDormant(false, std::nullopt);
              if (command.kind == Kind::navigation)
                require(graph->selectNavigation(command.navigation, static_cast<int>(command.value),
                                                command.title), L"Select DVD navigation");
              else
                require(graph->chapter(static_cast<int>(command.value)), L"Change DVD chapter");
              break;
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
            case Kind::testHold:
            case Kind::testSilentGraph:
              break;
#endif
            case Kind::open:
              break;
            }
          } else if (graph) {
            if (command.kind != Kind::volume && command.kind != Kind::mute &&
                command.kind != Kind::resize) {
              pausedSinceMs = 0;
            }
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
              trackCache = updatedTracks(trackCache, graph->audioTracks());
              break;
            case Kind::subtitle:
              graph->subtitleTrack(static_cast<int>(command.value));
              subtitlesChanged = true;
              break;
            case Kind::subtitleFile:
              if (!graph->textTimeline || !graph->textTimeline->external(command.text))
                throw std::runtime_error("The subtitle file has no readable SRT, WebVTT or ASS text cues.");
              externalSubPath = command.text;
              subtitlesChanged = true;
              break;
            case Kind::subtitleDelay:
              if (!graph->textTimeline) throw std::runtime_error("Subtitle timing is unavailable.");
              graph->textTimeline->delay(command.value);
              externalSubDelay = command.value;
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
            case Kind::rtx:
              if (!graph->refreshRtx(command.value != 0))
                throw std::runtime_error("RTX Video Super Resolution is unavailable for this video or display.");
              break;
#ifdef FLUENTMEDIA_DIRECTSHOW_TEST_HOOKS
            case Kind::testHold:
            case Kind::testSilentGraph:
              break;
#endif
            case Kind::open:
              break;
            }
          } else {
            state->complete(command, Outcome::cancelled);
            continue;
          }
          state->complete(command, Outcome::applied);
        } catch (const std::exception &failure) {
          if (activeGeneration != state->generation.load() || state->stopping) {
            dormant.reset();
            graph.reset();
            state->complete(command, Outcome::cancelled);
            continue;
          }
          if ((graph || dormant) && command.kind != Kind::open) {
            // A rejected control leaves the graph alive. The next poll still
            // reports its true transport state and any separate EC_ERRORABORT.
            auto origin = failureOrigin(failure,MEDIA_ORIGIN(transportRejected)).warning(diagnostic::Cause::transportRejected);
            state->diagnosticSink.publish(origin, diagnostic::Publication::command);
            state->complete(command, Outcome::failed, origin, widen(failure.what()));
          } else {
            dormant.reset();
            graph.reset();
            snapshot.status = Status::error;
            snapshot.error = widen(failure.what());
            snapshot.origin = failureOrigin(failure,MEDIA_ORIGIN(graphOpen));
            state->diagnosticSink.publish(snapshot.origin);
            state->complete(command, Outcome::failed, snapshot.origin);
          }
        }
      }
      if (graph && !state->stopping) {
        try {
          snapshot = graph->poll(snapshot);
          if (graph->dvdInfo) {
            trackCache = updatedTracks(trackCache, graph->audioTracks());
            subtitleCache = updatedTracks(subtitleCache, graph->subtitleTracks());
            state->publishNavigation(activeGeneration, graph->navigation(), subtitleCache);
          } else if (graph->textTimeline && subtitlesChanged) {
            subtitleCache = updatedTracks(subtitleCache, graph->subtitleTracks());
            state->publishNavigation(activeGeneration, {}, subtitleCache, graph->textTimeline);
            subtitlesChanged = false;
          }
          if (snapshot.status == Status::playing || snapshot.status == Status::paused) {
            graph->sampleFormats();
            graph->refreshRtx();
          }
          // BUG-047: After 120s continuously paused on seekable non-DVD media,
          // retire the LAV/MPCVR decoder pool while retaining the last displayed
          // frame on the DirectComposition surface and exact PTS for instant wake.
          if (snapshot.status == Status::paused && !graph->dvdInfo && !graph->ended &&
              graph->seeking && snapshot.duration > 0.0 && !openPath.empty() &&
              (graph->compositionProxy || !graph->renderer)) {
            const auto now = GetTickCount64();
            if (!pausedSinceMs) {
              pausedSinceMs = now;
            } else if (now - pausedSinceMs >= directshow_detail::pausedDwellRetireMs) {
              const bool hadVideo = static_cast<bool>(graph->renderer);
              std::optional<CapturedFrame> stillFrame;
              if (hadVideo) stillFrame = graph->captureDisplayedImage();
              if (!hadVideo || stillFrame) {
                auto session = std::make_unique<DormantSession>();
                session->path = openPath;
                session->videoHost = openHost;
                session->position = snapshot.position;
                session->duration = snapshot.duration;
                session->rate = snapshot.rate;
                session->volume = snapshot.volume;
                session->muted = snapshot.muted;
                if (trackCache) {
                  for (const auto& tr : *trackCache) {
                    if (tr.selected) { session->activeAudioTrack = tr.id; break; }
                  }
                }
                if (graph->textTimeline)
                  session->activeSubtitleTrack = graph->textTimeline->selection().first;
                session->externalSubtitlePath = externalSubPath;
                session->subtitleDelay = externalSubDelay;
                session->rtxRequested = (graph->rtxFlags & rtx::requested) != 0;
                session->hasVideo = hadVideo;
                session->formats = graph->formats;
                session->rtxFlags = graph->rtxFlags;
                HANDLE surfaceHandle = nullptr;
                if (graph->compositionProxy) {
                  surfaceHandle = graph->compositionProxy->realSurface;
                  session->realReady = graph->compositionProxy->realReady;
                  session->realExtentSection = graph->compositionProxy->realExtentSection;
                  session->realShell = graph->compositionProxy->realShell;
                  graph->compositionProxy->suppressWithdraw = true;
                }
                // Release LAV Splitter, LAV Video, LAV Audio, MPCVR & D3D11VA DPB.
                graph.reset();
                bool presented = !hadVideo;
                if (hadVideo && stillFrame && surfaceHandle) {
                  session->still = std::make_unique<DormantStillPresenter>();
                  presented = session->still->present(surfaceHandle, *stillFrame);
                }
                dormant = std::move(session);
                if (!presented) {
                  // Fail closed: immediately restore live graph if still presentation failed.
                  wakeDormant(false, std::nullopt);
                }
              } else {
                pausedSinceMs = now;
              }
            }
          } else {
            pausedSinceMs = 0;
          }

          if (graph) {
            state->publish(activeGeneration, snapshot, trackCache, graph->formats, graph->rtxFlags);
          } else if (dormant) {
            state->publish(activeGeneration, snapshot, trackCache, dormant->formats, dormant->rtxFlags);
          }
        } catch (const std::exception &failure) {
          dormant.reset();
          graph.reset();
          snapshot.status = Status::error;
          snapshot.error = widen(failure.what());
          snapshot.origin = failureOrigin(failure,MEDIA_ORIGIN(backendError));
          if (activeGeneration==state->generation.load() && !state->stopping) state->diagnosticSink.publish(snapshot.origin);
          state->publishNavigation(activeGeneration, {}, {});
          state->publish(activeGeneration, snapshot);
        }
      } else if (dormant && activeGeneration) {
        state->publish(activeGeneration, snapshot, trackCache, dormant->formats, dormant->rtxFlags);
      } else if (activeGeneration) {
        state->publish(activeGeneration, snapshot);
      }
      if (state->stopping)
        break;
      DWORD timeout = graph ? (snapshot.status == Status::playing ? 100 : 500) : INFINITE;
      HANDLE wake = state->wake.get();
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
    dormant.reset();
    graph.reset();
  } catch (...) {
    debugCaughtBackendException("DirectShow worker: ");
    state->workerFailure(L"The native media worker stopped unexpectedly.",MEDIA_ORIGIN(backendError));
  }
  return 0;
}

class DirectShowBackend final : public Backend {
  static constexpr DWORD shutdownBudgetMs = static_cast<DWORD>(directshow_detail::RetirementQuarantine::defaultBudgetMs);
  std::shared_ptr<Shared> state_;
  HANDLE thread_ = nullptr;
  bool shuttingDown_ = false;
  std::optional<ULONGLONG> retirementStarted_;
  directshow_detail::RetirementQuarantine quarantine_;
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
    const auto now = GetTickCount64();
    retirementStarted_ = now;
    quarantine_.beginRetirement(now, shutdownBudgetMs);
    state_->stopping = true;
    ++state_->generation;
    SetEvent(state_->wake.get());
    // Drop pending path buffers and finish their tokens even if a filter is
    // blocked. A batch already owned by the worker keeps its own BatchGuard.
    // Never wait on the graph thread here. finish() handles any contention.
    {
      std::unique_lock lock(state_->mutex, std::try_to_lock);
      if (lock) state_->cancelPendingLocked();
    }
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
  CommandAdmission pushLocked(Command command) {
    if (shuttingDown_ || state_->stopping || !thread_ || state_->cleanupComplete ||
        !quarantine_.canAdmitNewPipeline())
      return {};
    command.generation = state_->generation.load();
    command.token = state_->nextToken + 1;
    Command replaced{};
    if (!directshow_detail::enqueueCommand(state_->commands, std::move(command), &state_->geometry, &replaced))
      return {Admission::busy, state_->generation.load()};
    if (replaced.token) state_->history.finish(replaced, Outcome::superseded);
    SetEvent(state_->wake.get());
    return {Admission::queued, state_->generation.load(), ++state_->nextToken};
  }
  CommandAdmission push(Command command) {
    std::lock_guard lock(state_->mutex);
    return pushLocked(std::move(command));
  }

public:
  explicit DirectShowBackend(const std::filesystem::path &runtime)
      : state_(std::make_shared<Shared>(runtime)) {
    quarantine_.setOverdueCallback([weak = std::weak_ptr<Shared>(state_)](
                                       const directshow_detail::OverdueRetirementNotice&) {
      if (auto shared = weak.lock()) {
        auto origin = MEDIA_ORIGIN(retirement);
        shared->diagnosticSink.publish(origin);
        shared->notifyStateChanged();
      }
    });
  }
  ~DirectShowBackend() override {
    shutdown();
    if (thread_) {
      // Final destruction also owns the host lifetime. A timed-out graph
      // cannot safely be detached from its in-process COM apartment.
      shuttingDown_ = true;
      directshow_detail::joinWorker(thread_, [this] { return waitForWorker(INFINITE); });
      CloseHandle(thread_);
      quarantine_.poll(GetTickCount64(), true);
      quarantine_.resetAfterJoin();
    }
  }
  void setDiagnosticSink(diagnostic::Sink sink) override {
    Backend::setDiagnosticSink(sink);
    state_->diagnosticSink=std::move(sink);
  }
  void setStateChangedCallback(StateChangedCallback callback) override {
    Backend::setStateChangedCallback(callback);
    std::lock_guard lock(state_->mutex);
    state_->stateChanged = std::move(callback);
  }
  std::optional<directshow_detail::OverdueRetirementNotice> overdueNotice() const {
    return quarantine_.activeNotice();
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
    openingOrigin_ = {};
    if (retirementStarted_ || !quarantine_.canAdmitNewPipeline()) {
      if (requestCooperativeRetirement() != BackendRetirement::useShutdown) {
        error = L"The previous graph has not finished cleanup; this backend cannot be reused.";
        return false;
      }
      shutdown();
      if (!quarantine_.canAdmitNewPipeline()) {
        error = L"The previous graph has not finished cleanup; this backend cannot be reused.";
        return false;
      }
    }
    if (shuttingDown_ || !IsWindow(video)) {
      error = L"A valid video host is required.";
      return false;
    }
    if (!backend_runtime::localPath(state_->runtime)) {
      error = L"The native playback runtime requires an absolute local directory.";
      openingOrigin_ = MEDIA_ORIGIN(initialization);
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
      state_->cancelPendingLocked();
      state_->lastApplied.reset();
      state_->audio.reset();
      state_->formats = {};
      state_->rtxFlags = 0;
      state_->subtitles.reset();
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
      state_->commands.back().token = ++state_->nextToken;
    }
    SetEvent(state_->wake.get());
    return true;
  }
  Snapshot poll() override {
    std::lock_guard lock(state_->mutex);
    auto snapshot = state_->snapshot;
    if (snapshot.status != Status::error && !state_->stopping) {
      if (state_->missedWarnings) {
        snapshot.error = std::to_wstring(state_->missedWarnings) + L" earlier playback warnings expired.";
        snapshot.origin = MEDIA_ORIGIN(transportRejected).warning(diagnostic::Cause::transportRejected);
        state_->missedWarnings = 0;
      } else if (!state_->warnings.empty()) {
        snapshot.error = std::move(state_->warnings.front().message);
        snapshot.origin = state_->warnings.front().origin;
        state_->warnings.pop_front();
      }
    }
    return snapshot;
  }
  std::optional<directshow_detail::Result> commandAfter(std::uint64_t after, std::uint64_t& missed) const {
    std::lock_guard lock(state_->mutex);
    return state_->history.next(after, missed);
  }
  CommandAdmission submitTransport(bool paused) override {
    return push({paused ? Kind::pause : Kind::play, {}});
  }
  bool submitPaused(bool paused) override { return submitTransport(paused); }
  void play() override { submitPaused(false); }
  void pause() override { submitPaused(true); }
  CommandAdmission submitStop() override { return push({Kind::stop, {}}); }
  void stop() override { submitStop(); }
  CommandAdmission submitSeek(double seconds) override {
    if (!std::isfinite(seconds) || seconds >= double(INT64_MAX) / 1e7) return {};
    return push({Kind::seek, {}, std::max(0.0, seconds)});
  }
  void seek(double seconds) override { submitSeek(seconds); }
  CommandAdmission submitScrub(double seconds, bool final) override {
    if (final) return submitSeek(seconds);
    if (!std::isfinite(seconds) || seconds >= double(INT64_MAX) / 1e7) return {};
    return push({Kind::preview, {}, std::max(0.0, seconds)});
  }
  bool scrub(double seconds, bool final) override { return submitScrub(seconds, final); }
  CommandAdmission submitVolume(int value) override {
    value = audio_reference::percent(value);
    std::lock_guard lock(state_->mutex);
    if (!thread_) {
      state_->desiredVolume = state_->snapshot.volume = value;
      return {Admission::applied};
    }
    const auto result = pushLocked({Kind::volume, {}, static_cast<double>(value)});
    if (result && state_->snapshot.status == Status::opening) state_->desiredVolume = value;
    return result;
  }
  void volume(int value) override { submitVolume(value); }
  CommandAdmission submitMute(bool value) override {
    std::lock_guard lock(state_->mutex);
    if (!thread_) {
      state_->desiredMute = state_->snapshot.muted = value;
      return {Admission::applied};
    }
    const auto result = pushLocked({Kind::mute, {}, value ? 1.0 : 0.0});
    if (result && state_->snapshot.status == Status::opening) state_->desiredMute = value;
    return result;
  }
  void mute(bool value) override { submitMute(value); }
  CommandAdmission submitRate(double value) override {
    if (!validPlaybackRate(value)) return {};
    std::lock_guard lock(state_->mutex);
    if (!thread_) {
      state_->desiredRate = state_->snapshot.rate = value;
      return {Admission::applied};
    }
    const auto result = pushLocked({Kind::rate, {}, value});
    if (result && state_->snapshot.status == Status::opening) state_->desiredRate = value;
    return result;
  }
  void rate(double value) override { submitRate(value); }
  std::uint32_t rtxStatus() const override {
    std::lock_guard lock(state_->mutex);
    if (state_->stopping || (state_->snapshot.status != Status::playing &&
                            state_->snapshot.status != Status::paused)) return 0;
    return state_->rtxFlags;
  }
  CommandAdmission submitRtx(bool enable) override {
    std::lock_guard lock(state_->mutex);
    if (!(state_->rtxFlags & rtx::available) || (state_->snapshot.status != Status::playing &&
                                                state_->snapshot.status != Status::paused))
      return {Admission::unsupported};
    return pushLocked({Kind::rtx, {}, enable ? 1.0 : 0.0});
  }
  directshow_detail::ActiveFormats activeFormats() const {
    std::lock_guard lock(state_->mutex);
    if (state_->stopping || (state_->snapshot.status != Status::playing &&
                            state_->snapshot.status != Status::paused)) return {};
    return state_->formats;
  }
  std::vector<Track> audioTracks() override {
    TrackList tracks;
    { std::lock_guard lock(state_->mutex); tracks = state_->audio; }
    return tracks ? *tracks : std::vector<Track>{};
  }
  std::vector<Track> subtitleTracks() override {
    TrackList tracks;
    { std::lock_guard lock(state_->mutex); tracks = state_->subtitles; }
    return tracks ? *tracks : std::vector<Track>{};
  }
  CommandAdmission submitAudioTrack(int id) override { return push({Kind::audio, {}, static_cast<double>(id)}); }
  CommandAdmission submitSubtitleTrack(int id) override { return push({Kind::subtitle, {}, static_cast<double>(id)}); }
  void audioTrack(int id) override { submitAudioTrack(id); }
  void subtitleTrack(int id) override { submitSubtitleTrack(id); }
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
  CommandAdmission submitChapter(int direction) override {
    return push({Kind::chapter, {}, static_cast<double>(direction)});
  }
  void chapter(int direction) override { submitChapter(direction); }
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
    if (kind == NavigationKind::discMenu &&
        !navigation::discActionAllowed(id, title, state_->navigation.interactiveMenu, false)) return false;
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
  bool testControlBatch() {
    if (!ensureThread()) return false;
    std::lock_guard lock(state_->mutex);
    ++state_->generation;
    state_->cancelPendingLocked();
    return pushLocked({Kind::testSilentGraph, {}}) && pushLocked({Kind::snapshot, {}}) &&
           pushLocked({Kind::volume, {}, 15}) && pushLocked({Kind::resize, {}, 0, 32, 32});
  }
#endif
  std::wstring lastCompletedOperation() const override {
    std::unique_lock lock(state_->mutex, std::try_to_lock);
    if (!lock || !state_->lastApplied) return {};
    return directshow_detail::operationName(*state_->lastApplied);
  }
  BackendRetirement requestCooperativeRetirement() noexcept override {
    if (shuttingDown_)
      return BackendRetirement::pending;
    if (!thread_ || WaitForSingleObject(thread_, 0) == WAIT_OBJECT_0) {
      quarantine_.poll(GetTickCount64(), true);
      return BackendRetirement::useShutdown;
    }
    requestStop();
    const auto phase = quarantine_.poll(GetTickCount64(), false);
    return phase == directshow_detail::RetirementPhase::overdue
        ? BackendRetirement::overdue : BackendRetirement::pending;
  }
  void shutdown() override {
    if (!thread_) {
      quarantine_.poll(GetTickCount64(), true);
      quarantine_.resetAfterJoin();
      retirementStarted_.reset();
      return;
    }
    if (shuttingDown_) return;
    shuttingDown_ = true;
    struct Reset { bool& value; ~Reset() { value=false; } } reset{shuttingDown_};
    requestStop();
    const auto elapsed = GetTickCount64() - *retirementStarted_;
    const DWORD remaining = elapsed < shutdownBudgetMs ? shutdownBudgetMs - static_cast<DWORD>(elapsed) : 0;
    if (!waitForWorker(remaining)) {
      quarantine_.poll(GetTickCount64(), false);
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
    quarantine_.poll(GetTickCount64(), true);
    quarantine_.resetAfterJoin();
    state_->notifyStateChanged();
  }
};
} // namespace
std::unique_ptr<Backend> makeDirectShow(const std::filesystem::path &runtime) {
  return std::make_unique<DirectShowBackend>(runtime);
}
std::optional<directshow_detail::Result> directShowCommandAfter(
    const Backend& backend, std::uint64_t after, std::uint64_t& missed) {
  if (const auto* player = dynamic_cast<const DirectShowBackend*>(&backend))
    return player->commandAfter(after, missed);
  missed = 0;
  return {};
}
std::wstring directShowSubtitleAt(const Backend& backend, double seconds) {
  if (const auto* player = dynamic_cast<const DirectShowBackend*>(&backend))
    if (const auto timeline = player->subtitles()) return timeline->at(seconds);
  return {};
}
directshow_detail::ActiveFormats directShowActiveFormats(const Backend& backend) {
  if (const auto* player = dynamic_cast<const DirectShowBackend*>(&backend))
    return player->activeFormats();
  return {};
}
std::optional<std::wstring> directShowSubtitleUpdate(const Backend& backend, double seconds, std::uint64_t& serial) {
  if (const auto* player = dynamic_cast<const DirectShowBackend*>(&backend))
    if (const auto timeline = player->subtitles()) return timeline->update(seconds, serial);
  if (!serial) return std::nullopt;
  serial = 0;
  return std::wstring{};
}
std::shared_ptr<const bitmap_subtitles::Picture> directShowBitmapAt(
    const Backend& backend, double seconds, std::uint64_t current) {
  if (const auto* player = dynamic_cast<const DirectShowBackend*>(&backend))
    if (const auto timeline = player->subtitles()) return timeline->bitmapAt(seconds, current);
  return {};
}
std::optional<directshow_detail::OverdueRetirementNotice> directShowOverdueNotice(
    const Backend& backend) {
  if (const auto* player = dynamic_cast<const DirectShowBackend*>(&backend))
    return player->overdueNotice();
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
bool directShowTestControlBatch(Backend& backend) {
  if (auto direct = dynamic_cast<DirectShowBackend*>(&backend)) return direct->testControlBatch();
  return false;
}
#endif
} // namespace media

// Isolated development probe; not included in the media player's build.
// Uses process-lifetime dynamic dependency only; never registers an MSIX.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <appmodel.h>
#include <psapi.h>
#ifdef GetCurrentTime
#undef GetCurrentTime // Win32 compatibility macro collides with a WinRT method.
#endif
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Globalization.h>
#ifdef MEDIA_PROBE_WINUI
#include <winrt/Microsoft.UI.Xaml.h>
#ifdef MEDIA_PROBE_APP
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#endif
#endif
#include <cstdio>

static void memory(char const* stage) {
    PROCESS_MEMORY_COUNTERS_EX m{}; m.cb=sizeof(m);
    GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m),sizeof(m));
    std::printf("{\"stage\":\"%s\",\"workingBytes\":%llu,\"privateBytes\":%llu}\n",stage,
      static_cast<unsigned long long>(m.WorkingSetSize),static_cast<unsigned long long>(m.PrivateUsage));
    std::fflush(stdout);
}
#ifdef MEDIA_PROBE_APP
struct ProbeApplication: winrt::Microsoft::UI::Xaml::ApplicationT<ProbeApplication> {
    void OnLaunched(winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs const&) {
        memory("winui-application-launched");
        winrt::Microsoft::UI::Xaml::Window window;
        winrt::Microsoft::UI::Xaml::Controls::TextBlock text;
        text.Text(L"Isolated native WinUI feasibility probe");
        window.Content(text);
        memory("winui-hidden-window-textblock");
        // Do not Activate: root agent owns all visible application inspection.
        window.DispatcherQueue().TryEnqueue([window]{
            window.Close();
            winrt::Microsoft::UI::Xaml::Application::Current().Exit();
        });
    }
};
#endif
int main() {
    memory("entry");
    PACKAGEDEPENDENCY_CONTEXT dependencyContext{};
    PWSTR dependencyId{}, packageFullName{};
    bool apartment{};
    int result=1;
#ifdef MEDIA_PROBE_WINUI
    auto kernelbase=GetModuleHandleW(L"kernelbase.dll");
    auto createDependency=reinterpret_cast<decltype(&TryCreatePackageDependency)>(GetProcAddress(kernelbase,"TryCreatePackageDependency"));
    auto addDependency=reinterpret_cast<decltype(&AddPackageDependency)>(GetProcAddress(kernelbase,"AddPackageDependency"));
    auto removeDependency=reinterpret_cast<decltype(&RemovePackageDependency)>(GetProcAddress(kernelbase,"RemovePackageDependency"));
    auto deleteDependency=reinterpret_cast<decltype(&DeletePackageDependency)>(GetProcAddress(kernelbase,"DeletePackageDependency"));
#endif
    try {
#ifdef MEDIA_PROBE_WINUI
        if(!createDependency||!addDependency||!removeDependency||!deleteDependency) winrt::throw_hresult(E_NOTIMPL);
        PACKAGE_VERSION minimum{};
        auto hr=createDependency(nullptr,L"Microsoft.WindowsAppRuntime.1.8_8wekyb3d8bbwe",minimum,
          PackageDependencyProcessorArchitectures_X64,PackageDependencyLifetimeKind_Process,nullptr,
          CreatePackageDependencyOptions_None,&dependencyId);
        std::printf("TryCreatePackageDependency=%08x\n",unsigned(hr));std::fflush(stdout);winrt::check_hresult(hr);
        hr=addDependency(dependencyId,0,AddPackageDependencyOptions_None,&dependencyContext,&packageFullName);
        std::printf("AddPackageDependency=%08x\n",unsigned(hr));std::fflush(stdout);winrt::check_hresult(hr);
#endif
        winrt::init_apartment(winrt::apartment_type::single_threaded); apartment=true;
        {
            winrt::Windows::Globalization::Calendar calendar;
            std::printf("calendarYear=%d\n",calendar.Year());std::fflush(stdout);
#ifdef MEDIA_PROBE_WINUI
            auto factory=winrt::get_activation_factory<winrt::Microsoft::UI::Xaml::Application,
                winrt::Microsoft::UI::Xaml::IApplicationStatics>();
            memory("winui-application-factory");
#ifdef MEDIA_PROBE_APP
            winrt::Microsoft::UI::Xaml::Application::Start([](auto const&){winrt::make<ProbeApplication>();});
            memory("winui-application-start-returned");
#else
            std::puts("WinUI Application activation factory acquired; no Window or visual tree created.");
#endif
#else
            memory("cppwinrt-calendar");
#endif
        }
        winrt::clear_factory_cache();
        memory("objects-released");
        result=0;
    } catch(winrt::hresult_error const& error) {
        std::printf("HRESULT=%08x\n",unsigned(error.code())); std::fflush(stdout);
    }
    // Release all projected objects/factory caches before apartment teardown.
    winrt::clear_factory_cache();
    if(apartment) winrt::uninit_apartment();
#ifdef MEDIA_PROBE_WINUI
    if(dependencyContext) removeDependency(dependencyContext);
    if(dependencyId) {deleteDependency(dependencyId);HeapFree(GetProcessHeap(),0,dependencyId);}
#endif
    if(packageFullName) HeapFree(GetProcessHeap(),0,packageFullName);
    memory("exit");
    return result;
}

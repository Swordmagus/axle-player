// Unpackaged WinUI application entry, command-line configuration and runtime bootstrap.
#include "../src/media_address.h"
#include "../src/player_arguments.h"

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc{};
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;
    const std::unique_ptr<void,decltype(&LocalFree)> arguments(argv,LocalFree);
    using media::player_arguments::Kind;
    using media::player_arguments::kind;
    for (int i = 1; i < argc; ++i) {
        std::wstring value = argv[i];
        const std::wstring_view next=i+1<argc ? argv[i+1] : L"";
        const auto type = kind(value);
        const bool needsValue = type != Kind::unknown && type != Kind::flag;
        if (needsValue && (next.empty() || kind(next) != Kind::unknown)) {
            startupLog(L"Missing value for "+value);
            return 2;
        }
        if (value == L"--isolated-vlc")
            options.isolatedVlc=true;
        else if (value == L"--visible-ui-smoke")
            visibleUiSmoke=true;
        else if (value == L"--self-test-smoke")
            options.smoke = true;
        else if (value == L"--ui-playback-smoke")
            options.playbackSmoke = true;
        else if (value == L"--ui-chrome-smoke") {
            options.chromeSmoke = true;
            options.playbackSmoke = true;
        }
        else if (value == L"--ui-equalizer-smoke") {
            options.equalizerSmoke = true;
            options.playbackSmoke = true;
        }
        else if (value == L"--ui-queue-smoke") {
            options.queueSmoke = true;
            options.playbackSmoke = true;
        }
        else if (value == L"--ui-frame-clock-smoke" || value == L"--ui-frame-clock-vfr-smoke") {
            options.variableFrameClockFixture = value == L"--ui-frame-clock-vfr-smoke";
            options.frameClockSmoke = true;
            options.playbackSmoke = true;
        }
        else if (value == L"--ui-resource-replay") {
            options.resourceReplay = true;
            options.resourceReplayRequested = true;
            options.playbackSmoke = true;
        } else if (value == L"--resource-entry" && i + 1 < argc) {
            namespace rr=media::resource_replay;
            const std::wstring text=argv[++i];const auto split=text.find(L'|'),second=split==text.npos?text.npos:text.find(L'|',split+1);
            if(split==text.npos||second==text.npos||options.resourceConfig.entries.size()>=16)options.resourceArgumentsInvalid=true;
            else {
                const auto backend=text.substr(0,split),kind=text.substr(split+1,second-split-1),path=text.substr(second+1);
                if((backend!=L"vlc"&&backend!=L"mpc")||(kind!=L"video"&&kind!=L"audio")||path.empty())options.resourceArgumentsInvalid=true;
                else options.resourceConfig.entries.push_back({backend==L"mpc"?rr::Backend::mpc:rr::Backend::vlc,kind==L"audio"?rr::Kind::audio:rr::Kind::video,path});
            }
        } else if (value == L"--resource-phase-file" && i + 1 < argc)
            options.resourcePhaseFile=argv[++i];
        else if (value == L"--resource-eof") options.resourceConfig.eofReplay=true;
        else if (value == L"--resource-rapid") options.resourceConfig.rapidReplace=true;
        else if (value == L"--resource-switch") options.resourceConfig.backendSwitch=true;
        else if (value == L"--resource-failed-open") options.resourceConfig.failedOpen=true;
        else if (value == L"--resource-cycles" || value == L"--resource-start-delay-ms" || value == L"--resource-settle-ms" ||
                 value == L"--resource-final-settle-ms" || value == L"--resource-phase-timeout-ms" || value == L"--resource-whole-timeout-ms") {
            std::uint64_t number{};
            if(i+1>=argc||!media::resource_replay::parseUnsigned(argv[++i],3600000,number))options.resourceArgumentsInvalid=true;
            else if(value==L"--resource-cycles")options.resourceConfig.cycles=static_cast<unsigned>(number);
            else if(value==L"--resource-start-delay-ms")options.resourceConfig.attachDelayMs=number;
            else if(value==L"--resource-settle-ms")options.resourceConfig.shortSettleMs=number;
            else if(value==L"--resource-final-settle-ms")options.resourceConfig.finalSettleMs=number;
            else if(value==L"--resource-phase-timeout-ms")options.resourceConfig.phaseTimeoutMs=number;
            else options.resourceConfig.wholeTimeoutMs=number;
        }
        else if (value == L"--experimental-fullscreen-overlay")
            options.experimentalFullscreenOverlay = true;
        else if (value == L"--experimental-fullscreen-alpha-overlay") {
            options.experimentalFullscreenOverlay = true;
            options.experimentalFullscreenAlpha = true;
        }
        else if (value == L"--ui-feature-smoke") {
            options.playbackSmoke = true;
            options.featureSmoke = true;
        } else if (value == L"--smoke-report" && i + 1 < argc)
            options.smokeReport = argv[++i];
        else if (value == L"--profile" && i + 1 < argc) {
            auto profile = std::wstring(argv[++i]);
            if (!profile.empty() && profile.find_first_of(L"/\\:") == profile.npos && profile != L"." &&
                profile != L"..")
                options.profile = profile;
        } else if (value == L"--open" && i + 1 < argc)
            options.initial = argv[++i];
        else if (value == L"--backend" && i + 1 < argc) {
            auto b = std::wstring(argv[++i]);
            if (b == L"vlc" || b == L"mpc")
                options.backend = b;
        } else if (value == L"--framing-diagnostics" && i + 1 < argc)
            options.framingDiagnostics = argv[++i];
        else if (value == L"--diagnostics" && i + 1 < argc)
            options.diagnostics = argv[++i];
        else if (options.initial.empty() && !value.empty()) {
            if (media::isNetworkMediaUrl(value)) {
                options.initial = std::move(value);
                continue;
            }
            std::error_code error;
            if (fs::is_regular_file(value, error) || fs::is_directory(value, error)) {
                const auto path=fs::absolute(value,error);
                if (error) return 2;
                options.initial=path.wstring();
            }
        }
    }
    if(options.resourceReplay) {
        bool valid=!options.resourceArgumentsInvalid&&!options.smoke&&!options.featureSmoke&&options.initial.empty()&&
            media::resource_replay::valid(options.resourceConfig)&&!options.smokeReport.empty();
        std::error_code reportError;
        valid=valid&&!fs::exists(options.smokeReport,reportError) && !reportError;
        auto journal=options.smokeReport;journal+=L".events.ndjson";
        valid=valid&&!fs::exists(journal,reportError) && !reportError;
        for(auto const&entry:options.resourceConfig.entries){
            const fs::path file(entry.path);std::error_code error;const auto ext=media::lower(file.extension().wstring());
            valid=valid&&file.is_absolute()&&!entry.path.starts_with(L"\\\\")&&entry.path.find(L"://")==entry.path.npos&&
                ext!=L".m3u"&&ext!=L".m3u8"&&fs::is_regular_file(file,error);
        }
        if (valid && options.smokeReport.has_parent_path()) {
            fs::create_directories(options.smokeReport.parent_path(),reportError);
            valid=!reportError;
        }
        if(!valid){startupLog(L"RESOURCE-REPLAY-INVALID-ARGUMENTS");return 2;}
    }
    if (options.smoke || options.playbackSmoke)
        options.profile = (options.resourceReplay?L"userdata-winui-resource-":L"userdata-winui-smoke-") + std::to_wstring(GetCurrentProcessId());
    PACKAGEDEPENDENCY_CONTEXT context{};
    PWSTR dependency{}, fullName{};
    bool apartment{};
    int result = 1;
    auto module = GetModuleHandleW(L"kernelbase.dll");
    if (!module) { startupLog(L"Windows package dependency loader unavailable"); return 1; }
    auto create = reinterpret_cast<decltype(&TryCreatePackageDependency)>(
        GetProcAddress(module, "TryCreatePackageDependency"));
    auto add =
        reinterpret_cast<decltype(&AddPackageDependency)>(GetProcAddress(module, "AddPackageDependency"));
    auto remove = reinterpret_cast<decltype(&RemovePackageDependency)>(
        GetProcAddress(module, "RemovePackageDependency"));
    auto erase = reinterpret_cast<decltype(&DeletePackageDependency)>(
        GetProcAddress(module, "DeletePackageDependency"));
    try {
        if (!create || !add || !remove || !erase)
            winrt::throw_hresult(E_NOTIMPL);
        PACKAGE_VERSION minimum{};
        winrt::check_hresult(create(nullptr, L"Microsoft.WindowsAppRuntime.1.8_8wekyb3d8bbwe", minimum,
                                    PackageDependencyProcessorArchitectures_X64,
                                    PackageDependencyLifetimeKind_Process, nullptr,
                                    CreatePackageDependencyOptions_None, &dependency));
        winrt::check_hresult(add(dependency, 0, AddPackageDependencyOptions_None, &context, &fullName));
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        apartment = true;
        xaml::Application::Start([](auto const &) { winrt::make<App>(); });
        if (options.smoke)
            startupLog(L"diag Application-Start-returned");
        winrt::clear_factory_cache();
        if (options.smoke)
            startupLog(L"diag first-factory-clear-complete");
        result = startupFailed ? 1 : 0;
    } catch (winrt::hresult_error const &e) {
        startupLog(L"STARTUP-ERROR stage=" + startupStage + L" message=" + std::wstring(e.message()));
        auto message = L"The native UI could not start.\n\n" + std::wstring(e.message());
        if (!options.smoke && !options.resourceReplayRequested)
            MessageBoxW(nullptr, message.c_str(), L"Media Player", MB_ICONERROR);
    } catch (...) {
        startupLog(L"STARTUP-ERROR stage=" + startupStage);
        if (!options.smoke && !options.resourceReplayRequested)
            MessageBoxW(nullptr, L"The native UI could not start.", L"Media Player", MB_ICONERROR);
    }
    winrt::clear_factory_cache();
    if (options.smoke)
        startupLog(L"diag final-factory-clear-complete");
    if (apartment)
        winrt::uninit_apartment();
    if (options.smoke)
        startupLog(L"diag apartment-uninit-complete");
    if (context && remove)
        remove(context);
    if (options.smoke)
        startupLog(L"diag package-remove-complete");
    if (dependency) {
        if (erase)
            erase(dependency);
        HeapFree(GetProcessHeap(), 0, dependency);
    }
    if (fullName)
        HeapFree(GetProcessHeap(), 0, fullName);
    return result;
}

// Run the private production status channel against a hidden, process-owned MPC endpoint.
#define MEDIA_MPC_LAYOUT_TEST
#include "mpc_backend.cpp"
#include <iostream>

namespace media { namespace {
struct MpcLayoutAudit {
    static bool trackReplyValidation() {
        using namespace mpc_tracks;
        // The renderer serializes the used prefix of Reply. The first byte
        // need not have the alignment of a complete structure.
        std::array<std::byte,bytesFor(1)+1> packet{};
        const ReplyHeader header{31,1};
        const auto bytes=packet.data()+1;
        std::memcpy(bytes,&header,sizeof(header));
        ReplyHeader decoded{};
        const bool valid=readReplyHeader(reply,bytes,bytesFor(1),31,decoded) &&
            decoded.serial==31 && decoded.count==1;
        return valid && !readReplyHeader(reply,bytes,bytesFor(1)-1,31,decoded) &&
            !readReplyHeader(reply,bytes,bytesFor(1),30,decoded) &&
            !readReplyHeader(unavailableReply,bytes,bytesFor(1),31,decoded) &&
            !readReplyHeader(reply,bytes,bytesFor(0)-1,31,decoded);
    }
    static bool onDiskAudioChoices() {
        namespace fs=std::filesystem;
        std::error_code ec;
        const auto temporary=fs::temp_directory_path(ec);
        if (ec) return false;
        const auto root=temporary/(L"MpcAudioProfileTest-"+std::to_wstring(GetCurrentProcessId())+
            L"-"+std::to_wstring(GetTickCount64()));
        if (!fs::create_directory(root,ec)) return false;
        const auto ini=root/L"mpc-hc64.ini";
        struct Cleanup {
            fs::path file,dir;
            ~Cleanup(){std::error_code ignored;fs::remove(file,ignored);fs::remove(dir,ignored);}
        } cleanup{ini,root};
        MpcBackend model(root,root);
        std::wstring error;
        bool defaultAudio=false;
        auto readIni=[&] {
            std::ifstream file(ini,std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(file),{});
        };
        if (!model.portableSettings(error,defaultAudio) || !defaultAudio) return false;
        const auto fresh=readIni();
        if (fresh.find("UpdaterAutoCheck=0")==std::string::npos) return false;
        if (!model.portableSettings(error,defaultAudio) || !defaultAudio) return false;
        if (readIni()!=fresh) return false;
        // An existing first-boot profile can already have the real hardware
        // setting and an unknown updater choice. Migrate only that decision.
        for (const char* setting : {"", "UpdaterAutoCheck=-1\r\n"}) {
            const std::string interrupted=std::string("[Settings]\r\n")+setting+
                "[Internal Filters\\LAVVideo\\HWAccel]\r\nHWAccel=5\r\n";
            { std::ofstream file(ini,std::ios::binary|std::ios::trunc); file<<interrupted; }
            if (!model.portableSettings(error,defaultAudio) || !defaultAudio) return false;
            const auto repaired=readIni();
            if (repaired!=interrupted+"\r\n[Settings]\r\nUpdaterAutoCheck=0\r\n") return false;
            if (!model.portableSettings(error,defaultAudio) || readIni()!=repaired) return false;
        }
        // Existing UTF-16 portable profiles may already have HWAccel before
        // the user's named endpoint. Reading them must preserve all bytes.
        const std::wstring existing=L"[Internal Filters\\LAVVideo\\HWAccel]\r\nHWAccel=2\r\n"
            L"[Settings]\r\nUpdaterAutoCheck=1\r\nAudioRendererType=@device:cm:Speakers-\u03b1\r\n";
        std::string encoded("\xff\xfe",2);
        for (const auto c:existing) {
            encoded.push_back(static_cast<char>(c&0xff));
            encoded.push_back(static_cast<char>(c>>8));
        }
        {
            std::ofstream out(ini,std::ios::binary|std::ios::trunc);
            out.write(encoded.data(),static_cast<std::streamsize>(encoded.size()));
            out.close();
            if (!out) return false;
        }
        if (!model.portableSettings(error,defaultAudio) || defaultAudio) return false;
        std::ifstream in(ini,std::ios::binary);
        return in && std::string(std::istreambuf_iterator<char>(in),{})==encoded;
    }
    static bool audioProfileChoices() {
        // The shipped profile and earlier portable folders leave the renderer
        // empty, frequently after an already configured LAV hardware section.
        const std::wstring archived=L"[Internal Filters\\LAVVideo\\HWAccel]\r\nHWAccel=5\r\n[Settings]\r\nAudioRendererType=\r\n";
        const auto defaults=profileChoices(archived);
        const auto named=profileChoices(archived+L"AudioRendererType=@device:cm:Speakers\r\n");
        const auto repeated=profileChoices(archived+L"AudioRendererType=Internal Audio Renderer\n[SETTINGS]\nAUDIOrendererTYPE=\n");
        const auto decoy=profileChoices(archived+L"[Other]\nAudioRendererType=MPC Audio Renderer\n");
        const auto explicitDefault=profileChoices(L"[Settings]\nAudioRendererType=Default DirectSound Device\n");
        const auto noAudioField=profileChoices(L"[Settings]\nShowOSD=0\n");
        return defaults.hardwareSet && defaults.useDefaultAudio && named.hardwareSet && !named.useDefaultAudio &&
            repeated.useDefaultAudio && decoy.useDefaultAudio && !explicitDefault.useDefaultAudio &&
            noAudioField.useDefaultAudio && !noAudioField.hardwareSet;
    }
    static bool prepareAfterTransient(HWND player) {
        MpcBackend model({},{});
        model.pid_=GetCurrentProcessId();
        model.player_=player;
        model.cloakOwner_=CreateWindowExW(0,L"STATIC",nullptr,WS_POPUP,0,0,1,1,nullptr,nullptr,
                                          GetModuleHandleW(nullptr),nullptr);
        const auto menu=CreateMenu();
        if (!menu) return false;
        const bool attached=model.cloakOwner_ && SetMenu(player,menu);
        model.pendingOpen_=true;
        model.state_.status=Status::opening;
        model.cloakDeadline_=GetTickCount64()+2500;
        const bool pending=!model.retryFrameSetup(L"Test startup failure",ERROR_RETRY) &&
            model.pendingOpen_ && model.state_.status==Status::opening;
        const bool recovered=attached && pending && model.preparePictureFrame() &&
            !GetMenu(player) && GetWindow(player,GW_OWNER)==model.cloakOwner_ && model.pendingOpen_;
        // Restore the test window before destroying its temporary owner.
        writeWindowStyle(player,GWLP_HWNDPARENT,0);
        if (GetMenu(player)==menu) SetMenu(player,nullptr);
        DestroyMenu(menu);
        model.cloakDeadline_=0;
        model.retryFrameSetup(L"Test startup failure",ERROR_RETRY);
        return recovered && !model.pendingOpen_ && model.state_.status==Status::error &&
            model.state_.error.find(L"Test startup failure")!=std::wstring::npos;
    }
    static bool retryFlags(HWND player) {
        // Deliberately unavailable process ownership prevents the first placement.
        MpcStatusChannel channel(player,player,0);
        const RECT bounds{12,15,812,615};
        const auto flags=UINT(SWP_FRAMECHANGED|SWP_NOOWNERZORDER);
        const auto wait=[&](std::uint64_t revision) {
            const auto until=GetTickCount64()+2000;
            do {
                MSG msg{};
                while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
                if (channel.completedLayout().revision==revision) return true;
                Sleep(1);
            } while (GetTickCount64()<until);
            return false;
        };
        if (!wait(channel.position(bounds,flags)) || !channel.completedLayout().error) return false;
        {
            std::lock_guard lock(channel.mutex_);
            if (channel.layoutFlags_!=flags) return false;
            channel.pid_=GetCurrentProcessId();
        }
        if (!wait(channel.position(bounds,0)) || channel.completedLayout().error) return false;
        std::lock_guard lock(channel.mutex_);
        return channel.layoutFlags_==0;
    }
    static bool layoutTimesOutWithoutOwnerPump(HWND player) {
        MpcStatusChannel channel(player,player,GetCurrentProcessId());
        RECT original{};
        if (!GetWindowRect(player,&original)) return false;
        RECT requested=original;
        OffsetRect(&requested,37,21);
        const auto revision=channel.position(requested,0);
        const auto until=GetTickCount64()+2000;
        // Unlike the ordering test, withhold the receiving window's pump.
        // A queued size must never become an acknowledged layout on timeout.
        auto outcome=channel.completedLayout();
        while (outcome.revision!=revision && GetTickCount64()<until) {
            Sleep(1);
            outcome=channel.completedLayout();
        }
        RECT stillOriginal{};
        const bool bounded=outcome.revision==revision && outcome.error==ERROR_TIMEOUT &&
            GetWindowRect(player,&stillOriginal) && EqualRect(&stillOriginal,&original);
        MSG message{};
        while (PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&message);
        return bounded;
    }
    static bool destructorRetiresUnconfirmedOwner() {
        auto model=std::make_unique<MpcBackend>(std::filesystem::path{},std::filesystem::path{});
        model->cleanup_.running=true;
        model->cloakOwner_=CreateWindowExW(0,L"STATIC",nullptr,WS_POPUP,0,0,1,1,nullptr,nullptr,
                                          GetModuleHandleW(nullptr),nullptr);
        const HWND owner=model->cloakOwner_;
        if (!owner || !SetPropW(owner,model->dialogContext,model.get())) return false;
        // Hold a real, exact owned child at CREATE_SUSPENDED. It never displays
        // a window or runs code. The retained test handle verifies exit.
        std::array<wchar_t,32768> executable{};
        const auto length=GetModuleFileNameW(nullptr,executable.data(),DWORD(executable.size()));
        if (!length || length>=executable.size()) return false;
        auto command=quote(executable.data())+L" --profile-only";
        STARTUPINFOW startup{};
        startup.cb=sizeof(startup);
        PROCESS_INFORMATION child{};
        if (!CreateProcessW(executable.data(),command.data(),nullptr,nullptr,FALSE,
                CREATE_SUSPENDED|CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)) return false;
        CloseHandle(child.hThread);
        const std::unique_ptr<void,decltype(&CloseHandle)> observed(child.hProcess,&CloseHandle);
        if (!DuplicateHandle(GetCurrentProcess(),child.hProcess,GetCurrentProcess(),&model->process_,
                             0,FALSE,DUPLICATE_SAME_ACCESS)) {
            TerminateProcess(child.hProcess,ERROR_PROCESS_ABORTED);
            return false;
        }
        model.reset();
        if (WaitForSingleObject(observed.get(),1000)!=WAIT_OBJECT_0) {
            TerminateProcess(observed.get(),ERROR_PROCESS_ABORTED);
            return false;
        }
        DWORD code=0;
        return !IsWindow(owner) && GetExitCodeProcess(observed.get(),&code) && code==ERROR_PROCESS_ABORTED;
    }
    static bool source(HWND player,HWND renderer) {
        MpcBackend model({},{});
        model.pid_=GetCurrentProcessId(); model.player_=player; model.video_=player;
        const RECT square{0,0,800,600};
        SetWindowPos(player,nullptr,12,15,square.right,square.bottom,SWP_NOZORDER|SWP_NOACTIVATE);
        const auto value=[](DWORD bits){return reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(bits));};
        if (!SetPropW(renderer,mpc_picture::fittedAspectProperty,value(16|(9<<16)))) return false;
        model.subtitles_={{-1,L"Off",false},{0,L"English",true}};
        RECT on{},off{};
        if (!model.sourceBounds(on)) return false;
        model.subtitles_[0].selected=true; model.subtitles_[1].selected=false;
        if (!model.sourceBounds(off) || !EqualRect(&on,&off) || on.right-on.left!=800 || on.bottom-on.top!=450) return false;
        if (!SetPropW(renderer,mpc_picture::naturalSizeProperty,value((960<<16)|540))) return false;
        RECT nativeBefore{},nativeAfter{};
        if (!model.sourceBounds(nativeBefore)) return false;
        SetWindowPos(player,nullptr,12,15,520,314,SWP_NOZORDER|SWP_NOACTIVATE);
        RemovePropW(renderer,mpc_picture::fittedAspectProperty);
        return model.sourceBounds(nativeAfter) && EqualRect(&nativeBefore,&nativeAfter) &&
            nativeAfter.right-nativeAfter.left==960 && nativeAfter.bottom-nativeAfter.top==540;
    }
    static bool startupSource(HWND player,HWND renderer) {
        MpcBackend model({},{});
        model.pid_=GetCurrentProcessId(); model.player_=player; model.video_=player;
        RemovePropW(renderer,mpc_picture::naturalSizeProperty);
        const auto preferred=mpc_composition::preferredSizeProperty;
        // Tall content checks that the source uses renderer aspect, even
        // before its shared Present and fitted-aspect notification.
        const auto size=[](LONG width,LONG height){return reinterpret_cast<HANDLE>(ULONG_PTR((width<<16)|height));};
        if (!SetPropW(renderer,preferred,size(405,720))) return false;
        model.compositionReady_=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if (!model.compositionReady_) return false;
        model.firstPresentation_=GetTickCount64();
        RECT preferredSource{};
        const bool selection=model.sourceBounds(preferredSource) &&
            preferredSource.right-preferredSource.left==405 && preferredSource.bottom-preferredSource.top==720;
        const bool held=!model.firstNativePictureAvailable({0,0,405,720});
        model.firstPresentation_=GetTickCount64()-1500;
        const bool fallback=model.firstNativePictureAvailable({0,0,405,720});
        SetPropW(renderer,preferred,size(720,405));
        RECT seen{};
        const bool retained=model.sourceBounds(seen) && EqualRect(&preferredSource,&seen);
        model.clearPresentation();
        const bool reset=model.sourceBounds(seen) && seen.right-seen.left==720 && seen.bottom-seen.top==405;
        RemovePropW(renderer,preferred);
        return selection && held && fallback && retained && reset;
    }
};
} }

namespace {
struct Fixture {
    media::MpcStatusChannel channel;
    RECT beforeSeek{12, 15, 112, 65};
    RECT desired{24, 30, 224, 130};
    bool geometryReachedSeek{};
    bool receivedSecond{};
    bool geometryReachedSecond{};
    bool lastReadServed{};
    explicit Fixture(HWND window) : channel(window,window,GetCurrentProcessId()) {}
};

LRESULT CALLBACK endpoint(HWND window, UINT msg, WPARAM w, LPARAM l) {
    if (msg != WM_COPYDATA) return DefWindowProcW(window, msg, w, l);
    auto fixture = reinterpret_cast<Fixture*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!fixture) return FALSE;
    auto& f = *fixture;
    const auto command = reinterpret_cast<COPYDATASTRUCT*>(l)->dwData;
    if (command == media::GET_NOWPLAYING) {
        f.channel.position(f.beforeSeek, 0);
        f.channel.scrub(L"12.5");
        // These three reads are now pending in the same next batch.
        f.channel.request(media::GET_POSITION);
        f.channel.request(media::GET_MUTE);
        f.channel.request(media::GET_AUDIO);
    } else if (command == media::SET_POSITION) {
        RECT actual{};
        f.geometryReachedSeek = GetWindowRect(window, &actual) && EqualRect(&actual, &f.beforeSeek);
    } else if (command == media::GET_POSITION) {
        f.channel.position(f.desired, 0);
    } else if (command == media::GET_MUTE) {
        f.receivedSecond = true;
        RECT actual{};
        f.geometryReachedSecond = GetWindowRect(window, &actual) && EqualRect(&actual, &f.desired);
    } else if (command == media::GET_AUDIO) {
        f.lastReadServed = true;
    }
    return TRUE;
}
}

int main(int argc,char** argv) {
    std::cout<<std::unitbuf;
    const bool audioChoices=media::MpcLayoutAudit::audioProfileChoices() && media::MpcLayoutAudit::onDiskAudioChoices();
    std::cout<<"preserve_explicit_audio_route_and_upgrade_portable_default="<<audioChoices<<'\n';
    const bool ipc=media::MpcLayoutAudit::trackReplyValidation();
    std::cout<<"owned_track_reply_accepts_only_its_valid_wire_prefix="<<ipc<<'\n';
    if (!audioChoices || !ipc || (argc==2 && std::string_view(argv[1])=="--profile-only")) return !(audioChoices && ipc);
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = endpoint;
    cls.lpszClassName = L"MediaPlayer.MpcLayoutTest";
    if (!RegisterClassW(&cls)) return 2;
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"", WS_POPUP, 0, 0, 10, 10,
                                  nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) return 2;
    bool passed=false;
    {
        Fixture f(window);
        SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(&f));
        f.channel.request(media::GET_NOWPLAYING);
        const auto deadline = GetTickCount64() + 3000;
        while ((!f.lastReadServed || !f.channel.completedLayout().revision) && GetTickCount64() < deadline) {
            MsgWaitForMultipleObjectsEx(0, nullptr, 30, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        }
        SetWindowLongPtrW(window,GWLP_USERDATA,0);
        std::cout << "geometry_before_seek=" << f.geometryReachedSeek << " geometry_before_second_read=" << f.geometryReachedSecond
              << " second_read=" << f.receivedSecond << " last_read=" << f.lastReadServed << '\n';
        passed=f.geometryReachedSeek && f.receivedSecond && f.geometryReachedSecond && f.lastReadServed;
    }
    WNDCLASSW rendererClass=cls;
    rendererClass.lpfnWndProc=DefWindowProcW;
    rendererClass.lpszClassName=L"VRWindow";
    RegisterClassW(&rendererClass);
    HWND pane=CreateWindowExW(0,L"STATIC",L"",WS_CHILD,0,0,1,1,window,reinterpret_cast<HMENU>(0xE900),cls.hInstance,nullptr);
    HWND renderer=CreateWindowExW(0,L"VRWindow",L"",WS_CHILD,0,0,1,1,pane,nullptr,cls.hInstance,nullptr);
    const bool source=renderer && media::MpcLayoutAudit::source(window,renderer);
    std::cout<<"subtitle_on_off_fit_and_stable_native_source="<<source<<'\n';
    const bool startup=renderer && media::MpcLayoutAudit::startupSource(window,renderer);
    std::cout<<"startup_waits_for_composition_and_retains_visible_fallback="<<startup<<'\n';
    const bool flags=media::MpcLayoutAudit::retryFlags(window);
    std::cout<<"one_shot_flags_survive_rejected_layout="<<flags<<'\n';
    const bool bounded=media::MpcLayoutAudit::layoutTimesOutWithoutOwnerPump(window);
    std::cout<<"stalled_owner_cannot_acknowledge_queued_layout="<<bounded<<'\n';
    const bool detached=media::MpcLayoutAudit::destructorRetiresUnconfirmedOwner();
    std::cout<<"final_cleanup_retires_callbacks_when_exit_is_unconfirmed="<<detached<<'\n';
    const bool recovered=media::MpcLayoutAudit::prepareAfterTransient(window);
    std::cout<<"same_frame_recovers_before_open_and_errors_at_deadline="<<recovered<<'\n';
    passed=passed && source && startup && flags && bounded && detached && recovered;
    DestroyWindow(window);
    return !passed;
}

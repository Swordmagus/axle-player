// WinUI bindings for the native resource replay driver and its checkpoints.
    media::resource_replay::Observation resourceObservation(ULONGLONG now) {
        namespace rr = media::resource_replay;
        static_assert(int(media::Status::stopped)==int(rr::Status::stopped)&&int(media::Status::opening)==int(rr::Status::opening)&&
            int(media::Status::playing)==int(rr::Status::playing)&&int(media::Status::paused)==int(rr::Status::paused)&&
            int(media::Status::ended)==int(rr::Status::ended)&&int(media::Status::error)==int(rr::Status::error));
        rr::Observation observed;
        observed.status = static_cast<rr::Status>(state.status);
        observed.hasBackend = player.backend() != nullptr;
        observed.restoring = player.restoring(); observed.generation = player.generation();
        observed.backend = player.choice() == L"mpc" ? rr::Backend::mpc : rr::Backend::vlc;
        observed.ownedProcessId = player.backend() ? player.backend()->ownedProcessId() : 0;
        observed.nativeVideoReady = pictureInXaml ? composedPictureFits(videoPage ? nowHost : artworkHost) :
            IsWindowVisible(video) && positionedVideo && videoBounds.right-videoBounds.left>1 && videoBounds.bottom-videoBounds.top>1;
        observed.position = state.position; observed.duration = state.duration; observed.volume = state.volume; observed.muted = state.muted;
        observed.audioAckPending = pendingMuteIntent.waiting(player.generation(),state.status==media::Status::error,now) ||
            pendingVolumeIntent.waiting(player.generation(),state.status==media::Status::error,now);
        return observed;
    }
    void failResourceIo(char const* stage, DWORD win32Error = ERROR_SUCCESS, int nativeError = 0) noexcept {
        if (!resourceIoFailed) {
            resourceIoFailureStage = stage;
            resourceIoWin32Error = win32Error;
            resourceIoErrno = nativeError;
            resourceIoFailed = true;
        }
    }
    void resourceCheckpoint(char const* phase, unsigned cycle, ULONGLONG now, media::resource_replay::Observation const& observed) noexcept {
#ifdef MEDIA_RESOURCE_HANDLE_TRACE
        if(resourceHandleTrace)resourceHandleTrace->checkpoint(phase,cycle);
#endif
        if (resourceIoFailed) return;
        try {
            if (++resourceRecords > 4096) { failResourceIo("record_limit"); return; }
            std::ostringstream phaseText;
            phaseText << "{\"SessionId\":\"resource-" << GetCurrentProcessId() << "\",\"Phase\":\"" << phase
                << "\",\"Cycle\":" << cycle << ",\"Backend\":\"" << (!observed.hasBackend?"none":observed.backend==media::resource_replay::Backend::mpc?"mpc":"vlc")
                << "\",\"Generation\":" << observed.generation << ",\"OwnedProcessId\":" << observed.ownedProcessId << '}';
            if (!options.resourcePhaseFile.empty()) {
                auto temporary = options.resourcePhaseFile; temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
                errno = 0;
                std::ofstream phaseOut(temporary,std::ios::binary|std::ios::trunc);
                if (!phaseOut) { failResourceIo("phase_open", ERROR_SUCCESS, errno); return; }
                phaseOut << phaseText.str() << '\n'; phaseOut.flush();
                if (!phaseOut) { failResourceIo("phase_write_flush", ERROR_SUCCESS, errno); return; }
                phaseOut.close();
                if (!phaseOut) { failResourceIo("phase_close", ERROR_SUCCESS, errno); return; }
                const auto replacement = media::resource_checkpoint_io::replace(temporary, options.resourcePhaseFile);
                if (!replacement.success) {
                    failResourceIo(media::resource_checkpoint_io::name(replacement.stage), replacement.win32Error);
                    resourceIoCleanupError = replacement.cleanupError;
                    return;
                }
            }
            auto journal=options.smokeReport; journal+=L".events.ndjson";
            errno = 0;
            std::ofstream log(journal,std::ios::binary|std::ios::app);
            if (!log) { failResourceIo("journal_open", ERROR_SUCCESS, errno); return; }
            FILETIME utc{};GetSystemTimePreciseAsFileTime(&utc);ULARGE_INTEGER stamp{};stamp.LowPart=utc.dwLowDateTime;stamp.HighPart=utc.dwHighDateTime;
            log << "{\"sequence\":" << resourceRecords << ",\"elapsedMs\":" << now-resourceStarted << ",\"tickMs\":" << now
                << ",\"utcUnixMs\":" << (stamp.QuadPart-116444736000000000ull)/10000 << ",\"checkpoint\":" << phaseText.str()
                << ",\"status\":" << int(observed.status) << ",\"position\":" << (std::isfinite(observed.position)?std::to_string(observed.position):"null")
                << ",\"duration\":" << (std::isfinite(observed.duration)?std::to_string(observed.duration):"null")
                << ",\"volume\":" << observed.volume << ",\"muted\":" << (observed.muted?"true":"false")
                << ",\"hasBackend\":" << (observed.hasBackend?"true":"false") << ",\"restoring\":" << (observed.restoring?"true":"false");
            if (observed.status==media::resource_replay::Status::error && !state.error.empty()) {
                const auto error=winrt::Windows::Data::Json::JsonValue::CreateStringValue(state.error);
                log << ",\"backendError\":" << winrt::to_string(error.Stringify());
            }
            log << "}\n";
            log.flush();
            if (!log) { failResourceIo("journal_write_flush", ERROR_SUCCESS, errno); return; }
            log.close();
            if (!log) failResourceIo("journal_close", ERROR_SUCCESS, errno);
        } catch (...) { failResourceIo("exception"); }
    }
    struct ResourceOperations {
        Ui& ui;
        void checkpoint(char const* label,unsigned cycle,std::uint64_t now,media::resource_replay::Observation const&) {ui.resourceCheckpoint(label,cycle,now,ui.resourceObservation(now));}
        media::resource_replay::Submission submit(media::resource_replay::Command command,media::resource_replay::Entry const& entry,std::uint64_t expected) {
            namespace rr=media::resource_replay;
            if(command.action!=rr::Action::open&&command.action!=rr::Action::rapidReplace&&command.action!=rr::Action::failedOpen&&command.action!=rr::Action::close&&ui.player.generation()!=expected)return {false,ui.player.generation()};
            bool accepted=true;
            auto dispatch=[&](CommandId id,std::optional<double> value={}){return bool(ui.command({id,value,expected}));};
            auto openFixture=[&] {
                ui.store.backend=command.backend==rr::Backend::mpc?L"mpc":L"vlc";
                ui.store.volume=0;ui.player.volume(0);ui.player.mute(true);
                const auto before=ui.player.generation();ui.open(entry.path);
                return ui.player.generation()>before&&ui.player.backend()!=nullptr;
            };
            switch(command.action){
            case rr::Action::open:accepted=openFixture();break;
            case rr::Action::rapidReplace:accepted=openFixture();if(accepted)accepted=openFixture();break;
            case rr::Action::pause:case rr::Action::resume:accepted=dispatch(CommandId::playPause);break;
            case rr::Action::seek:accepted=dispatch(CommandId::seekTo,command.number);break;
            case rr::Action::volume:accepted=dispatch(CommandId::setVolume,command.number);break;
            case rr::Action::mute:ui.mute(command.boolean);break;
            case rr::Action::stop:accepted=dispatch(CommandId::stop);break;
            case rr::Action::close:ui.player.requestShutdown();break;
            case rr::Action::switchBackend:accepted=ui.selectPlaybackBackend(command.backend==rr::Backend::mpc?L"mpc":L"vlc");break;
            case rr::Action::failedOpen:{
                ui.store.backend=entry.backend==rr::Backend::mpc?L"mpc":L"vlc";ui.store.volume=0;ui.player.volume(0);ui.player.mute(true);
                const auto missing=ui.store.root/(L"resource-missing-"+std::to_wstring(GetCurrentProcessId())+L".mp4");
                std::error_code ec;
                if(fs::exists(missing,ec) || ec) accepted=false; else ui.open(missing.wstring());break;
            }
            case rr::Action::replay:accepted=dispatch(CommandId::seekTo,0.)&&dispatch(CommandId::playPause);break;
            }
            return {accepted,ui.player.generation()};
        }
    };
    void resourceStep(ULONGLONG now) {
        if(!resourceRun)return;
        ResourceOperations operations{*this};
        auto observed=resourceObservation(now);
        try {resourceRun->tick(now,observed,operations);}
        catch(...){resourceRun->abort("ui_command_exception",now,observed,operations);}
        if(resourceIoFailed)resourceRun->abort("checkpoint_io_failed",now,resourceObservation(now),operations);
        if(resourceRun->terminal())finishResourceReplay();
    }
    void finishResourceReplay() {
        const bool clean=player.backend()==nullptr;
        bool traceOkay=true;
#ifdef MEDIA_RESOURCE_HANDLE_TRACE
        if(resourceHandleTrace)traceOkay=resourceHandleTrace->finish();
#endif
        const bool pass=resourceRun->passed()&&clean&&!resourceIoFailed&&traceOkay;
        startupFailed=!pass;
        std::ofstream out(options.smokeReport,std::ios::binary|std::ios::trunc);
        out << "{\"schemaVersion\":1,\"pass\":" << (pass?"true":"false") << ",\"pid\":" << GetCurrentProcessId()
            << ",\"requestedCycles\":" << options.resourceConfig.cycles << ",\"completedCycles\":" << resourceRun->completedCycles()
            << ",\"entryCount\":" << options.resourceConfig.entries.size() << ",\"cleanupConfirmed\":" << (clean?"true":"false")
            << ",\"checkpointIoValid\":" << (!resourceIoFailed?"true":"false") << ",\"reason\":\"" << escapeDiagnostic(resourceRun->reason())
            << "\",\"checkpointIoFailureStage\":\"" << escapeDiagnostic(resourceIoFailureStage)
            << "\",\"checkpointIoWin32Error\":" << resourceIoWin32Error << ",\"checkpointIoErrno\":" << resourceIoErrno
            << ",\"checkpointIoCleanupError\":" << resourceIoCleanupError
            << ",\"shortSettleMs\":" << options.resourceConfig.shortSettleMs << ",\"finalSettleMs\":" << options.resourceConfig.finalSettleMs
            << ",\"eofReplay\":" << (options.resourceConfig.eofReplay?"true":"false") << ",\"rapidReplace\":" << (options.resourceConfig.rapidReplace?"true":"false")
            << ",\"backendSwitch\":" << (options.resourceConfig.backendSwitch?"true":"false") << ",\"failedOpen\":" << (options.resourceConfig.failedOpen?"true":"false")
            << ",\"resourceStability\":\"NOT_ASSESSED\",\"performance\":\"NOT_ASSESSED\",\"scope\":\"Hidden actual packaged WinUI/controller control and lifetime replay; no displayed-frame, colour or resource-flat verdict\"}\n";
        out.close();if(!out)startupFailed=true;
        options.resourceReplay=false;options.playbackSmoke=false;
        if(!clean){closePending=true;root.IsHitTestVisible(false);SetTimer(hwnd,playbackTimer,250,nullptr);}
        else{window.Close();xaml::Application::Current().Exit();}
    }

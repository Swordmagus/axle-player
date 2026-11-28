// Compiled only by -TitleMenuChecks. No diagnostic sampling runs in the player.
winrt::fire_and_forget seekRateSmoke() {
    auto keep=shared_from_this();
    try {
        winrt::apartment_context ui;
        const auto generation=player.generation();
        const auto savedRate=state.rate;
        const bool savedMute=state.muted;
        const bool audibleTest=GetEnvironmentVariableW(L"MEDIA_PLAYER_AUDIBLE_RATE_CHECK",nullptr,0)!=0;
        const auto duration=state.duration;
        if(!player.backend() || state.status!=media::Status::playing || duration<12) {
            finishSmoke(false,"The 4x seek test needs a playing clip of at least 12 seconds.");co_return;
        }
        ProbeCleanup restore{[&]{
            if(player.generation()==generation && player.backend()) {
                command({CommandId::setRate,savedRate,generation});
                if(state.status==media::Status::paused)command({CommandId::playPause,{},generation});
                if (audibleTest) player.mute(savedMute);
            }
        }};
        if (audibleTest) {
            // All chrome probes start muted. Only an explicitly requested audible
            // fixture exposes its own stream for the out-of-process session meter.
            player.mute(false);
            co_await winrt::resume_after(std::chrono::milliseconds(2300));co_await ui;
            if (player.generation()!=generation || !player.backend() || state.muted || state.status!=media::Status::playing) {
                finishSmoke(false,"The authored audio fixture did not establish unmuted playback.");co_return;
            }
        }
        const bool mpc=store.backend==L"mpc";
        media::mpc_picture::Mapping renderer;
        if (mpc) media::mpc_picture::observe(player.backend(),renderer);
        struct RatePoint { ULONGLONG wall; double graph; LONG64 picture; };
        std::vector<RatePoint> samples;
        auto sample=[&] {
            auto clock=renderer.get();
            samples.push_back({GetTickCount64(),state.position,
                clock?InterlockedCompareExchange64(&clock->picture,0,0):media::mpc_picture::unknown});
        };
        samples.reserve(760);
        sample();
        bool ok=bool(command({CommandId::setRate,4.,generation}));
        for(auto until=GetTickCount64()+2000; std::abs(state.rate-4.)>.01 && GetTickCount64()<until;) {
            co_await winrt::resume_after(std::chrono::milliseconds(25));co_await ui;
        }
        ok &= state.status==media::Status::playing && std::abs(state.rate-4.)<=.01;
        // MPC reports its selected rate as soon as the command is submitted.
        // Time distinct native clock updates after dispatch to exclude the old
        // cached position and the partial interval in which the rate changed.
        auto previous=state.position;
        unsigned clockUpdates{};
        ULONGLONG rateStart{},rateElapsed{};
        double clockStart{},measuredRate{};
        for(auto deadline=GetTickCount64()+5000; GetTickCount64()<deadline;) {
            co_await winrt::resume_after(std::chrono::milliseconds(25));co_await ui;
            if(player.generation()!=generation || !player.backend() || state.status!=media::Status::playing)break;
            sample();
            if(state.position<=previous)continue;
            previous=state.position;
            const auto now=samples.back().wall;
            if(++clockUpdates==2){rateStart=now;clockStart=previous;}
            if(rateStart && now-rateStart>=1100){
                rateElapsed=now-rateStart;
                measuredRate=(previous-clockStart)*1000./rateElapsed;
                break;
            }
        }
        const bool clockAtSpeed=player.generation()==generation && state.status==media::Status::playing &&
            measuredRate>=2.5 && measuredRate<=5.5;
        smokeChecks.push_back({"4x-moving-clock","Observed "+std::to_string(measuredRate)+
            " media seconds per wall second across "+std::to_string(rateElapsed)+" ms ("+
            std::to_string(clockUpdates)+" advancing clock samples after dispatch)",clockAtSpeed});
        ok &= clockAtSpeed;
        if (mpc) {
            const auto first=std::find_if(samples.begin(),samples.end(),[&](const RatePoint& point) {
                return rateStart && point.wall>=rateStart;
            });
            const auto end=samples.back();
            const bool observed=first!=samples.end() && first->picture>=0 && end.picture>=0 && end.wall>first->wall;
            const double pictureRate=observed?(end.picture-first->picture)*1e-4/(end.wall-first->wall):0.;
            const bool pictureAtSpeed=observed && pictureRate>=2.5 && pictureRate<=5.5;
            smokeChecks.push_back({"4x-presented-clock","Observed "+std::to_string(pictureRate)+
                " presented media seconds per wall second over the graph measurement interval",pictureAtSpeed});
            ok &= pictureAtSpeed;
            // Longer fixtures must sustain the selected speed after startup buffering.
            // Read displayed media time directly from the owned renderer even when
            // the controller has not yet received its next position notification.
            const bool extended=GetEnvironmentVariableW(L"MEDIA_PLAYER_EXTENDED_RATE_CHECK",nullptr,0)!=0;
            const ULONGLONG sustainedMs=extended?30000:10000;
            if (duration-state.position>sustainedMs*.004+15. && player.generation()==generation && state.status==media::Status::playing) {
                const auto initial=samples.back();
                while (samples.back().wall-initial.wall<sustainedMs) {
                    co_await winrt::resume_after(std::chrono::milliseconds(25));co_await ui;
                    if (player.generation()!=generation || !player.backend() || state.status!=media::Status::playing) break;
                    sample();
                }
                const auto last=samples.back();
                const auto elapsed=last.wall-initial.wall;
                const double graphRate=elapsed?(last.graph-initial.graph)*1000./elapsed:0.;
                const double renderedRate=elapsed && initial.picture>=0 && last.picture>=0?
                    (last.picture-initial.picture)*1e-4/elapsed:0.;
                const bool steady=elapsed>=sustainedMs && graphRate>=3.75 && graphRate<=4.25 &&
                    renderedRate>=3.75 && renderedRate<=4.25;
                smokeChecks.push_back({"4x-sustained-picture","Graph "+std::to_string(graphRate)+
                    "x, presented picture "+std::to_string(renderedRate)+"x across "+std::to_string(elapsed)+" ms",steady});
                ok &= steady;
            } else if (extended) {
                smokeChecks.push_back({"4x-sustained-picture","The extended check needs 135 seconds of remaining media.",false});
                ok=false;
            }
            if (extended && samples.size()>2) {
                // The extended fixture uses a 30 or 60 fps source. Report a genuine
                // motion stall even if a later catch-up makes the average rate 4x.
                const auto start=samples[1].wall;
                auto unchangedSince=start;
                ULONGLONG initialHold{},laterHold{},pollGap{};
                for (size_t i=2;i<samples.size();++i) {
                    const auto& point=samples[i];
                    const auto& previousPoint=samples[i-1];
                    pollGap=std::max(pollGap,point.wall-previousPoint.wall);
                    if (point.picture!=previousPoint.picture) unchangedSince=point.wall;
                    auto& longest=point.wall-start<=2500?initialHold:laterHold;
                    longest=std::max(longest,point.wall-unchangedSince);
                }
                const bool moving=initialHold<500 && laterHold<500 && pollGap<500;
                smokeChecks.push_back({"4x-continuous-motion","Longest repeated picture timestamp at startup "+
                    std::to_string(initialHold)+" ms, thereafter "+std::to_string(laterHold)+
                    " ms. Largest interval between observations "+std::to_string(pollGap)+" ms",moving});
                ok &= moving;
            }
            if (!options.smokeReport.empty()) {
                auto path=options.smokeReport; path+=L".rate.csv";
                std::ofstream out(path);
                out<<"tickMs,graphSec,picture100ns\n"<<std::setprecision(12);
                for(const auto& point:samples) out<<point.wall<<','<<point.graph<<','<<point.picture<<'\n';
                out.close();
                if (!out) {finishSmoke(false,"Cannot write rate observation report.");co_return;}
            }
        }
        for(int step=0;step<3;++step) {
            const bool paused=step==2;
            if(paused) {
                ok &= bool(command({CommandId::playPause,{},generation}));
                for(auto until=GetTickCount64()+2000; state.status!=media::Status::paused && GetTickCount64()<until;) {
                    co_await winrt::resume_after(std::chrono::milliseconds(25));co_await ui;
                }
            }
            const auto origin=state.position;
            // Extended runs can advance beyond the midpoint before the first seek.
            const auto midpoint=duration*.5;
            const auto forwardTarget=origin<midpoint?midpoint:origin+(duration-origin)*.5;
            const auto target=step==0?forwardTarget:duration*(step==1?.12:.34);
            const auto started=GetTickCount64();
            const bool dispatched=bool(command({CommandId::seekTo,target,generation}));
            bool accepted=false;
            double observed=origin;
            for(auto deadline=started+2700; GetTickCount64()<deadline && player.generation()==generation && player.backend();) {
                co_await winrt::resume_after(std::chrono::milliseconds(20));co_await ui;
                const auto now=GetTickCount64();
                if(now-started>=2700)break; // An expired request cannot pass this test.
                const auto delta=state.position-target;
                const auto advance=paused?0.:4.*(now-started)/1000.;
                if(!pendingSeekIntent.waiting(seekAckContext(now)) && delta>=-.6 && delta<=advance+.6 &&
                   state.status==(paused?media::Status::paused:media::Status::playing)) {
                    observed=state.position;accepted=true;break;
                }
            }
            const auto delay=GetTickCount64()-started;
            co_await winrt::resume_after(std::chrono::milliseconds(500));co_await ui;
            const auto progression=state.position-observed;
            const bool pass=dispatched && accepted && player.generation()==generation &&
                (paused?std::abs(progression)<.12:progression>.15);
            smokeChecks.push_back({step==0?"4x-forward":step==1?"4x-backward":"4x-paused",
                "From "+std::to_string(origin)+", target "+std::to_string(target)+", first acknowledged clock "+
                std::to_string(observed)+" at "+std::to_string(delay)+" ms, subsequent clock delta "+
                std::to_string(progression),pass});
            ok &= pass;
        }
        restore.run();
        for(auto until=GetTickCount64()+2000; (std::abs(state.rate-savedRate)>.01 || state.status!=media::Status::playing) && GetTickCount64()<until;) {
            co_await winrt::resume_after(std::chrono::milliseconds(25));co_await ui;
        }
        ok &= state.status==media::Status::playing && std::abs(state.rate-savedRate)<=.01;
        finishSmoke(ok,"Normal transport commands tested 4x seek acknowledgement and restored playback.");
    } catch(winrt::hresult_error const& e){finishSmoke(false,winrt::to_string(e.message()));}
      catch(std::exception const& e){finishSmoke(false,e.what());}
      catch(...){finishSmoke(false,"Unexpected seek-rate probe failure.");}
}

winrt::fire_and_forget timelinePictureSmoke() {
    auto keep=shared_from_this();
    try {
    winrt::apartment_context thread;
    using Clock=std::chrono::steady_clock;
    auto ms=[](Clock::time_point from){return std::chrono::duration<double,std::milli>(Clock::now()-from).count();};
    const auto generation=player.generation();
    const auto report=options.smokeReport;
    const bool mpc=store.backend==L"mpc";
    media::mpc_picture::Mapping renderer;
        if(!player.backend()){finishSmoke(false,"The timeline playback session is unavailable.");co_return;}
        if(mpc)media::mpc_picture::observe(player.backend(),renderer);
        if(state.duration<35 || (mpc && !renderer.get())) {
            finishSmoke(false,"Indexed timeline fixture or owned renderer missing.");co_return;
        }
        co_await winrt::resume_after(std::chrono::milliseconds(350));co_await thread;
        ProbeCleanup releaseTimeline{[&]{endTimeline(false);}};
        std::ofstream trace(fs::path(report.wstring()+L".csv"));
        if (!trace) { finishSmoke(false,"Cannot open timeline report"); co_return; }
        trace<<"gesture,target,dispatchMs,pictureMs,observations,immediateLabel,correctPicture\n";
        bool ok=true;
        const int targets[]{7,22,11,28,17,30,13,24};
        for(int mode=0;mode<3;++mode) for(int target:targets) {
            beginTimeline();
            if(mode==1) {
                // A reversal within one preview interval, followed by a new exact final.
                for(double delta:{4.,-2.,3.,-1.}) {
                    seekBar.Value(target+delta);
                    co_await winrt::resume_after(std::chrono::milliseconds(8));co_await thread;
                }
            }
            const auto when=Clock::now();
            seekBar.Value(target);
            const bool immediate=elapsed.Text()==clockText(target);
            if(mode!=2) endTimeline(true);
            const double dispatchMs=ms(when);
            bool correct=false;
            int samples=0;
            while(!correct && ms(when)<3000 && player.generation()==generation && player.backend()) {
                ++samples;
                if(mpc) {
                    const auto pts=InterlockedCompareExchange64(&renderer.get()->picture,0,0)*1e-7;
                    correct=pts>=target-.001 && pts<target+1;
                    if(!correct) {co_await winrt::resume_after(std::chrono::milliseconds(4));co_await thread;}
                } else {
                    const auto base=report.parent_path()/(report.stem().wstring()+L"-"+std::to_wstring(mode)+
                        L"-"+std::to_wstring(target)+L"-"+std::to_wstring(samples));
                    const auto png=fs::path(base.wstring()+L".png");
                    const auto landmark=fs::path(base.wstring()+L".marker");
                    std::error_code ec;
                    if (fs::exists(png,ec) || ec || fs::exists(landmark,ec) || ec) {
                        finishSmoke(false,"Timeline output path already occupied"); co_return;
                    }
                    ProbeCleanup removeProbeFiles{[png,landmark] {
                        std::error_code ignored; fs::remove(png,ignored); fs::remove(landmark,ignored);
                    }};
                    if(player.backend()->snapshot(png.wstring())) {
                        int decoded=-1;
                        bool markerReady=false;
                        // The producer can create the marker before its buffered
                        // digits become readable. Retry the read until it parses.
                        while(ms(when)<3000 && player.generation()==generation) {
                            std::ifstream marker(landmark);
                            if(marker>>decoded){markerReady=true;break;}
                            co_await winrt::resume_after(std::chrono::milliseconds(4));co_await thread;
                        }
                        correct=markerReady && decoded==target%8;
                    } else {co_await winrt::resume_after(std::chrono::milliseconds(8));co_await thread;}
                }
            }
            trace<<(mode==0?"click":mode==1?"burst":"held")<<','<<target<<','<<dispatchMs<<','<<ms(when)<<','<<samples<<','<<immediate<<','<<correct<<std::endl;
            ok=ok && correct && immediate && generation==player.generation();
            co_await winrt::resume_after(std::chrono::milliseconds(120));co_await thread;
        }
        endTimeline(true);
        trace.close();
        if (!trace) { finishSmoke(false,"Timeline report write failed"); co_return; }
        const bool playing=state.status==media::Status::playing && player.generation()==generation;
        smokeChecks.push_back({"timeline-pictures",mpc?"Indexed renderer presentation timestamps":"Indexed decoder snapshot landmarks",ok});
        smokeChecks.push_back({"playback-continuity","Playing in the same session after all seeks",playing});
        finishSmoke(ok && playing,"Eight timeline releases, eight rapid reversals and eight decoded targets during one held gesture.");
    } catch(winrt::hresult_error const& e) {finishSmoke(false,winrt::to_string(e.message()));}
      catch(std::exception const& e) {finishSmoke(false,e.what());}
      catch(...) {finishSmoke(false,"Unexpected timeline picture probe failure.");}
}

winrt::fire_and_forget liveAccentSmoke() {
    auto lifetime=shared_from_this();
    try {
    winrt::apartment_context dispatcher;
    const auto original=useSystemAccent;
        auto volume=volumeComponent;
        if(!volume || !volume->flyout() || !volume->slider() || !volume->muteButton()) {
            finishSmoke(false,"Volume controls are unavailable.");co_return;
        }
        ProbeCleanup restoreOverride{[this,prior=transportTestOverride]{transportTestOverride=prior;}};
        ProbeCleanup restoreColor{[&]{if(useSystemAccent!=original){useSystemAccent=original;applyAccent();}}};
        ProbeCleanup closeVolume{[&]{volume->flyout().Hide();}};
        transportTestOverride=true;
        transportActivity();
        if (!muteButton || !muteButton.IsLoaded() || muteButton.Visibility()!=xaml::Visibility::Visible) {
            finishSmoke(false,"Volume flyout anchor is unavailable"); co_return;
        }
        volume->flyout().ShowAt(muteButton);
        co_await winrt::resume_after(std::chrono::milliseconds(350));co_await dispatcher;
        auto row=volume->flyout().Content().try_as<xaml::FrameworkElement>();
        auto slider=volume->slider();
        if(!row || !slider){finishSmoke(false,"Live volume controls detached.");co_return;}
        slider.ApplyTemplate();
        using Tree=xaml::Media::VisualTreeHelper;
        using Node=xaml::DependencyObject;
        auto named=[&](auto&& self,Node const& node,std::wstring_view name)->xaml::FrameworkElement {
            if(auto element=node.try_as<xaml::FrameworkElement>();element && element.Name()==name) return element;
            for(int i=0,n=Tree::GetChildrenCount(node);i<n;++i)
                if(auto result=self(self,Tree::GetChild(node,i),name)) return result;
            return nullptr;
        };
        controls::FlyoutPresenter presenter{nullptr};
        for(Node node=row;node && !presenter;node=Tree::GetParent(node)) presenter=node.try_as<controls::FlyoutPresenter>();
        auto track=named(named,slider,L"HorizontalDecreaseRect").try_as<xaml::Shapes::Rectangle>();
        if(!track || !presenter) {finishSmoke(false,"Live volume slider template or popup presenter missing.");co_return;}
        auto fill=track.Fill().try_as<xaml::Media::SolidColorBrush>();
        auto glyph=volume->muteButton().Content().try_as<controls::FontIcon>();
        if(!fill || !glyph){finishSmoke(false,"Live volume rail brush or icon missing.");co_return;}
        auto center=[&](xaml::FrameworkElement const& e) {
            return e.TransformToVisual(row).TransformPoint({float(e.ActualWidth()/2),float(e.ActualHeight()/2)}).Y;
        };
        const auto width=presenter.ActualWidth(),height=presenter.ActualHeight(),radius=presenter.CornerRadius().TopLeft;
        const auto delta=std::abs(center(glyph)-center(track));
        const bool geometry=std::abs(width-284)<=2 && std::abs(height-62)<=2 && radius==8 && delta<=2;
        smokeChecks.push_back({"volume-flyout-layout",std::to_string(width)+" x "+std::to_string(height)+
            ", radius="+std::to_string(radius)+", icon/rail center delta="+std::to_string(delta),geometry});
        bool colors=true;
        for(bool system:{false,true,false}) {
            useSystemAccent=system;
            applyAccent();
            const bool light=slider.ActualTheme()==xaml::ElementTheme::Light;
            const auto expected=media::ui::reference_accent::color(light,system);
            auto actual=track.Fill().try_as<xaml::Media::SolidColorBrush>();
            if(!actual){colors=false;break;}
            const auto c=actual.Color();
            colors=colors && c==expected && actual==fill;
            smokeChecks.push_back({system?"open-slider-system":"open-slider-zest",
                "Same instantiated rail RGB "+std::to_string(c.R)+","+std::to_string(c.G)+","+std::to_string(c.B),
                c==expected && actual==fill});
        }
        closeVolume.run();
        restoreColor.run();
        restoreOverride.run();
        finishSmoke(geometry && colors,"Checked the already-open volume flyout synchronously for all accent transitions.");
    } catch(winrt::hresult_error const& e) {finishSmoke(false,winrt::to_string(e.message()));}
      catch(std::exception const& e){finishSmoke(false,e.what());}
      catch(...){finishSmoke(false,"Unexpected live accent probe failure.");}
}


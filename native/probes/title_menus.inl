// Compiled only by Build-WinUI.ps1 -TitleMenuChecks. The ordinary player omits this driver.
template<class Action>
struct ProbeCleanup {
    Action action;
    bool armed=true;
    void run() noexcept {
        if(std::exchange(armed,false))try {action();} catch(...) {}
    }
    ~ProbeCleanup(){run();}
};
bool playbackControlsAttached() {
    auto ownerRoot=root.XamlRoot();
    auto transportRoot=footer.XamlRoot();
    if (!ownerRoot || titlebarHost.Parent()!=root || titlebarSurface.Parent()!=titlebarHost ||
        titlebarSurface.XamlRoot()!=ownerRoot || !transportRoot)
        return false;
    return fullscreenOverlay.active() ? fullscreenOverlay.hosts(footer) && transportRoot!=ownerRoot
                                      : footer.Parent()==root && transportRoot==ownerRoot;
}
bool playbackControlsShown() {
    const auto shown=[](xaml::FrameworkElement const& element) {
        return element.IsLoaded() && element.Visibility()==xaml::Visibility::Visible &&
               element.IsHitTestVisible() && element.Opacity()>.99 && element.ActualHeight()>0;
    };
    const auto overlay=fullscreenOverlay.siteBridge();
    return playbackControlsAttached() && shown(titlebarSurface) && shown(footer) &&
           (!overlay || overlay.IsVisible());
}
struct TooltipAtPresenterMove {
    controls::ToolTip tip;
    bool observed{}, open{};
    static LRESULT CALLBACK observe(HWND owner,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR context) {
        auto& probe=*reinterpret_cast<TooltipAtPresenterMove*>(context);
        if (msg==WM_WINDOWPOSCHANGING && l && !probe.observed && !(reinterpret_cast<WINDOWPOS*>(l)->flags&SWP_NOSIZE)) {
            probe.observed=true;
            try {probe.open=probe.tip.IsOpen();} catch (...) {probe.open=true;}
        }
        return DefSubclassProc(owner,msg,w,l);
    }
};
winrt::Windows::Foundation::IAsyncOperation<bool> checkPlaybackTooltipDuringGeometry(bool presenter) {
    auto keep=shared_from_this();
    winrt::apartment_context dispatcher;
    const auto targetButton=presenter ? fullscreenButton : playButton;
    if (!targetButton || !playbackControlsAttached() || !composedPictureFits(nowHost)) co_return false;
    const auto xamlRoot=targetButton.XamlRoot();
    if (!xamlRoot) co_return false;
    const auto previous=controls::ToolTipService::GetToolTip(targetButton);
    controls::ToolTip tip;
    tip.Content(winrt::box_value(winrt::hstring(presenter ? L"Fullscreen" : L"Play")));
    tip.PlacementTarget(targetButton);
    tip.XamlRoot(xamlRoot);
    controls::ToolTipService::SetToolTip(targetButton,tip);
    ProbeCleanup restoreTip{[&]{tip.IsOpen(false);controls::ToolTipService::SetToolTip(targetButton,previous);}};
    auto attached=[&]{
        for (auto popup:mediaui::VisualTreeHelper::GetOpenPopupsForXamlRoot(xamlRoot))
            if (popup.IsOpen() && popup.Child()==tip) return true;
        return false;
    };
    tip.IsOpen(true);
    for (int i=0;i<30 && (!attached() || tip.ActualWidth()<=0);++i) {
        co_await winrt::resume_after(std::chrono::milliseconds(25)); co_await dispatcher;
    }
    const bool previsible=attached() && tip.IsOpen() && tip.IsLoaded() && tip.ActualWidth()>0;
    if (presenter) {
        TooltipAtPresenterMove probe{tip};
        constexpr UINT_PTR id=1;
        if (!SetWindowSubclass(hwnd,probe.observe,id,reinterpret_cast<DWORD_PTR>(&probe))) co_return false;
        ProbeCleanup unhook{[&]{RemoveWindowSubclass(hwnd,probe.observe,id);}};
        toggleFull();
        const bool closedAtEntry=full && probe.observed && !probe.open && !tip.IsOpen() && !attached();
        unhook.run();
        if (full) toggleFull();
        for (int i=0;i<120 && !composedPictureFits(nowHost);++i) {
            co_await winrt::resume_after(std::chrono::milliseconds(25));co_await dispatcher;
        }
        tip.IsOpen(true);
        for (int i=0;i<30 && (!attached() || tip.ActualWidth()<=0);++i) {
            co_await winrt::resume_after(std::chrono::milliseconds(25));co_await dispatcher;
        }
        const bool recovered=!full && attached() && tip.IsLoaded() && tip.ActualWidth()>0 &&
            controls::ToolTipService::GetToolTip(targetButton)==tip;
        smokeChecks.push_back({"fullscreen-tooltip-before-presenter-move",
            "Fullscreen tooltip rendered before entry="+std::to_string(previsible)+", closed at first native resize="+
            std::to_string(closedAtEntry)+", same tooltip reopened after return="+std::to_string(recovered),
            previsible && closedAtEntry && recovered});
        co_return previsible && closedAtEntry && recovered;
    }
    RECT original{};GetWindowRect(hwnd,&original);
    ProbeCleanup restoreBounds{[&]{SetWindowPos(hwnd,nullptr,0,0,original.right-original.left,original.bottom-original.top,
                                               SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);}};
    SendMessageW(hwnd,WM_ENTERSIZEMOVE,0,0);
    ProbeCleanup release{[&]{SendMessageW(hwnd,WM_EXITSIZEMOVE,0,0);}};
    RECT target=original;
    target.right=target.left+650;target.bottom=target.top+400;
    SendMessageW(hwnd,WM_SIZING,WMSZ_BOTTOMRIGHT,reinterpret_cast<LPARAM>(&target));
    const bool enteredClosed=!tip.IsOpen() && !attached();
    const bool resized=SetWindowPos(hwnd,nullptr,0,0,target.right-target.left,target.bottom-target.top,
                                   SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
    co_await winrt::resume_after(std::chrono::milliseconds(100));co_await dispatcher;
    const bool held=resized && sizingWindowGeometry && !attached() && !tip.IsOpen() &&
        playbackControlsShown() && composedPictureFits(nowHost);
    release.run();
    tip.IsOpen(true);
    for (int i=0;i<30 && (!attached() || tip.ActualWidth()<=0);++i){
        co_await winrt::resume_after(std::chrono::milliseconds(25));co_await dispatcher;
    }
    const bool reopened=attached() && tip.IsOpen() && tip.IsLoaded() && tip.ActualWidth()>0 &&
        controls::ToolTipService::GetToolTip(targetButton)==tip;
    const bool pass=previsible && enteredClosed && held && reopened;
    smokeChecks.push_back({"playback-tooltip-live-resize",
        "Play tooltip rendered before gesture="+std::to_string(previsible)+", closed on entry="+std::to_string(enteredClosed)+
        ", absent with title and transport shown while held="+std::to_string(held)+", reopened after release="+std::to_string(reopened),pass});
    co_return pass;
}
winrt::fire_and_forget resizeStripSmoke(bool stress=false) {
    auto lifetime=shared_from_this();
    winrt::apartment_context dispatcher;
    try {
        auto app=window.AppWindow();
        const auto original=app.Size();
        const auto generation=player.generation();
        const auto worker=player.backend() ? player.backend()->ownedProcessId() : 0;
        const auto priorOverride=std::exchange(transportTestOverride,false);
        ProbeCleanup restore{[&] {
            if (editingWindowGeometry) SendMessageW(hwnd,WM_EXITSIZEMOVE,0,0);
            app.Resize(original);
            transportTestOverride=priorOverride;
        }};
        for (auto until=GetTickCount64()+5000;GetTickCount64()<until && !composedPictureFits(nowHost);) {
            co_await winrt::resume_after(std::chrono::milliseconds(30)); co_await dispatcher;
        }
        if (!composedPictureFits(nowHost) || !playbackControlsAttached() || !worker) {
            finishSmoke(false,"A fitted composition surface and attached playback controls are required."); co_return;
        }
        const auto panel=composed->panel();
        const double sourceWidth=panel.Width(),sourceHeight=panel.Height();
        RECT client{},outer{};
        GetClientRect(hwnd,&client); GetWindowRect(hwnd,&outer);
        const LONG borderW=outer.right-outer.left-client.right,borderH=outer.bottom-outer.top-client.bottom;
        const auto start=state.position;
        const auto fits=[&](LONG width,LONG height) {
            RECT r{};
            if (!GetClientRect(hwnd,&r) || r.right!=width || r.bottom!=height ||
                !playbackControlsShown() || !composedPictureFits(nowHost) || !composed || composed->panel()!=panel ||
                panel.Width()!=sourceWidth || panel.Height()!=sourceHeight) return false;
            const double scale=root.XamlRoot().RasterizationScale();
            const auto overlay=fullscreenOverlay.siteBridge();
            POINT origin{};
            if (overlay && !ClientToScreen(hwnd,&origin)) return false;
            using CoordinateConverter=winrt::Microsoft::UI::Content::ContentCoordinateConverter;
            const auto converter=overlay ? CoordinateConverter::CreateForWindowId(overlay.WindowId()) : nullptr;
            const auto bounds=[&](xaml::FrameworkElement const& element) {
                const auto extent=winrt::Windows::Foundation::Rect{0,0,float(element.ActualWidth()),float(element.ActualHeight())};
                auto current=element.XamlRoot();
                const auto rect=element.TransformToVisual(current.Content()).TransformBounds(extent);
                if (!converter || current==root.XamlRoot()) return rect;
                const auto pixels=converter.ConvertLocalToScreen(rect);
                return winrt::Windows::Foundation::Rect{float((pixels.X-origin.x)/scale),float((pixels.Y-origin.y)/scale),
                                                        float(pixels.Width/scale),float(pixels.Height/scale)};
            };
            const auto rail=bounds(seekBar), transport=bounds(footer), title=bounds(titlebarSurface);
            const auto bar=app.TitleBar();
            RECT screen{},caption{};
            auto buttons=FindWindowExW(hwnd,nullptr,L"ReunionWindowingCaptionControls",nullptr);
            if (!buttons || !GetClientRect(hwnd,&screen) || !GetWindowRect(buttons,&caption)) return false;
            MapWindowPoints(hwnd,nullptr,reinterpret_cast<POINT*>(&screen),2);
            if (!media::presentation::captionAtReservedEdge(caption,screen,bar.LeftInset(),bar.RightInset(),GetDpiForWindow(hwnd)))
                return false;
            return std::abs(root.ActualWidth()*scale-width)<=1.5 && std::abs(root.ActualHeight()*scale-height)<=1.5 &&
                std::abs(title.X*scale)<=1.5 && std::abs(titlebarSurface.Padding().Left*scale-bar.LeftInset())<=1.5 && std::abs(title.Y*scale)<=1.5 &&
                std::abs((title.X+title.Width)*scale-width)<=1.5 && std::abs(titlebarSurface.Padding().Right*scale-bar.RightInset())<=1.5 &&
                std::abs(transport.X*scale)<=1.5 && std::abs(transport.Width*scale-width)<=1.5 &&
                std::abs((transport.Y+transport.Height)*scale-height)<=1.5 &&
                rail.Width>0 && rail.X>=-.5 && rail.X+rail.Width<=root.ActualWidth()+.5 &&
                rail.Y>=transport.Y-.5 && rail.Y+rail.Height<=root.ActualHeight()+.5;
        };
        const auto resize=[&](LONG width,LONG height) {
            RECT target{outer.left,outer.top,outer.left+width+borderW,outer.top+height+borderH};
            SendMessageW(hwnd,WM_SIZING,WMSZ_BOTTOMRIGHT,reinterpret_cast<LPARAM>(&target));
            app.Resize({width+borderW,height+borderH});
        };
        const auto volume=muteButton.Flyout();
        bool openBeforeMove=false;
        if (stress) {
            volume.ShowAt(muteButton);
            for (auto until=GetTickCount64()+1200;GetTickCount64()<until && (!volume.IsOpen() || transportOverlays.empty());) {
                co_await winrt::resume_after(std::chrono::milliseconds(25)); co_await dispatcher;
            }
            openBeforeMove=volume.IsOpen() && !transportOverlays.empty();
        }
        SendMessageW(hwnd,WM_ENTERSIZEMOVE,0,0);
        bool flyoutDismissed=true;
        if (stress) {
            // Observe the move-loop handler before changing the window size.
            // A later platform dismissal would mask a stranded owner flyout.
            for (auto until=GetTickCount64()+750;GetTickCount64()<until && (volume.IsOpen() || !transportOverlays.empty());) {
                co_await winrt::resume_after(std::chrono::milliseconds(25)); co_await dispatcher;
            }
            flyoutDismissed=openBeforeMove && !volume.IsOpen() && transportOverlays.empty();
            smokeChecks.push_back({"move-dismisses-transport-flyout",
                "Volume flyout was open="+std::to_string(openBeforeMove)+", remains open="+std::to_string(volume.IsOpen())+
                ", remaining transport holds="+std::to_string(transportOverlays.size()), flyoutDismissed});
            if (volume.IsOpen()) volume.Hide();
        }
        const auto background=root.Background();
        const auto videoSurface=composed ? composed->surfaceHandle() : nullptr;
        const auto noticeInk=notice.Foreground();
        bool retainedColours=(background || videoSurface) && noticeInk;
        std::vector<SIZE> sizes{{1384,892},{804,443},{1384,892}};
        if (stress) {
            MONITORINFO monitor{};
            monitor.cbSize=sizeof(monitor);
            if (!GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)) {
                finishSmoke(false,"Cannot obtain the test monitor work area."); co_return;
            }
            const auto& area=monitor.rcWork;
            const SIZE wide{std::min<LONG>(2544,area.right-area.left-borderW),std::min<LONG>(1632,area.bottom-area.top-borderH)};
            sizes.insert(sizes.end(),{wide,{650,400},wide,{650,400}});
        }
        bool arranged=true;
        for (auto size:sizes) {
            resize(size.cx,size.cy);
            bool matched=false;
            for (auto until=GetTickCount64()+2000;GetTickCount64()<until && !matched;) {
                co_await winrt::resume_after(std::chrono::milliseconds(25)); co_await dispatcher;
                matched=sizingWindowGeometry && fits(size.cx,size.cy);
            }
            arranged &= matched;
            retainedColours &= root.Background()==background && composed && composed->surfaceHandle()==videoSurface &&
                notice.Foreground()==noticeInk;
            smokeChecks.push_back({"playback-resize-"+std::to_string(size.cx)+"x"+std::to_string(size.cy),
                "The picture, title insets, measured footer and visible seek fit the accepted client while sizing.",matched});
            if (!matched) break;
        }
        smokeChecks.push_back({"playback-resize-retains-brushes","Playback background and notice ink retain identity across geometry changes.",retainedColours});
        if (stress && arranged) {
            const auto size=sizes.back();
            bool visible=true;
            for (auto until=GetTickCount64()+media::presentation::TransportVisibilityPolicy::idleMs+300;
                 GetTickCount64()<until;) {
                co_await winrt::resume_after(std::chrono::milliseconds(100)); co_await dispatcher;
                updateTransportAnimation();
                visible &= sizingWindowGeometry && fits(size.cx,size.cy);
            }
            arranged &= visible;
            smokeChecks.push_back({"held-transport-past-idle","Controls remain attached and usable throughout the held interval.",visible});
        }
        SendMessageW(hwnd,WM_EXITSIZEMOVE,0,0);
        if (stress) {
            const auto inkBeforeRefresh=notice.Foreground();
            SendMessageW(hwnd,WM_SYSCOLORCHANGE,0,0);
            const bool highContrast=winrt::Windows::UI::ViewManagement::AccessibilitySettings().HighContrast();
            const bool refreshed=notice.Foreground()!=inkBeforeRefresh && bool(transportBrushes)!=highContrast;
            smokeChecks.push_back({"playback-palette-after-resize",
                "An owned-window palette notification refreshed ink under the current Windows contrast setting.",refreshed});
            arranged &= refreshed;
        }
        for (auto until=GetTickCount64()+1800;GetTickCount64()<until && state.position<=start+.25;) {
            co_await winrt::resume_after(std::chrono::milliseconds(50)); co_await dispatcher;
        }
        const bool live=!editingWindowGeometry && player.generation()==generation && player.backend() &&
            player.backend()->ownedProcessId()==worker && state.status==media::Status::playing && state.position>start+.25;
        smokeChecks.push_back({"playing-after-resize","The same decoder advanced past the initial position.",live});
        restore.run();
        finishSmoke(live && arranged && retainedColours && flyoutDismissed,"Checked compositor and transport geometry across accepted owner resizes.");
    } catch (winrt::hresult_error const& e) { finishSmoke(false,winrt::to_string(e.message())); }
      catch (std::exception const& e) { finishSmoke(false,e.what()); }
}

#include "timeline_picture.inl"
winrt::fire_and_forget titleMenuSmoke() {
    const bool presenterTooltip=GetEnvironmentVariableW(L"MEDIA_PLAYER_TOOLTIP_PRESENTER_CHECK",nullptr,0)!=0;
    if (presenterTooltip || GetEnvironmentVariableW(L"MEDIA_PLAYER_TOOLTIP_GEOMETRY_CHECK",nullptr,0)) {
        try {finishSmoke(co_await checkPlaybackTooltipDuringGeometry(presenterTooltip),"Checked the playback tooltip across the requested window transition.");}
        catch(winrt::hresult_error const& e){finishSmoke(false,winrt::to_string(e.message()));}
        co_return;
    }
    // Older automation requests a contraction through this alias.
    if (GetEnvironmentVariableW(L"MEDIA_PLAYER_VLC_HOST_ORDER_CHECK",nullptr,0)) {resizeStripSmoke(); co_return;}
    if (GetEnvironmentVariableW(L"MEDIA_PLAYER_SEEK_RATE_CHECK",nullptr,0)) {seekRateSmoke(); co_return;}
    if (GetEnvironmentVariableW(L"MEDIA_PLAYER_TIMELINE_CHECK",nullptr,0)) {timelinePictureSmoke(); co_return;}
    if (GetEnvironmentVariableW(L"MEDIA_PLAYER_THEME_CHECK",nullptr,0)) {liveAccentSmoke(); co_return;}
    if (GetEnvironmentVariableW(L"MEDIA_PLAYER_RESIZE_STRESS",nullptr,0)) {resizeStripSmoke(true); co_return;}
    if (GetEnvironmentVariableW(L"MEDIA_PLAYER_RESIZE_CHECK",nullptr,0)) {resizeStripSmoke(); co_return;}
    auto lifetime = shared_from_this();
    try {
    winrt::apartment_context dispatcher;
    auto generation = player.generation();
    const auto observe = [&](std::string name, bool passed, std::string detail) {
        smokeChecks.push_back({std::move(name), std::move(detail), passed});
    };
    const auto find = [](TitleItems const& rows, std::wstring_view label) -> controls::MenuFlyoutItemBase {
        for (const auto& row : rows) {
            if (auto item = row.try_as<controls::MenuFlyoutItem>(); item && item.Text() == label) return row;
            if (auto sub = row.try_as<controls::MenuFlyoutSubItem>(); sub && sub.Text() == label) return row;
        }
        return nullptr;
    };
    const auto invoke = [](controls::MenuFlyoutItemBase const& target) {
        if (!target || !target.IsEnabled()) return false;
        auto item = target.try_as<controls::MenuFlyoutItem>();
        if (!item) return false;
        auto peer = xaml::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(item);
        if (!peer) return false;
        auto action = peer.GetPattern(xaml::Automation::Peers::PatternInterface::Invoke)
                          .try_as<xaml::Automation::Provider::IInvokeProvider>();
        if (!action) return false;
        action.Invoke();
        return true;
    };
    const auto expandSubmenu = [](controls::MenuFlyoutSubItem const& sub) {
        if (!sub || !sub.IsEnabled()) return;
        auto peer=xaml::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(sub);
        if (peer) if (auto provider=peer.GetPattern(xaml::Automation::Peers::PatternInterface::ExpandCollapse)
                                       .try_as<xaml::Automation::Provider::IExpandCollapseProvider>())
            provider.Expand();
    };
    ProbeCleanup restoreOverride{[this,previous=transportTestOverride]{transportTestOverride=previous;}};
        transportTestOverride = true;
        // Freezing future idle updates doesn't cancel a hide already scheduled
        // by playback startup. Invalidate that completion before measuring menus.
        transportAnimation.cancel();
        applyTransportTransition(transportVisibility.reset(GetTickCount64()),false);
        const auto fullPicture=[&]{return composedPictureFits(nowHost) && player.generation()==generation;};
        const auto fullClient=[&]{return playbackControlsAttached() && fullPicture();};
        for (auto until=GetTickCount64()+5000;GetTickCount64()<until && !fullClient();) {
            co_await winrt::resume_after(std::chrono::milliseconds(40)); co_await dispatcher;
        }
        observe("video-surface",fullClient(),"The presented video fits behind both attached controls.");
        constexpr std::array<const wchar_t*,6> example{
            L"Open file(s)…", L"Bookmarks", L"Increase volume", L"Fullscreen", L"Open subtitle file…", L"Playback engine"
        };
        // Hit-test the same coordinates that actually arranged the XAML labels.
        const auto menuRoot=root.XamlRoot();
        if(!menuRoot){finishSmoke(false,"The title-menu test XAML root is unavailable.");co_return;}
        const double scale=menuRoot.RasterizationScale();
        const auto menuGeometry=[&] {
            return " client width="+std::to_string(root.ActualWidth())+
                ", title width="+std::to_string(titlebarSurface.ActualWidth())+
                ", menu width="+std::to_string(titleMenuStrip.ActualWidth());
        };
        for (size_t i=0;i<example.size();++i) {
            for (auto until=GetTickCount64()+850;GetTickCount64()<until && (titleMenuOpen() || !transportOverlays.empty());) {
                co_await winrt::resume_after(std::chrono::milliseconds(16)); co_await dispatcher;
            }
            const auto head=titleHeads[i];
            const auto point=head.TransformToVisual(root).TransformPoint(
                {float(head.ActualWidth()/2),float(head.ActualHeight()/2)});
            const auto hits=mediaui::VisualTreeHelper::FindElementsInHostCoordinates(point,root).First();
            bool hit=false;
            if (hits.HasCurrent()) {
                for (auto item=hits.Current().as<xaml::DependencyObject>();item;item=mediaui::VisualTreeHelper::GetParent(item)) {
                    if (item==head) {hit=true;break;}
                }
            }
            const auto grip=dragRegion.as<xaml::FrameworkElement>();
            const auto drag=grip.TransformToVisual(root).TransformBounds({0,0,float(grip.ActualWidth()),float(grip.ActualHeight())});
            const bool inDrag=point.X>=drag.X && point.X<drag.X+drag.Width && point.Y>=drag.Y && point.Y<drag.Y+drag.Height;
            observe("menu-hit-"+std::to_string(i),playbackControlsShown() && hit && !inDrag,
                    "Hit the arranged menu at "+std::to_string(point.X)+","+std::to_string(point.Y)+menuGeometry());
            openTitleMenu(i);
            co_await winrt::resume_after(std::chrono::milliseconds(140)); co_await dispatcher;
            auto popup=titlePopups[i].get();
            bool open=popup && popup.IsOpen();
            bool populated=open && find(popup.Items(),example[i]);
            observe("open-heading-"+std::to_string(i),populated && titleMenuOpen() && !transportOverlays.empty() && fullClient(),
                "Native flyout open="+std::to_string(open)+", commands="+std::to_string(popup?popup.Items().Size():0)+
                ", transport holds="+std::to_string(transportOverlays.size()));
            dismissTitleMenus();
            co_await winrt::resume_after(std::chrono::milliseconds(140)); co_await dispatcher;
        }
        auto show = [&](TitleGroup group) { openTitleMenu(static_cast<size_t>(group)); };
        auto popupFor = [&](TitleGroup group) { return titlePopups[static_cast<size_t>(group)].get(); };
        show(TitleGroup::video);
        co_await winrt::resume_after(std::chrono::milliseconds(160)); co_await dispatcher;
        const auto openedVideoMenu = popupFor(TitleGroup::video);
        const bool startedWithMenu = openedVideoMenu && openedVideoMenu.IsOpen() && !transportOverlays.empty();
        const bool fullscreenKey = key(VK_F11);
        for (auto until = GetTickCount64() + 2000; !full && GetTickCount64() < until;) {
            co_await winrt::resume_after(std::chrono::milliseconds(35)); co_await dispatcher;
        }
        const bool enteredFullscreen = full && !titleMenuOpen() && transportOverlays.empty();
        const bool escapeKey = full && key(VK_ESCAPE);
        for (auto until = GetTickCount64() + 2000; !fullClient() && GetTickCount64() < until;) {
            co_await winrt::resume_after(std::chrono::milliseconds(35)); co_await dispatcher;
        }
        observe("f11-from-open-video-menu", startedWithMenu && fullscreenKey && enteredFullscreen &&
                escapeKey && !full && fullClient(), "F11 closes the active title menu before entering fullscreen. Escape restores the same playback session.");
        show(TitleGroup::playback);
        co_await winrt::resume_after(std::chrono::milliseconds(160)); co_await dispatcher;
        auto popup=popupFor(TitleGroup::playback);
        auto pause=popup?find(popup.Items(),L"Pause"):nullptr;
        bool paused=invoke(pause);
        for (auto until=GetTickCount64()+4000; state.status!=media::Status::paused && GetTickCount64()<until;) {
            co_await winrt::resume_after(std::chrono::milliseconds(100)); co_await dispatcher;
        }
        observe("menu-pauses-decoder",paused && state.status==media::Status::paused,"Invoked the native Pause menu item; waited for the backend.");
        dismissTitleMenus();
        co_await winrt::resume_after(std::chrono::milliseconds(130)); co_await dispatcher;
        show(TitleGroup::playback);
        co_await winrt::resume_after(std::chrono::milliseconds(140)); co_await dispatcher;
        popup=popupFor(TitleGroup::playback);
        auto bookmarkRow=popup?find(popup.Items(),L"Bookmarks").try_as<controls::MenuFlyoutSubItem>():nullptr;
        expandSubmenu(bookmarkRow);
        co_await winrt::resume_after(std::chrono::milliseconds(130)); co_await dispatcher;
        bool added=bookmarkRow && invoke(find(bookmarkRow.Items(),L"Add bookmark here"));
        co_await winrt::resume_after(std::chrono::milliseconds(120)); co_await dispatcher;
        const double saved = bookmarks.size()==1 ? bookmarks.front() : -1.;
        observe("bookmark-stores-paused-position",added && saved>=0 && std::abs(state.position-saved)<.15,
                "Saved="+std::to_string(saved)+", backend="+std::to_string(state.position));
        dismissTitleMenus();
        if (saved>=0) command({CommandId::seekTo,saved+15.,generation});
        for(auto until=GetTickCount64()+4000; saved>=0 && state.position<saved+6. && GetTickCount64()<until;) {
            co_await winrt::resume_after(std::chrono::milliseconds(100)); co_await dispatcher;
        }
        double distant=state.position;
        show(TitleGroup::playback);
        co_await winrt::resume_after(std::chrono::milliseconds(150)); co_await dispatcher;
        popup=popupFor(TitleGroup::playback);
        auto bookmarkGroup=popup?find(popup.Items(),L"Bookmarks").try_as<controls::MenuFlyoutSubItem>():nullptr;
        expandSubmenu(bookmarkGroup);
        co_await winrt::resume_after(std::chrono::milliseconds(130)); co_await dispatcher;
        bool jumped=bookmarkGroup && bookmarkGroup.Items().Size()>=5 && invoke(bookmarkGroup.Items().GetAt(2));
        for(auto until=GetTickCount64()+4000; jumped && std::abs(state.position-saved)>.2 && GetTickCount64()<until;) {
            co_await winrt::resume_after(std::chrono::milliseconds(100)); co_await dispatcher;
        }
        observe("bookmark-jumps-while-paused",jumped && distant>saved+6. && std::abs(state.position-saved)<=.2 && state.status==media::Status::paused,
            "Before jump="+std::to_string(distant)+", target="+std::to_string(saved)+", final="+std::to_string(state.position));
        dismissTitleMenus();
        co_await winrt::resume_after(std::chrono::milliseconds(150)); co_await dispatcher;
        for (int step=0;step<2;++step) {
            show(TitleGroup::view);
            co_await winrt::resume_after(std::chrono::milliseconds(140)); co_await dispatcher;
            auto view=popupFor(TitleGroup::view);
            auto target=view?find(view.Items(),L"Always on top").try_as<controls::ToggleMenuFlyoutItem>():nullptr;
            bool activated=false;
            if (target) {
                auto peer=xaml::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(target);
                if (peer) if (auto toggle=peer.GetPattern(xaml::Automation::Peers::PatternInterface::Toggle)
                        .try_as<xaml::Automation::Provider::IToggleProvider>()) {
                    toggle.Toggle(); activated=true;
                }
            }
            co_await winrt::resume_after(std::chrono::milliseconds(150)); co_await dispatcher;
            const bool topmost=(GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0;
            observe(step==0?"pin-actual-window":"unpin-actual-window",activated && topmost==(step==0),
                "Invoked="+std::to_string(activated)+", topmost HWND="+std::to_string(topmost)+
                ", saved pin="+std::to_string(windowPinned));
            dismissTitleMenus();
            co_await winrt::resume_after(std::chrono::milliseconds(130)); co_await dispatcher;
            if (step == 0) {
                const bool entered = key(VK_F11) && full;
                const bool exited = entered && key(VK_ESCAPE) && !full;
                for (auto until = GetTickCount64() + 2000; !fullClient() && GetTickCount64() < until;) {
                    co_await winrt::resume_after(std::chrono::milliseconds(35)); co_await dispatcher;
                }
                observe("pin-survives-fullscreen", topmost && entered && exited && windowIsTopmost() &&
                        fullClient(), "The floating HWND is topmost after returning from fullscreen.");
            }
        }
        auto originalSize=window.AppWindow().Size();
        window.AppWindow().Resize({int(std::lround(515*scale)),originalSize.Height});
        const double threshold=backButton.ActualWidth()+titleIdentityWidth()+menuRowWidth+64.;
        const auto narrowArranged=[&] {
            auto overflow=titleHeads.back();
            return titlebarSurface.ActualWidth()<threshold && overflow.Visibility()==xaml::Visibility::Visible &&
                overflow.IsLoaded() && overflow.ActualWidth()>0 &&
                std::all_of(titleHeads.begin(),titleHeads.end()-1,[](auto const& h){return h.Visibility()==xaml::Visibility::Collapsed;});
        };
        for (auto until=GetTickCount64()+2500; GetTickCount64()<until && !narrowArranged();) {
            co_await winrt::resume_after(std::chrono::milliseconds(50)); co_await dispatcher;
        }
        co_await winrt::resume_after(std::chrono::milliseconds(150)); co_await dispatcher;
        show(TitleGroup::overflow);
        co_await winrt::resume_after(std::chrono::milliseconds(160)); co_await dispatcher;
        auto compactPopup=popupFor(TitleGroup::overflow);
        bool complete=narrowArranged() && compactPopup && compactPopup.IsOpen() && compactPopup.Items().Size()==6 && !transportOverlays.empty();
        std::string diagnostic="strip width="+std::to_string(titlebarSurface.ActualWidth())+", threshold="+std::to_string(threshold)+
            ", menu width="+std::to_string(titleHeads.back().ActualWidth())+", holds="+std::to_string(transportOverlays.size())+
            ", header visible="+std::to_string(titleHeads.back().Visibility()==xaml::Visibility::Visible)+
            ", loaded="+std::to_string(titleHeads.back().IsLoaded())+", open="+std::to_string(compactPopup && compactPopup.IsOpen())+
            ", top rows="+std::to_string(compactPopup?compactPopup.Items().Size():0);
        if (compactPopup) {
            for (auto const& row : compactPopup.Items()) {
                if (auto sub=row.try_as<controls::MenuFlyoutSubItem>()) diagnostic+=" ["+winrt::to_string(sub.Text())+"]";
                else diagnostic+=" ["+winrt::to_string(winrt::get_class_name(row))+"]";
            }
        }
        if (complete) for (size_t i=0;i<example.size();++i) {
            auto sub=compactPopup.Items().GetAt(i).try_as<controls::MenuFlyoutSubItem>();
            bool valid=sub && sub.Text()==titleLabels[i] && find(sub.Items(),example[i]);
            diagnostic+=" / "+(sub?winrt::to_string(sub.Text()):"(not a submenu)")+"="+std::to_string(valid);
            complete=complete && valid;
        }
        observe("overflow-six-submenus",complete,diagnostic+menuGeometry());
        dismissTitleMenus();
        co_await winrt::resume_after(std::chrono::milliseconds(250)); co_await dispatcher;
        observe("overflow-dismissal",!titleMenuOpen() && transportOverlays.empty(),"Narrow flyout released its transport hold before restoring the window.");
        window.AppWindow().Resize(originalSize);
        co_await winrt::resume_after(std::chrono::milliseconds(170)); co_await dispatcher;
        {
            // Vary only this test window's typography, preserving Windows accessibility settings.
            const double initialWidth=menuRowWidth, initialFont=titleCaption.FontSize();
            auto setFont=[&](double size) {
                titleCaption.FontSize(size);
                for (size_t i=0;i<titleHeads.size();++i) {
                    titleHeads[i].FontSize(size);
                    bindTitleMenu(i);
                }
            };
            ProbeCleanup restoreFont{[&]{setFont(initialFont);}};
            setFont(initialFont*2);
            for(auto until=GetTickCount64()+1000; menuRowWidth<=initialWidth+1 && GetTickCount64()<until;) {
                co_await winrt::resume_after(std::chrono::milliseconds(16)); co_await dispatcher;
            }
            const double enlarged=menuRowWidth;
            restoreFont.run();
            for(auto until=GetTickCount64()+1000; std::abs(menuRowWidth-initialWidth)>1 && GetTickCount64()<until;) {
                co_await winrt::resume_after(std::chrono::milliseconds(16)); co_await dispatcher;
            }
            observe("title-font-reflow",enlarged>initialWidth+1 && std::abs(menuRowWidth-initialWidth)<=1 &&
                window.AppWindow().Size()==originalSize,"Menu row grew from "+std::to_string(initialWidth)+" to "+
                std::to_string(enlarged)+" DIPs and returned to "+std::to_string(menuRowWidth)+" at fixed window bounds.");
        }
        show(TitleGroup::playback);
        co_await winrt::resume_after(std::chrono::milliseconds(140)); co_await dispatcher;
        auto resumedPopup=popupFor(TitleGroup::playback);
        bool resumed=resumedPopup && invoke(find(resumedPopup.Items(),L"Play"));
        for(auto until=GetTickCount64()+5000; (state.status!=media::Status::playing || state.position<saved+.3) && GetTickCount64()<until;) {
            co_await winrt::resume_after(std::chrono::milliseconds(100)); co_await dispatcher;
        }
        observe("resumes-same-pipeline",resumed && state.status==media::Status::playing && state.position>saved+.2 && fullClient(),
            "Playing from "+std::to_string(state.position)+" on the original generation.");
        dismissTitleMenus();
        co_await winrt::resume_after(std::chrono::milliseconds(260)); co_await dispatcher;
        observe("released-flyout-holds",!titleMenuOpen() && transportOverlays.empty(),"The last dropdown released the transport.");
        auto inspectSpeeds=[&](TitleItems const& items) {
            std::vector<std::wstring> labels;
            if (auto sub=find(items,L"Speed").try_as<controls::MenuFlyoutSubItem>())
                for (auto row:sub.Items()) if(auto rate=row.try_as<controls::ToggleMenuFlyoutItem>())
                    labels.push_back(std::wstring(rate.Text())+(rate.IsChecked()?L"*":L""));
            return labels;
        };
        const std::vector<std::wstring> rates{L"0.25×",L"0.5×",L"0.75×",L"1×*",L"1.25×",L"1.5×",L"1.75×",L"2×",L"3×",L"4×"};
        auto more=moreButton.Flyout().try_as<controls::MenuFlyout>();
        if(!more){finishSmoke(false,"More controls are unavailable.");co_return;}
        populateMore(more);
        controls::MenuFlyout topRates,smallRates;
        populateTitleCommands(TitleGroup::playback,topRates.Items(),size_t(TitleGroup::playback));
        populateTitleCommands(TitleGroup::overflow,smallRates.Items(),size_t(TitleGroup::overflow));
        auto smallPlayback=find(smallRates.Items(),L"Playback").try_as<controls::MenuFlyoutSubItem>();
        observe("all-speed-menus",inspectSpeeds(more.Items())==rates && inspectSpeeds(topRates.Items())==rates &&
                smallPlayback && inspectSpeeds(smallPlayback.Items())==rates,"Both title widths and the quick menu expose ten identically checked choices.");
        auto advanced=find(more.Items(),L"Advanced controls").try_as<controls::MenuFlyoutSubItem>();
        observe("quick-controls",find(more.Items(),L"Properties") && find(more.Items(),L"Equalizer") && find(more.Items(),L"Cast to device") &&
                find(more.Items(),L"Video settings") && advanced && advanced.Items().Size()==1 &&
                find(advanced.Items(),L"Original player tools (separate window)"),"Quick controls retained; advanced contains only original player tools.");
        openTitleMenu(size_t(TitleGroup::playback));
        co_await winrt::resume_after(std::chrono::milliseconds(160)); co_await dispatcher;
        auto hoverPopup=popupFor(TitleGroup::playback);
        auto hoverSpeed=hoverPopup?find(hoverPopup.Items(),L"Speed").try_as<controls::MenuFlyoutSubItem>():nullptr;
        bool stayed=false,returned=false,left=false;
        bool cascadeLoaded=false;
        POINT inside{};
        if (hoverSpeed && hoverSpeed.Items().Size()) {
            expandSubmenu(hoverSpeed);
            const auto rate=hoverSpeed.Items().GetAt(0);
            for (auto until=GetTickCount64()+700;GetTickCount64()<until && !cascadeLoaded;) {
                co_await winrt::resume_after(std::chrono::milliseconds(30)); co_await dispatcher;
                cascadeLoaded=rate.IsLoaded() && rate.XamlRoot() && rate.ActualHeight()>0 && rate.ActualWidth()>0;
            }
            if (cascadeLoaded) {
                const auto point=rate.TransformToVisual(root).TransformPoint(
                    {float(rate.ActualWidth()/2),float(rate.ActualHeight()/2)});
                inside={std::lround(point.X*scale),std::lround(point.Y*scale)};
                cascadeLoaded=ClientToScreen(hwnd,&inside)!=FALSE;
            }
            RECT windowRect{};GetWindowRect(hwnd,&windowRect);
            POINT outside{windowRect.right+480,windowRect.bottom+480};
            auto now=GetTickCount64();
            observeTitlePointer(inside,now);
            stayed=cascadeLoaded && pointerInTitleMenus(inside) && hoverPopup.IsOpen();
            observeTitlePointer(outside,now+1);observeTitlePointer(inside,now+100);
            returned=titleOutsideSince==0 && hoverPopup.IsOpen();
            observeTitlePointer(outside,now+150);observeTitlePointer(outside,now+380);
            co_await winrt::resume_after(std::chrono::milliseconds(160)); co_await dispatcher;
            left=!titleMenuOpen() && transportOverlays.empty();
        }
        observe("hover-across-cascade-and-exit",stayed && returned && left,
                "Cascade speed row loaded="+std::to_string(cascadeLoaded)+", desktop point=("+std::to_string(inside.x)+","+std::to_string(inside.y)+"), kept open="+std::to_string(stayed)+", grace reset on return="+std::to_string(returned)+
                ", closed on exit="+std::to_string(left));
        dismissTitleMenus();
        co_await winrt::resume_after(std::chrono::milliseconds(160)); co_await dispatcher;
        // Exercise the production dispatcher timer as well as the geometry decision.
        // The ordinary cursor stays where the user left it.
        bool timerStarted=false,observedOutside=false,timerClosed=false;
        for (auto group:{TitleGroup::media,TitleGroup::video,TitleGroup::view}) {
            openTitleMenu(size_t(group),true);
            co_await winrt::resume_after(std::chrono::milliseconds(105)); co_await dispatcher;
            POINT pointer{};
            auto chosen=popupFor(group);
            timerStarted=chosen && chosen.IsOpen() && titleHoverTimer && titleHoverTimer.IsRunning();
            observedOutside=GetCursorPos(&pointer) && !pointerInTitleMenus(pointer);
            if (timerStarted && observedOutside) {
                for(auto until=GetTickCount64()+1200;titleMenuOpen() && GetTickCount64()<until;) {
                    co_await winrt::resume_after(std::chrono::milliseconds(60)); co_await dispatcher;
                }
                timerClosed=!titleMenuOpen() && !titleHoverTimer.IsRunning();
                break;
            }
            dismissTitleMenus();
            co_await winrt::resume_after(std::chrono::milliseconds(160)); co_await dispatcher;
        }
        observe("hover-timer-dismisses-without-click",timerStarted && observedOutside && timerClosed,
                "Hover timer started="+std::to_string(timerStarted)+", actual cursor outside="+std::to_string(observedOutside)+
                ", closed without click="+std::to_string(timerClosed));
        dismissTitleMenus();
        co_await winrt::resume_after(std::chrono::milliseconds(150)); co_await dispatcher;
        show(TitleGroup::video);
        co_await winrt::resume_after(std::chrono::milliseconds(550)); co_await dispatcher;
        observe("explicit-menu-stays-open",titleMenuOpen() && (!titleHoverTimer || !titleHoverTimer.IsRunning()),
                "A menu opened through the accessibility provider remains available with the mouse outside.");
        // The test fixture contains two independently encoded video streams.
        // Read back the actual splitter selection after both menu operations.
        for (int pass=0;pass<2;++pass) {
            auto source=popupFor(TitleGroup::video);
            auto videoTracks=source?find(source.Items(),L"Video track").try_as<controls::MenuFlyoutSubItem>():nullptr;
            for (auto until=GetTickCount64()+2400;videoTracks && videoTracks.Items().Size()<2 && GetTickCount64()<until;) {
                co_await winrt::resume_after(std::chrono::milliseconds(80));co_await dispatcher;
            }
            bool available=videoTracks && videoTracks.Visibility()==xaml::Visibility::Visible && videoTracks.Items().Size()>=2;
            bool invoked=false,confirmed=false;
            int target=-1;
            if (available) {
                expandSubmenu(videoTracks);
                co_await winrt::resume_after(std::chrono::milliseconds(150));co_await dispatcher;
                for (uint32_t i=0;i<videoTracks.Items().Size();++i) {
                    auto item=videoTracks.Items().GetAt(i).try_as<controls::ToggleMenuFlyoutItem>();
                    if (!item || item.IsChecked()) continue;
                    if(!navigationCatalog || i>=navigationCatalog->engine.videoTracks.size())break;
                    target=navigationCatalog->engine.videoTracks[i].id;
                    auto peer=xaml::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(item);
                    if (peer) if (auto toggle=peer.GetPattern(xaml::Automation::Peers::PatternInterface::Toggle)
                            .try_as<xaml::Automation::Provider::IToggleProvider>()) {
                        toggle.Toggle();invoked=true;
                    }
                    break;
                }
                for (auto until=GetTickCount64()+3000;invoked && !confirmed && GetTickCount64()<until;) {
                    co_await winrt::resume_after(std::chrono::milliseconds(160));co_await dispatcher;
                    auto backend=player.backend();
                    if(!backend || player.generation()!=generation)break;
                    auto receipt=backend->requestNavigation();
                    if (!receipt.valid()) break;
                    for (auto wait=GetTickCount64()+600;receipt.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready &&
                            GetTickCount64()<wait;) {co_await winrt::resume_after(std::chrono::milliseconds(30));co_await dispatcher;}
                    if (receipt.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready) continue;
                    const auto live=receipt.get();
                    confirmed=std::count_if(live.videoTracks.begin(),live.videoTracks.end(),[](const auto& e){return e.selected;})==1 &&
                        std::any_of(live.videoTracks.begin(),live.videoTracks.end(),[&](const auto& e){return e.id==target && e.selected;});
                }
            }
            const bool expectsTwo=fs::path(current).filename()==L"chapter-check.mkv";
            observe("video-track-cascade-"+std::to_string(pass),available ? invoked && confirmed && !modalDepth : !expectsTwo,
                "Visible choices="+std::to_string(videoTracks?videoTracks.Items().Size():0)+", requested ID="+
                std::to_string(target)+", selected in decoder="+std::to_string(confirmed));
            dismissTitleMenus();
            co_await winrt::resume_after(std::chrono::milliseconds(150));co_await dispatcher;
            if (!pass) {show(TitleGroup::video);co_await winrt::resume_after(std::chrono::milliseconds(250));co_await dispatcher;}
        }
        dismissTitleMenus();
        co_await winrt::resume_after(std::chrono::milliseconds(150)); co_await dispatcher;
        for (const auto& route:std::array<std::pair<int,const wchar_t*>,6>{{
                {-1,L"Properties"},{int(TitleGroup::media),L"Media properties"},
                {int(TitleGroup::playback),L"Go to time…"},{int(TitleGroup::playback),L"Chapter…"},
                {int(TitleGroup::audio),L"Synchronization…"},
                {int(TitleGroup::playback),L"Title…"}}}) {
            const auto group=route.first;
            const std::wstring label=route.second;
            if (label==L"Title…") {
                constexpr auto variable=L"MEDIA_PLAYER_TEST_DVD";
                const auto size=GetEnvironmentVariableW(variable,nullptr,0);
                if (!size) continue;
                std::wstring folder(size,L'\0');
                const auto copied=GetEnvironmentVariableW(variable,folder.data(),size);
                if (!copied || copied>=size) {finishSmoke(false,"Invalid DVD test folder.");co_return;}
                folder.resize(copied);
                openDiscFolder(weak_from_this(),folder,generation);
                for (auto until=GetTickCount64()+7000; GetTickCount64()<until &&
                     (player.generation()==generation || !current.starts_with(L"dvd:///") || !skipReady());) {
                    co_await winrt::resume_after(std::chrono::milliseconds(100)); co_await dispatcher;
                }
                if (player.generation()==generation || !current.starts_with(L"dvd:///") || !skipReady()) {
                    finishSmoke(false,"The authored DVD did not open through the player.");co_return;
                }
                generation=player.generation();
                openTitleMenu(size_t(TitleGroup::playback));
                for (auto until=GetTickCount64()+5000;GetTickCount64()<until &&
                    (!navigationCatalog || navigationCatalog->engine.titles.size()<2);) {
                    co_await winrt::resume_after(std::chrono::milliseconds(100)); co_await dispatcher;
                }
                if (!navigationCatalog || navigationCatalog->engine.titles.size()<2) {
                    finishSmoke(false,"The DVD did not publish its title choices.");co_return;
                }
                const auto& choices=navigationCatalog->engine;
                auto feature=std::find_if(choices.titles.begin(),choices.titles.end(),
                    [&](const auto& title){return title.id>=0 && title.id!=choices.interactiveMenu;});
                if (feature==choices.titles.end() || !player.backend() || !player.backend()->selectNavigation(
                        media::NavigationKind::title,feature->id,choices.title)) {
                    finishSmoke(false,"The DVD did not accept its first feature title.");co_return;
                }
                dismissTitleMenus();
                for (auto until=GetTickCount64()+5000;GetTickCount64()<until &&
                    (state.status!=media::Status::playing || state.duration<10 || state.position<.2);) {
                    co_await winrt::resume_after(std::chrono::milliseconds(100)); co_await dispatcher;
                }
            }
            if(group<0) more.ShowAt(moreButton); else openTitleMenu(size_t(group));
            co_await winrt::resume_after(std::chrono::milliseconds(180)); co_await dispatcher;
            auto source=group<0?more:titlePopups[size_t(group)].get();
            auto item=source?find(source.Items(),label):nullptr;
            for(auto until=GetTickCount64()+1500;item && (!item.IsEnabled() || item.Visibility()!=xaml::Visibility::Visible) && GetTickCount64()<until;) {
                co_await winrt::resume_after(std::chrono::milliseconds(80)); co_await dispatcher;
            }
            if (!item || !item.IsEnabled() || item.Visibility()!=xaml::Visibility::Visible) {
                const bool optional=label==L"Chapter…" || label==L"Synchronization…";
                observe("availability-"+winrt::to_string(label),optional,"This engine/fixture does not expose this choice.");
                if(source)source.Hide();
                co_await winrt::resume_after(std::chrono::milliseconds(150)); co_await dispatcher;
                continue;
            }
            bool dispatched=invoke(item);
            controls::ContentDialog dialog{nullptr};
            for(auto until=GetTickCount64()+4000;!dialog && GetTickCount64()<until;) {
                co_await winrt::resume_after(std::chrono::milliseconds(80)); co_await dispatcher;
                auto d=activePlaybackDialog.get();
                if (d && d.IsLoaded() && d.XamlRoot() && ((d.XamlRoot()==root.XamlRoot())==pictureInXaml)) dialog=d;
            }
            auto before=state.position;
            co_await winrt::resume_after(std::chrono::milliseconds(850)); co_await dispatcher;
            const auto after=state.position;
            const bool fullSurface=fullPicture();
            const bool pictureVisible=pictureInXaml && composed && composed->panel().IsLoaded() &&
                nowHost.Visibility()==xaml::Visibility::Visible;
            const bool playing=state.status==media::Status::playing;
            auto dialogRoot=dialog && dialog.IsLoaded()?dialog.XamlRoot():nullptr;
            auto card=dialogRoot?playbackDialogCard(dialog):nullptr;
            const auto area=dialogRoot?dialogRoot.Size():winrt::Windows::Foundation::Size{};
            auto content=dialogRoot?dialogRoot.Content().try_as<xaml::UIElement>():nullptr;
            auto origin=card && content ? card.TransformToVisual(content).TransformPoint({0,0}) : winrt::Windows::Foundation::Point{};
            auto stroke=card ? card.BorderThickness() : xaml::Thickness{};
            const bool insideRoot=card && card.ActualWidth()>0 && card.ActualHeight()>0 &&
                origin.X>=-1 && origin.Y>=-1 && origin.X+card.ActualWidth()<=area.Width+1 &&
                origin.Y+card.ActualHeight()<=area.Height+1;
            const bool fillsOwnedWindow=card && std::abs(origin.X)<=1 && std::abs(origin.Y)<=1 &&
                std::abs(card.ActualWidth()-area.Width)<=1. && std::abs(card.ActualHeight()-area.Height)<=1. &&
                !stroke.Left && !stroke.Top && !stroke.Right && !stroke.Bottom;
            const bool correctSurface=dialogRoot && (pictureInXaml ? dialogRoot==root.XamlRoot() && insideRoot
                                                                    : dialogRoot!=root.XamlRoot() && fillsOwnedWindow);
            observe("single-surface-"+winrt::to_string(label),correctSurface,
                "Client "+std::to_string(area.Width)+" x "+std::to_string(area.Height)+", stock dialog "+
                std::to_string(card?card.ActualWidth():0)+" x "+std::to_string(card?card.ActualHeight():0));
            bool live=dialog && dispatched && fullSurface && pictureVisible && playing && after>before+.1;
            std::function<controls::Button(xaml::DependencyObject const&)> findClose;
            findClose=[&](auto const& parent)->controls::Button {
                if(auto button=parent.template try_as<controls::Button>();button && button.Visibility()==xaml::Visibility::Visible &&
                    button.IsEnabled() && button.ActualWidth()>0 && (button.Name()==L"CloseButton" || button.Content().template try_as<hstring>().value_or(L"")==L"Cancel"))return button;
                for(int i=0;i<mediaui::VisualTreeHelper::GetChildrenCount(parent);++i)
                    if(auto button=findClose(mediaui::VisualTreeHelper::GetChild(parent,i)))return button;
                return nullptr;
            };
            auto button=dialog?findClose(dialog):nullptr;
            bool buttonInvoked=false;
            if(button) if(auto peer=xaml::Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(button))
                if(auto provider=peer.GetPattern(xaml::Automation::Peers::PatternInterface::Invoke).try_as<xaml::Automation::Provider::IInvokeProvider>()){
                    provider.Invoke();buttonInvoked=true;
                }
            for(auto until=GetTickCount64()+1500;modalDepth && buttonInvoked && GetTickCount64()<until;) {
                co_await winrt::resume_after(std::chrono::milliseconds(60)); co_await dispatcher;
            }
            observe("dialog-"+winrt::to_string(label),live && buttonInvoked && !modalDepth && IsWindowEnabled(hwnd),
                    "Dispatched="+std::to_string(dispatched)+", loaded dialog in expected root="+std::to_string(bool(dialog))+
                    ", full picture="+std::to_string(fullSurface)+", video visible="+std::to_string(pictureVisible)+
                    ", playing="+std::to_string(playing)+", clock delta="+std::to_string(after-before)+
                    ", button invoked="+std::to_string(buttonInvoked)+", owner enabled="+std::to_string(IsWindowEnabled(hwnd)));
            if(auto d=activePlaybackDialog.get())d.Hide();
            if(source)source.Hide();
            dismissTitleMenus();
            co_await winrt::resume_after(std::chrono::milliseconds(200)); co_await dispatcher;
        }
        show(TitleGroup::view);
        co_await winrt::resume_after(std::chrono::milliseconds(160)); co_await dispatcher;
        auto view=popupFor(TitleGroup::view);
        const bool settings=view && invoke(find(view.Items(),L"Settings"));
        for (auto until=GetTickCount64()+1800;GetTickCount64()<until && page!=L"settings";) {
            co_await winrt::resume_after(std::chrono::milliseconds(40)); co_await dispatcher;
        }
        observe("view-settings-route",settings && page==L"settings" && !videoPage && player.generation()==generation,
                "Invoking Settings opens the library settings page on the same playback generation.");
        auto same=player.generation();
        showPage(L"home");
        co_await winrt::resume_after(std::chrono::milliseconds(300)); co_await dispatcher;
        openTitleMenu(size_t(TitleGroup::media));
        observe("home-has-no-title-menus",titleMenuStrip.Visibility()==xaml::Visibility::Collapsed && !titleMenuOpen() &&
                    same==player.generation() && !videoPage,"Library playback keeps the identity strip and the original media session.");
        openNowPlaying();
        co_await winrt::resume_after(std::chrono::milliseconds(300)); co_await dispatcher;
        observe("playback-restores-title",titleMenuStrip.Visibility()==xaml::Visibility::Visible && videoPage && same==player.generation(),
                "Returning to playback restores the six headings.");
        finishSmoke(std::all_of(smokeChecks.begin(),smokeChecks.end(),[](auto const& row){return row.pass;}),
                    "Test build exercised the normal menu callbacks and the selected backend.");
    } catch (winrt::hresult_error const& e) {
        finishSmoke(false, "Title menu driver HRESULT "+std::to_string(e.code().value)+" "+winrt::to_string(e.message()));
    } catch (std::exception const& e) { finishSmoke(false,e.what()); }
      catch(...) { finishSmoke(false,"Unexpected title-menu probe failure."); }
}

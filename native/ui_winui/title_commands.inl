// Members of Ui. The title strip moves intact between the library grid and
// the windowed playback popup, so both views share these menu instances.
enum class TitleGroup : size_t { media, playback, audio, video, subtitle, view, overflow };
using TitleItems = winrt::Windows::Foundation::Collections::IVector<controls::MenuFlyoutItemBase>;
static constexpr std::array<const wchar_t*,7> titleLabels{
    L"Media", L"Playback", L"Audio", L"Video", L"Subtitle", L"View", L"…"
};
std::array<controls::MenuBarItem,7> titleHeads{nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr};
std::array<winrt::weak_ref<controls::MenuFlyout>,7> titlePopups{};
std::array<winrt::event_token,7> titleOpening{},titleOpened{};
std::optional<size_t> hoveredTitle;
std::vector<double> bookmarks;
controls::StackPanel titleMenuStrip{nullptr};
winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer titleHoverTimer{nullptr};
ULONGLONG titleOutsideSince{};
std::array<std::vector<winrt::weak_ref<controls::MenuFlyoutPresenter>>,7> titlePresenters;
double menuRowWidth{}, menuRasterScale{}, menuTextScale{};
winrt::Windows::UI::ViewManagement::UISettings titleSettings{nullptr};
winrt::event_token titleScaleChanged{};
bool windowPinned{};

winrt::Microsoft::UI::Windowing::OverlappedPresenter overlappedPresenter() const {
    const auto app = window && !closing && !closePending ? window.AppWindow() : nullptr;
    return app ? app.Presenter().try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>() : nullptr;
}

bool windowIsTopmost() const noexcept {
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

void setWindowPin(bool pinned) {
    const auto presenter = overlappedPresenter();
    if (!presenter) return;
    if (presenter.IsAlwaysOnTop() != pinned) presenter.IsAlwaysOnTop(pinned);
    // A restored presenter can update its property without updating the HWND.
    if (windowIsTopmost() != pinned)
        winrt::check_bool(SetWindowPos(hwnd, pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER));
    windowPinned = windowIsTopmost();
}

void restoreWindowPin() {
    setWindowPin(windowPinned);
}

bool keyboardOnTitleMenu(winrt::Windows::Foundation::IInspectable const& focus) const {
    auto control=focus.try_as<controls::Control>();
    if (!control || control.FocusState()!=xaml::FocusState::Keyboard) return false;
    for (auto element=control.as<xaml::DependencyObject>(); element; element=mediaui::VisualTreeHelper::GetParent(element))
        if (element.try_as<controls::MenuBarItem>()) return true;
    return false;
}

void stopTitleHover() {
    if (titleHoverTimer) titleHoverTimer.Stop();
    titleOutsideSince=0;
    hoveredTitle.reset();
}

void dismissTitleMenus() {
    stopTitleHover();
    for (const auto& ref:titlePopups)
        if (auto popup=ref.get(); popup && popup.IsOpen()) popup.Hide();
}

bool titleMenuOpen() const {
    return std::any_of(titlePopups.begin(), titlePopups.end(), [](auto const& ref) {
        auto popup=ref.get(); return popup && popup.IsOpen();
    });
}

// Compare the desktop pointer and every presenter in the same XAML-root
// coordinate space. Cascades can extend beyond the owner's client rectangle.
bool pointerInTitleMenus(POINT point) const {
    if (!root.XamlRoot() || !ScreenToClient(hwnd,&point)) return false;
    const auto scale=root.XamlRoot().RasterizationScale();
    if (!std::isfinite(scale) || scale<=0) return false;
    const auto x=point.x/scale, y=point.y/scale;
    auto contains=[&](xaml::FrameworkElement const& element) {
        if (!element || !element.IsLoaded() || element.ActualWidth()<=0 ||
            element.Visibility()!=xaml::Visibility::Visible) return false;
        const auto r=element.TransformToVisual(root).TransformBounds(
            {0,0,float(element.ActualWidth()),float(element.ActualHeight())});
        return x>=r.X && x<r.X+r.Width && y>=r.Y && y<r.Y+r.Height;
    };
    for (const auto& head:titleHeads)
        if (contains(head)) return true;
    for (size_t i=0;i<titlePresenters.size();++i) {
        auto popup=titlePopups[i].get();
        if (!popup || !popup.IsOpen()) continue;
        for (const auto& weak:titlePresenters[i])
            if (auto presenter=weak.get(); presenter && contains(presenter)) return true;
    }
    return false;
}

void observeTitlePointer(POINT point,ULONGLONG now) {
    if (pointerInTitleMenus(point)) { titleOutsideSince=0; return; }
    if (!titleOutsideSince) titleOutsideSince=now;
    else if (now-titleOutsideSince>=180) dismissTitleMenus();
}

void watchTitlePresenters(size_t i,TitleItems const& rows) {
    for (const auto& row:rows) {
        auto weak=weak_from_this();
        row.Loaded([weak,i](auto const& sender,auto const&) {
            auto ui=weak.lock();
            if (!ui) return;
            for (auto node=mediaui::VisualTreeHelper::GetParent(sender.template as<xaml::DependencyObject>()); node;
                 node=mediaui::VisualTreeHelper::GetParent(node)) {
                auto presenter=node.template try_as<controls::MenuFlyoutPresenter>();
                if (!presenter) continue;
                auto& saved=ui->titlePresenters[i];
                std::erase_if(saved,[](auto const& ref){auto p=ref.get();return !p || !p.IsLoaded();});
                if (std::none_of(saved.begin(),saved.end(),[&](auto const& r){return r.get()==presenter;})) {
                    saved.push_back(winrt::make_weak(presenter));
                }
                break;
            }
        });
        // Click and accessibility can both open a heading. Actual mouse movement
        // inside its rows changes it to hover navigation, including nested menus.
        row.PointerMoved([weak](auto const&,xaml::Input::PointerRoutedEventArgs const& e) {
            if (e.Pointer().PointerDeviceType()==winrt::Microsoft::UI::Input::PointerDeviceType::Mouse &&
                !e.Pointer().IsInContact()) if (auto ui=weak.lock()) ui->trackTitleHover();
        });
        row.PreviewKeyDown([weak](auto const&,xaml::Input::KeyRoutedEventArgs const& args) {
            if (auto ui = weak.lock()) {
                ui->stopTitleHover();
                if (unsigned(args.Key()) == VK_F11 && ui->key(VK_F11, nullptr, args.KeyStatus().WasKeyDown))
                    args.Handled(true);
            }
        });
        if (auto sub=row.try_as<controls::MenuFlyoutSubItem>();sub && sub!=videoTrackGroups[0].menu && sub!=videoTrackGroups[1].menu) watchTitlePresenters(i,sub.Items());
    }
}

void trackTitleHover() {
    titleOutsideSince=0;
    if (!titleHoverTimer) {
        titleHoverTimer=root.DispatcherQueue().CreateTimer();
        titleHoverTimer.Interval(std::chrono::milliseconds(75));
        titleHoverTimer.Tick([weak=weak_from_this()](auto const& timer,auto const&) {
            auto ui=weak.lock();
            if (!ui || ui->closing || !ui->videoPage || !ui->titleMenuOpen()) { timer.Stop(); return; }
            POINT point{};
            if (!GetCursorPos(&point)) return;
            try {
                ui->observeTitlePointer(point,GetTickCount64());
            } catch (winrt::hresult_error const&) { ui->dismissTitleMenus(); }
        });
    }
    if (!titleHoverTimer.IsRunning()) titleHoverTimer.Start();
}

double titleIdentityWidth() {
    // The caption and its containing panel can be temporarily disconnected
    // during a popup close/open. Keep the last measured width through that gap.
    const double measured=titleIdentity.ActualWidth();
    if (measured>0.) lastTitleIdentityWidth=measured;
    return lastTitleIdentityWidth;
}

void fitTitleMenus(double width, bool acceptedClient = false) {
    if (closing || closePending || !titleSettings || !titleMenuStrip || !titleHeads.back() || !titleIdentity || !backButton) return;
    const bool playback = videoPage && !compact;
    titleMenuStrip.Visibility(playback ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    if (!playback) { dismissTitleMenus(); return; }
    if (!std::isfinite(width) || width<=0 || !root.XamlRoot()) return;
    const auto raster=root.XamlRoot().RasterizationScale();
    if (!std::isfinite(raster) || raster<=0.) return;
    // Grid padding reserves native caption inputs without shortening its background.
    const auto padding=titlebarSurface.Padding();
    const double viewport=root.XamlRoot().Size().Width;
    if (!acceptedClient && viewport>0.) width=std::min(width,viewport);
    width-=padding.Left+padding.Right;
    const auto textScale=titleSettings.TextScaleFactor();
    if (menuRowWidth==0 || raster!=menuRasterScale || textScale!=menuTextScale) {
        menuRowWidth=0;
        for (size_t i=0;i<size_t(TitleGroup::overflow);++i) {
            auto label=text(titleLabels[i],titleCaption.FontSize());
            label.FontFamily(titleCaption.FontFamily()); label.FontWeight(titleCaption.FontWeight());
            label.Measure({1000,100});
            menuRowWidth+=std::ceil(label.DesiredSize().Width)+20.;
        }
        menuRasterScale=raster;
        menuTextScale=textScale;
    }
    const double identityWidth=titleIdentityWidth();
    const double backWidth=backButton.ActualWidth();
    const double available=width-backWidth-identityWidth;
    // Allow room for the divider and a useful section of the native drag bar.
    const bool single=identityWidth<=0. || backWidth<=0. || available < menuRowWidth + 64.;
    for (size_t i=0;i<titleHeads.size();++i) {
        auto visible=(i==size_t(TitleGroup::overflow))==single;
        auto value=visible?xaml::Visibility::Visible:xaml::Visibility::Collapsed;
        if (titleHeads[i].Visibility()==value) continue;
        if (!visible) if (auto popup=titlePopups[i].get();popup && popup.IsOpen()) popup.Hide();
        titleHeads[i].Visibility(value);
    }
}

void bindTitleMenu(size_t i) {
    auto head=titleHeads[i];
    head.ApplyTemplate();
    // WinUI's MenuBarItem exposes its native flyout through the template's
    // ContentButton. Keep its keyboard, pointer switching and UIA behavior.
    auto tree=mediaui::VisualTreeHelper::GetChildrenCount(head)?
        mediaui::VisualTreeHelper::GetChild(head,0).try_as<xaml::FrameworkElement>():nullptr;
    auto button=tree?tree.FindName(L"ContentButton").try_as<controls::Button>():nullptr;
    if (!button) return;
    button.FontFamily(titleCaption.FontFamily());
    button.FontSize(titleCaption.FontSize());
    button.FontWeight(titleCaption.FontWeight());
    button.MinWidth(0); button.MinHeight(0); button.Padding({9,0,9,0});
    auto popup=button.ContextFlyout().try_as<controls::MenuFlyout>();
    auto previous=titlePopups[i].get();
    if (!popup || previous==popup) return;
    if (previous) {
        previous.Opening(titleOpening[i]);
        previous.Opened(titleOpened[i]);
        if (previous.IsOpen()) previous.Hide();
    }
    titlePopups[i]=winrt::make_weak(popup);
    watchTransportPopup(popup);
    titleOpened[i]=popup.Opened([owner=weak_from_this(),i](auto const&,auto const&) {
        if (auto ui=owner.lock(); ui && ui->hoveredTitle==i) {
            ui->hoveredTitle.reset();
            ui->trackTitleHover();
        }
    });
    titleOpening[i]=popup.Opening([owner=weak_from_this(),i](auto const& sender,auto const&) {
        auto ui=owner.lock();
        if (!ui || !ui->videoPage || ui->compact || ui->closing || ui->closePending || ui->modalDepth) {
            sender.template as<controls::MenuFlyout>().Hide();
            return;
        }
        // MenuBarItem copies the seed into its native flyout on templating.
        // Build the displayed collection once, including after a template change.
        auto rows=sender.template as<controls::MenuFlyout>().Items();
        rows.Clear();
        ui->populateTitleCommands(static_cast<TitleGroup>(i),rows,i);
        ui->titlePresenters[i].clear();
        ui->watchTitlePresenters(i,rows);
    });
}

void openTitleMenu(size_t i,bool fromHover=false) {
    if (!videoPage || compact || closing || closePending || modalDepth || !titleHeads[i].IsLoaded() || titleHeads[i].Visibility()!=xaml::Visibility::Visible) return;
    // A keyboard or automation expansion takes over from hover mode,
    // including when the target is already open and the pointer is elsewhere.
    if (!fromHover) stopTitleHover();
    bindTitleMenu(i);
    auto popup=titlePopups[i].get();
    if (!popup) return;
    if (popup.IsOpen()) {
        if (fromHover) trackTitleHover();
        return;
    }
    initialHomeFocusPending = false;
    for (size_t j=0;j<titlePopups.size();++j)
        if (j!=i) if (auto previous=titlePopups[j].get();previous && previous.IsOpen()) previous.Hide();
    hoveredTitle=fromHover ? std::optional<size_t>(i) : std::nullopt;
    auto peer=xaml::Automation::Peers::MenuBarItemAutomationPeer(titleHeads[i]);
    if (auto provider=peer.GetPattern(xaml::Automation::Peers::PatternInterface::ExpandCollapse)
            .try_as<xaml::Automation::Provider::IExpandCollapseProvider>())
        provider.Expand();
}

void buildTitleMenus() {
    titleSettings=winrt::Windows::UI::ViewManagement::UISettings();
    auto tools = titleMenuStrip = controls::StackPanel{};
    tools.Visibility(xaml::Visibility::Collapsed);
    tools.Orientation(controls::Orientation::Horizontal);
    tools.VerticalAlignment(xaml::VerticalAlignment::Center);
    auto divider=xaml::Markup::XamlReader::Load(
        LR"(<Border xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" Width="1" Height="16" Margin="10,0,7,0" Background="{ThemeResource DividerStrokeColorDefaultBrush}" IsHitTestVisible="False"/>)").as<controls::Border>();
    tools.Children().Append(divider);
    controls::MenuBar bar;
    bar.MinHeight(0); bar.Height(28); bar.Background(brush(0,0,0,0));
    auto weak=weak_from_this();
    constexpr std::array<const wchar_t*,7> keys{L"M",L"P",L"A",L"V",L"S",L"W",L"R"};
    for (size_t i=0;i<titleHeads.size();++i) {
        auto head=titleHeads[i]=controls::MenuBarItem();
        head.Title(titleLabels[i]); head.AccessKey(keys[i]);
        head.Margin({1,0,1,0}); head.MinHeight(0); head.Height(28);
        head.FontFamily(titleCaption.FontFamily()); head.FontWeight(titleCaption.FontWeight()); head.FontSize(titleCaption.FontSize());
        xaml::Automation::AutomationProperties::SetName(head,i==6?L"Player menus":titleLabels[i]);
        // WinUI opens a MenuBarItem only if Items already has an entry. Opening
        // replaces this seed with the current engine and queue commands.
        head.Items().Append(controls::MenuFlyoutSeparator());
        if (i==6) head.Visibility(xaml::Visibility::Collapsed);
        head.Loaded([weak,i](auto const&,auto const&){if(auto ui=weak.lock()) ui->bindTitleMenu(i);});
        head.PointerEntered([weak,i](auto const&,xaml::Input::PointerRoutedEventArgs const& e) {
            if (e.Pointer().PointerDeviceType()==winrt::Microsoft::UI::Input::PointerDeviceType::Mouse &&
                !e.Pointer().IsInContact()) if(auto ui=weak.lock()) ui->openTitleMenu(i,true);
        });
        head.AddHandler(xaml::UIElement::PointerPressedEvent(),winrt::box_value(xaml::Input::PointerEventHandler(
            [weak,i](auto const&,xaml::Input::PointerRoutedEventArgs const& e) {
                if (e.Pointer().PointerDeviceType()==winrt::Microsoft::UI::Input::PointerDeviceType::Mouse)
                    if (auto ui=weak.lock()) {ui->hoveredTitle=i;ui->trackTitleHover();}
            })),true);
        head.PreviewKeyDown([weak](auto const&,auto const&){ if (auto ui=weak.lock()) ui->stopTitleHover(); });
        bar.Items().Append(head);
    }
    tools.Children().Append(bar);
    controls::Grid::SetColumn(tools,2);
    titlebarSurface.Children().Append(tools);
    titlebarSurface.SizeChanged([weak](auto const&,auto const& args) {
        if (auto ui=weak.lock()) ui->fitTitleMenus(args.NewSize().Width);
    });
    // The native caption can keep its width while the user's text size changes.
    // UISettings delivers the notification outside the XAML layout lifecycle.
    titleScaleChanged=titleSettings.TextScaleFactorChanged([weak,queue=root.DispatcherQueue()](auto const&,auto const&) {
        queue.TryEnqueue([weak] {
            if (auto ui=weak.lock(); ui && !ui->closing && !ui->closePending) {
                ui->menuRowWidth=0;
                ui->fitTitleMenus(ui->titlebarSurface.ActualWidth());
            }
        });
    });
    titleIdentity.SizeChanged([weak](auto const&,auto const&) {
        if (auto ui=weak.lock()) {
            ui->menuRowWidth=0;
            ui->fitTitleMenus(ui->titlebarSurface.ActualWidth());
        }
    });
}

controls::MenuFlyoutSubItem titleBookmarks(std::uint64_t generation) {
    controls::MenuFlyoutSubItem group; group.Text(L"Bookmarks");
    const auto position=commandContext().position;
    auto add=menu(L"Add bookmark here",[generation](Ui& ui) {
        const double seconds=ui.commandContext().position;
        if (!ui.canGoToTime(generation) || !std::isfinite(seconds) || seconds<0 || seconds>ui.state.duration || ui.bookmarks.size()>=32) return;
        const auto duplicate=std::any_of(ui.bookmarks.begin(),ui.bookmarks.end(),[seconds](double saved){return std::abs(saved-seconds)<.05;});
        if (!duplicate) ui.bookmarks.insert(std::lower_bound(ui.bookmarks.begin(),ui.bookmarks.end(),seconds),seconds);
    });
    group.IsEnabled(canGoToTime(generation));
    add.IsEnabled(bookmarks.size()<32 && std::isfinite(position) && position>=0 && position<=state.duration);
    group.Items().Append(add);
    if (!bookmarks.empty()) {
        group.Items().Append(controls::MenuFlyoutSeparator());
        for (double seconds:bookmarks) {
            group.Items().Append(menu(media::presentation::frameClockText(seconds),[generation,seconds](Ui& ui){
                if (ui.canGoToTime(generation) && seconds <= ui.state.duration)
                    ui.command({CommandId::seekTo,seconds,generation});
            }));
        }
        group.Items().Append(controls::MenuFlyoutSeparator());
        group.Items().Append(menu(L"Clear bookmarks for this item",[generation](Ui& ui){
            if(ui.player.generation()==generation)ui.bookmarks.clear();
        }));
    }
    return group;
}

controls::MenuFlyoutItem subtitleFileItem(std::uint64_t generation) {
    auto entry=menu(L"Open subtitle file…",[generation](Ui& ui) {
        if (ui.player.generation()!=generation) return;
        const auto files=ui.withModalPicker([&]{return pickFiles(ui.hwnd,false,true);});
        if (files.empty() || ui.player.generation()!=generation || ui.closing || ui.closePending) return;
        if (auto b=ui.player.backend();b && b->capabilities().externalSubtitles && !b->addSubtitle(files.front()))
            ui.notify(L"The subtitle could not be loaded.");
    });
    auto b=player.backend();
    entry.IsEnabled(b && b->capabilities().externalSubtitles && !closing && !closePending);
    return entry;
}

void populateTitleCommands(TitleGroup group,TitleItems const& rows,size_t heading) {
    const auto generation=player.generation();
    const auto b=state.status==media::Status::error?nullptr:player.backend();
    const auto caps=b?b->capabilities():media::Capabilities{};
    const auto add=[&](const wchar_t* label,std::function<void(Ui&)> fn,bool enabled=true) {
        auto item=menu(label,std::move(fn)); item.IsEnabled(enabled);rows.Append(item);return item;
    };
    const auto commandRow=[&](const wchar_t* label,CommandId id,std::optional<double> value={}) {
        media::commands::Request request{id,value,generation};
        return add(label,[request](Ui& ui){ui.command(request);},bool(media::commands::resolve(request,commandContext())));
    };
    const auto separator=[&]{rows.Append(controls::MenuFlyoutSeparator());};
    switch (group) {
    case TitleGroup::media: {
        add(L"Open file(s)…",[](Ui& ui){ui.chooseOpen();}).KeyboardAcceleratorTextOverride(L"Ctrl+O");
        add(L"Open folder…",[](Ui& ui){ui.openFolder();});
        add(L"Open network stream…",[](Ui& ui){ui.openUrl();}).KeyboardAcceleratorTextOverride(L"Ctrl+U");
        add(L"Open DVD folder…",[](Ui& ui){ui.chooseDvdFolder();},store.backend==L"vlc");
        controls::MenuFlyoutSubItem recent; recent.Text(L"Open recent media");
        if (store.rememberRecent) for(const auto& path:store.recent) {
            recent.Items().Append(menu(mediaCaption(path),[path](Ui& ui){if(ui.store.rememberRecent)ui.open(path);}));
            if (recent.Items().Size()==20) break;
        }
        recent.IsEnabled(recent.Items().Size()>0);rows.Append(recent); separator();
        add(L"Save queue as playlist…",[](Ui& ui){ui.savePlaylist();},!store.queue.empty());
        add(L"Media properties",[generation](Ui& ui){
            if (ui.player.generation()==generation && !ui.current.empty()) ui.showProperties(generation);
        },!current.empty());
        separator(); add(L"Exit",[](Ui& ui){PostMessageW(ui.hwnd,WM_CLOSE,0,0);});break;
    }
    case TitleGroup::playback: {
        commandRow(state.status==media::Status::playing?L"Pause":L"Play",CommandId::playPause);
        commandRow(L"Stop",CommandId::stop);commandRow(L"Previous",CommandId::previous);commandRow(L"Next",CommandId::next);
        separator();
        commandRow(L"Back 10 seconds",CommandId::back10);commandRow(L"Forward 30 seconds",CommandId::forward30);
        add(L"Go to time…",[generation](Ui& ui){ui.showGoToTime(generation);},canGoToTime(generation)).KeyboardAcceleratorTextOverride(L"Ctrl+G");
        add(L"Next frame",[generation](Ui& ui){if(ui.player.generation()==generation)ui.stepFrame();},
            caps.frameStep && currentIsVideo && skipReady()).KeyboardAcceleratorTextOverride(L"E");
        rows.Append(playbackSpeeds(generation));
        rows.Append(titleBookmarks(generation));
        auto repeat=abMenu(generation);
        repeat.IsEnabled(skipReady() || abRepeat.hasA());
        rows.Append(repeat);
        appendNavigation(rows, false, true,heading);
        for (const int direction : {-1, 1}) {
            add(direction < 0 ? L"Previous chapter" : L"Next chapter", [generation,direction](Ui& ui) {
                if (ui.player.generation()!=generation) return;
                if (auto backend=ui.player.backend(); backend && backend->capabilities().chapters) {
                    ui.cancelAbRestart();
                    backend->chapter(direction);
                }
            },caps.chapters && skipReady());
        }
        separator();
        commandRow(shuffle ? L"Shuffle off" : L"Shuffle on", CommandId::toggleShuffle);
        commandRow(L"Cycle repeat mode", CommandId::cycleRepeat);
        break;
    }
    case TitleGroup::audio:
        rows.Append(trackMenu(true,generation));
        add(L"Equalizer…",[generation](Ui& ui){runEqualizerDialog(ui.weak_from_this(),generation);},canShowEqualizer(generation));
        add(L"Synchronization…",[generation](Ui& ui){ui.showSynchronization(generation);},caps.timingDelays && skipReady() && !compact);
        separator();commandRow(L"Increase volume",CommandId::changeVolume,10.);commandRow(L"Decrease volume",CommandId::changeVolume,-10.);
        commandRow(commandContext().muted?L"Unmute":L"Mute",CommandId::toggleMute);break;
    case TitleGroup::video:
        appendNavigation(rows,true,false,heading);
        add(full?L"Exit fullscreen":L"Fullscreen",[](Ui& ui){ui.toggleFull();}).KeyboardAcceleratorTextOverride(L"F11");
        add(L"Save video snapshot…",[generation](Ui& ui){if(ui.player.generation()==generation)ui.snapshot();},caps.videoSnapshot && currentIsVideo && skipReady());
        add(L"Renderer settings…",[generation](Ui& ui){
            if(ui.player.generation()==generation)if(auto currentBackend=ui.player.backend())currentBackend->settings(ui.hwnd);
        },caps.nativeSettings);
        break;
    case TitleGroup::subtitle:
        rows.Append(subtitleFileItem(generation));rows.Append(trackMenu(false,generation));
        add(L"Synchronization…",[generation](Ui& ui){ui.showSynchronization(generation);},caps.timingDelays && skipReady() && !compact);break;
    case TitleGroup::view: {
        add(L"Play queue",[](Ui& ui){
            for (auto item:ui.nav.MenuItems()) {
                auto n=item.try_as<controls::NavigationViewItem>();
                if (n && n.Tag() && winrt::unbox_value<hstring>(n.Tag())==L"queue") {
                    ui.nav.SelectedItem(n);
                    if (ui.page!=L"queue") ui.showPage(L"queue");
                    break;
                }
            }
        });
        add(L"Now playing",[](Ui& ui){ui.openNowPlaying();},!current.empty());
        add(compact?L"Exit mini player":L"Mini player",[](Ui& ui){ui.setCompact(!ui.compact);},!current.empty());
        auto presenter=overlappedPresenter();
        controls::ToggleMenuFlyoutItem pinned; pinned.Text(L"Always on top");pinned.IsEnabled(bool(presenter));
        pinned.IsChecked(presenter && windowIsTopmost());
        pinned.Click(action([](Ui& ui){ui.setWindowPin(!ui.windowIsTopmost());}));
        rows.Append(pinned);separator();
        controls::MenuFlyoutSubItem engines; engines.Text(L"Playback engine");
        for (auto id:{L"vlc",L"mpc"}) {
            controls::ToggleMenuFlyoutItem item;item.Text(std::wstring_view(id)==L"vlc"?L"VLC":L"MPC-HC");item.IsChecked(store.backend==id);
            item.Click(action([id](Ui& ui){ui.selectPlaybackBackend(id);}));engines.Items().Append(item);
        }
        rows.Append(engines);
        add(L"Settings",[](Ui& ui){
            ui.nav.SelectedItem(ui.nav.SettingsItem());
            if (ui.page!=L"settings") ui.showPage(L"settings");
        });
        break;
    }
    case TitleGroup::overflow:
        for(size_t i=0;i<size_t(TitleGroup::overflow);++i){
            controls::MenuFlyoutSubItem sub;sub.Text(titleLabels[i]);
            populateTitleCommands(static_cast<TitleGroup>(i),sub.Items(),heading);
            rows.Append(sub);
        }
        break;
    }
}

void chooseDvdFolder() {
    const auto generation=player.generation();
    auto folders=withModalPicker([&]{return pickFiles(hwnd,true);});
    if (!folders.empty() && !closing && !closePending) openDiscFolder(weak_from_this(),folders.front(),generation);
}

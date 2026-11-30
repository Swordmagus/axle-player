// WinUI layout, theme, control and playlist interaction checks.
    void resizeSmokeViewport(double width, double height, bool forceLayout=true) {
        // Match the real HWND client size to the test's DIP viewport, then
        // allow the dispatcher to deliver SizeChanged before inspecting it.
        const double scale =
            root.XamlRoot() ? root.XamlRoot().RasterizationScale() : GetDpiForWindow(hwnd) / 96.;
        RECT outer{}, client{};
        GetWindowRect(hwnd, &outer);
        GetClientRect(hwnd, &client);
        window.AppWindow().Resize(
            {int(std::round(width * scale)) + outer.right - outer.left - client.right,
             int(std::round(height * scale)) + outer.bottom - outer.top - client.bottom});
        if (forceLayout) {
            root.Measure({float(width), float(height)});
            root.Arrange({0, 0, float(width), float(height)});
            root.UpdateLayout();
        }
    }
    winrt::Windows::Foundation::IAsyncOperation<bool> checkResponsiveLibraryLayout() {
        auto lifetime=shared_from_this();
        winrt::apartment_context thread;
        const auto savedQuery=query;
        bool all=true;
        for(const std::wstring name:{L"home",L"queue"}) {
            showPage(name);
            // A search with no matches keeps Home's actual heading, section and
            // page command visible without importing media into a test library.
            query=L"layout fixture";
            filter();
            for(double width:{1000.,810.,640.,500.,410.,500.,640.,810.,1000.}) {
                resizeSmokeViewport(width,760,false);
                co_await winrt::resume_after(std::chrono::milliseconds(60));
                co_await thread;
                const auto bounds=[&](xaml::FrameworkElement const& e) {
                    return e.TransformToVisual(root).TransformBounds({0,0,float(e.ActualWidth()),float(e.ActualHeight())});
                };
                const auto buttons=libraryCommands.Children();
                using Mode=controls::NavigationViewDisplayMode;
                const auto expected=width>=900 ? Mode::Expanded : width>=500 ? Mode::Compact : Mode::Minimal;
                const auto sidebar=expected==Mode::Expanded ? nav.OpenPaneLength() : expected==Mode::Compact ? nav.CompactPaneLength() : 0.;
                auto firstItem=nav.MenuItems().GetAt(0).as<controls::NavigationViewItem>();
                const auto homeLabelWidth=[&](auto&& visit,xaml::DependencyObject const& node)->double {
                    if (auto text=node.try_as<controls::TextBlock>(); text && text.Text()==L"Home" &&
                        !text.IsTextTrimmed() && text.IsLoaded() && text.Visibility()==xaml::Visibility::Visible) {
                        auto rect=bounds(text);
                        if (rect.X>=0 && rect.X+rect.Width<=sidebar+1.) return rect.Width;
                    }
                    for (int i=0; i<mediaui::VisualTreeHelper::GetChildrenCount(node); ++i) {
                        auto width=visit(visit,mediaui::VisualTreeHelper::GetChild(node,i));
                        if (width>0) return width;
                    }
                    return 0.;
                };
                const auto expandedPaneFits=[&] {
                    return expected!=Mode::Expanded || (nav.IsPaneOpen() && search.IsLoaded() &&
                        search.ActualWidth()>=sidebar-48. && firstItem.ActualWidth()>=sidebar-48. && homeLabelWidth(homeLabelWidth,firstItem)>0);
                };
                for (int i=0; i<30 && (std::abs(bounds(body).X-sidebar)>4. || !expandedPaneFits()); ++i) {
                    co_await winrt::resume_after(std::chrono::milliseconds(16)); co_await thread;
                }
                const auto pageBounds=bounds(body), backdrop=libraryBackdropClip.Rect();
                const auto title=bounds(heading), section=bounds(librarySection);
                const auto open=bounds(buttons.GetAt(0).as<controls::SplitButton>());
                bool fit=nav.DisplayMode()==expected && expandedPaneFits() && std::abs(pageBounds.X-sidebar)<=4. &&
                    std::abs(pageBounds.X-backdrop.X)<=4. && std::abs(backdrop.X+backdrop.Width-width)<=2. &&
                    nav.IsPaneToggleButtonVisible()==(expected!=Mode::Expanded) &&
                    title.Width>0 && title.X>=pageBounds.X && title.Y+title.Height<=section.Y+1 && !librarySection.IsTextTrimmed() &&
                    libraryCommands.Visibility()==xaml::Visibility::Visible &&
                    (title.X+title.Width<=open.X+1 || title.Y+title.Height<=open.Y+1);
                for(auto const& item:buttons) {
                    const auto b=bounds(item.as<xaml::FrameworkElement>());
                    fit=fit && b.Width>0 && b.Height>0 && b.X>=pageBounds.X &&
                        b.X+b.Width<=width+1 && b.Y+b.Height<=section.Y+1;
                }
                all=all && fit;
                startupLog(L"responsive-library-layout "+name+L" width="+std::to_wstring(width)+
                    L" pane-open/search-width/item-width="+std::to_wstring(nav.IsPaneOpen())+L"/"+std::to_wstring(search.ActualWidth())+
                    L"/"+std::to_wstring(firstItem.ActualWidth())+L" mode="+std::to_wstring(int(nav.DisplayMode()))+L" sidebar/backdrop="+std::to_wstring(pageBounds.X)+
                    L"/"+std::to_wstring(backdrop.X)+L" title left/right/bottom="+std::to_wstring(title.X)+L"/"+
                    std::to_wstring(title.X+title.Width)+L"/"+std::to_wstring(title.Y+title.Height)+
                    L" open left/right/top="+std::to_wstring(open.X)+L"/"+std::to_wstring(open.X+open.Width)+
                    L"/"+std::to_wstring(open.Y)+L" section top="+std::to_wstring(section.Y)+(fit?L" PASS":L" FAIL"));
            }
        }
        query=savedQuery;
        showPage(L"home");
        co_return all;
    }
    winrt::fire_and_forget layoutSmoke() {
        auto lifetime = shared_from_this();
        winrt::apartment_context uiThread;
        try {
            const bool responsive=co_await checkResponsiveLibraryLayout();
            if(GetEnvironmentVariableW(L"MEDIA_PLAYER_LIBRARY_LAYOUT_CHECK",nullptr,0)) {
                startupFailed|=!responsive;
                stage(responsive?L"responsive-library-smoke-PASS":L"responsive-library-smoke-FAIL");
                window.Close();
                xaml::Application::Current().Exit();
                co_return;
            }
            showPage(L"settings");
            resizeSmokeViewport(1400, 900);
            co_await winrt::resume_after(std::chrono::milliseconds(50));
            co_await uiThread;
            root.UpdateLayout();
            const auto positionOf = [&](xaml::FrameworkElement const& element) { return element.TransformToVisual(root).TransformPoint({0, 0}); };
            const auto captionPosition = positionOf(titleCaption), searchPosition = positionOf(search), headingPosition = positionOf(heading), bodyPosition = positionOf(body);
            startupLog(L"reference-top-layout caption=" + std::to_wstring(captionPosition.X) + L"," + std::to_wstring(captionPosition.Y) +
                L" search=" + std::to_wstring(searchPosition.X) + L"," + std::to_wstring(searchPosition.Y) + L"," + std::to_wstring(search.ActualWidth()) + L"," + std::to_wstring(search.ActualHeight()) +
                L" heading=" + std::to_wstring(headingPosition.X) + L"," + std::to_wstring(headingPosition.Y) + L" body=" + std::to_wstring(bodyPosition.X));
            bool settingsBounded = settingsRows.size() == 6;
            for (const auto& row : settingsRows) {
                const auto origin = row.trailing.TransformToVisual(row.header).TransformPoint({0, 0});
                settingsBounded = settingsBounded && !row.toggle.IsChecked().Value() &&
                    row.content.Visibility() == xaml::Visibility::Collapsed && row.header.ActualHeight() == 68 &&
                    origin.X >= 0 && origin.X + row.trailing.ActualWidth() <= row.header.ActualWidth() - 39;
                startupLog(L"settings-row-bounds header=" + std::to_wstring(row.header.ActualWidth()) + L"x" + std::to_wstring(row.header.ActualHeight()) + L" trailing=" + std::to_wstring(origin.X) + L"+" + std::to_wstring(row.trailing.ActualWidth()));
                row.toggle.IsChecked(true);
                settingsBounded = settingsBounded && row.content.Visibility() == xaml::Visibility::Visible;
                row.toggle.IsChecked(false);
            }
            bool all = settingsBounded && responsive;
            startupLog(settingsBounded ? L"settings-collapsed-bounded-interactive-rows PASS" : L"settings-collapsed-bounded-interactive-rows FAIL");
            // Exercise the production completion guard on actual WinUI Image properties.
            controls::Image artwork;
            auto oldToken = winrt::box_value(L"old-file"), newToken = winrt::box_value(L"new-file");
            mediaui::Imaging::BitmapImage oldBitmap, newBitmap;
            artwork.Tag(oldToken);
            bool artworkGuard = applyThumbnailIfCurrent(artwork, oldToken, oldBitmap);
            artwork.Tag(newToken);
            artwork.Source(nullptr);
            artworkGuard = artworkGuard && !applyThumbnailIfCurrent(artwork, oldToken, oldBitmap) &&
                           !artwork.Source() && applyThumbnailIfCurrent(artwork, newToken, newBitmap) &&
                           artwork.Source() == newBitmap;
            artwork.Tag(winrt::box_value(L"https://new-source"));
            artwork.Source(nullptr);
            artworkGuard = artworkGuard && !applyThumbnailIfCurrent(artwork, newToken, newBitmap) &&
                           !artwork.Source();
            all = all && artworkGuard;
            startupLog(artworkGuard ? L"thumbnail-stale-completion-guard PASS"
                                   : L"thumbnail-stale-completion-guard FAIL");
            for (int choice : {1, 0, 2}) {
                themeOptions.at(choice).IsChecked(true);
                // Theme resources propagate through child controls on the dispatcher.
                co_await winrt::resume_after(std::chrono::milliseconds(50));
                co_await uiThread;
                root.UpdateLayout();
                surfaceColours();
                bool light = root.ActualTheme() == xaml::ElementTheme::Light;
                const bool systemContrast = winrt::Windows::UI::ViewManagement::AccessibilitySettings().HighContrast();
                const auto expectedErase = systemContrast ? GetSysColor(COLOR_WINDOW) :
                    light ? RGB(249,249,249) : RGB(40,40,40);
                auto background = bodyLayerBrush.Color();
                auto foreground = heading.Foreground().as<mediaui::SolidColorBrush>().Color();
                auto caption = notice.Foreground().as<mediaui::SolidColorBrush>().Color();
                bool pass = (light ? background.R == 255 && background.A == 128 && foreground.R < 100 && caption.R < 150
                                   : background.R == 58 && background.A == 76 && foreground.R > 150 && caption.R > 150);
                for (auto const &card : themeCards) {
                    auto color = card.Background().as<mediaui::SolidColorBrush>().Color();
                    pass = pass && color.R == 255 && color.G == 255 && color.B == 255 && color.A == (light ? 179 : 13);
                }
                pass = pass && libraryEraseColor == expectedErase;
                all = all && pass;
                startupLog(L"theme-choice=" + std::to_wstring(choice) + L" actual=" +
                           (light ? L"light" : L"dark") + L" body=" + std::to_wstring(background.R) +
                           L" heading=" + std::to_wstring(foreground.R) + (pass ? L" PASS" : L" FAIL"));
            }
            auto accent = root.Resources()
                              .Lookup(winrt::box_value(L"SliderTrackValueFill"))
                              .as<mediaui::SolidColorBrush>()
                              .Color();
            const auto expectedAccent = media::ui::reference_accent::color(root.ActualTheme()==xaml::ElementTheme::Light,useSystemAccent);
            all = all && accent == expectedAccent;
            const auto observeLayout = [&](wchar_t const* checkName, bool checkOk, std::wstring checkDetail) {
                all = all && checkOk;
                startupLog(std::wstring(checkName) + (checkOk ? L" PASS " : L" FAIL ") + checkDetail);
            };
            const auto observeIdentity = [&](wchar_t const* identityName, double expectedIdentityHeight) {
                RECT identityClient{};
                const bool identityHasClient = GetClientRect(hwnd, &identityClient) && !IsRectEmpty(&identityClient);
                const int identityClientWidth = identityClient.right - identityClient.left;
                const auto identityRoot = root.XamlRoot();
                const double identityScale = identityRoot ? identityRoot.RasterizationScale() : 0.;
                const auto identityBar = window.AppWindow().TitleBar();
                const int identityLeftInset = identityBar ? identityBar.LeftInset() : -1;
                const int identityRightInset = identityBar ? identityBar.RightInset() : -1;
                const auto identityOrigin = positionOf(titlebarSurface);
                const double identityLeftGap = identityOrigin.X * identityScale;
                const double identityRightGap = identityClientWidth -
                    (identityOrigin.X + titlebarSurface.ActualWidth()) * identityScale;
                const auto padding = titlebarSurface.Padding();
                const auto withinCaptionInsets = [&](xaml::FrameworkElement const& item) {
                    const auto left = positionOf(item).X * identityScale;
                    const auto width = item.ActualWidth() * identityScale;
                    return width > 0. && left >= identityLeftInset - 2. &&
                           left + width <= identityClientWidth - identityRightInset + 2.;
                };
                bool menuFits = true;
                if (titleMenuStrip.Visibility() == xaml::Visibility::Visible)
                    for (auto const& item : titleHeads)
                        if (item.Visibility() == xaml::Visibility::Visible) menuFits &= withinCaptionInsets(item);
                RECT identityScreen = identityClient, identityNativeRect{};
                MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&identityScreen), 2);
                const auto identityNativeCaption = FindWindowExW(hwnd, nullptr, L"ReunionWindowingCaptionControls", nullptr);
                const bool nativeCaptionFits = identityNativeCaption && GetWindowRect(identityNativeCaption, &identityNativeRect) &&
                    media::presentation::captionAtReservedEdge(identityNativeRect, identityScreen,
                        identityLeftInset, identityRightInset, GetDpiForWindow(hwnd));
                const bool identityFits = identityHasClient && identityScale > 0 && identityBar &&
                    std::abs(root.ActualWidth() * identityScale - identityClientWidth) <= 2. &&
                    titlebarSurface.Visibility() == xaml::Visibility::Visible &&
                    titlebarSurface.ActualWidth() > 0 && std::abs(identityOrigin.Y * identityScale) <= 2. &&
                    std::abs(titlebarSurface.ActualHeight() - expectedIdentityHeight) <= .5 &&
                    std::abs(identityLeftGap) <= 2. && std::abs(identityRightGap) <= 2. &&
                    std::abs(padding.Left * identityScale - identityLeftInset) <= 2. &&
                    std::abs(padding.Right * identityScale - identityRightInset) <= 2. &&
                    withinCaptionInsets(backButton) && withinCaptionInsets(titleIdentity) && menuFits && nativeCaptionFits;
                observeLayout(identityName, identityFits,
                    L"clientWidthPx=" + std::to_wstring(identityClientWidth) +
                    L" rootWidthDip=" + std::to_wstring(root.ActualWidth()) + L" scale=" + std::to_wstring(identityScale) +
                    L" titleY/width/heightDip=" + std::to_wstring(identityOrigin.Y) + L"/" +
                    std::to_wstring(titlebarSurface.ActualWidth()) + L"/" + std::to_wstring(titlebarSurface.ActualHeight()) +
                    L" expectedHeightDip=" + std::to_wstring(expectedIdentityHeight) +
                    L" backgroundGapsPx=" + std::to_wstring(identityLeftGap) + L"/" + std::to_wstring(identityRightGap) +
                    L" titlePaddingPx=" + std::to_wstring(padding.Left * identityScale) + L"/" +
                    std::to_wstring(padding.Right * identityScale) +
                    L" AppWindowInsetsPx=" + std::to_wstring(identityLeftInset) + L"/" + std::to_wstring(identityRightInset) +
                    L" captionInReservedEdge=" + std::to_wstring(nativeCaptionFits) + L" menusWithinInsets=" + std::to_wstring(menuFits));
                return identityHasClient ? identityClientWidth : 0;
            };
            const HWND retainedVideo = video;
            const auto retainedGeneration = player.generation();
            const auto checkNativeErase = [&](bool expectedHandled) {
                // A memory DC with a two-pixel update clip exercises the real GDI
                // handler without generating a repaint on the desktop.
                HDC dc = CreateCompatibleDC(nullptr);
                if (!dc) return false;
                BITMAPINFO info{};
                info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth=4; info.bmiHeader.biHeight=-1;
                info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32; info.bmiHeader.biCompression=BI_RGB;
                void* pixels{};
                HBITMAP bits=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
                const auto old = bits ? SelectObject(dc, bits) : nullptr;
                bool passed = false;
                if (old && old != HGDI_ERROR && libraryEraseColor) {
                    const auto sentinel = *libraryEraseColor ^ RGB(255,255,255);
                    const bool fillsClip = expectedHandled &&
                        !(solidPlaybackBackdrop && pictureInXaml && !switchingPresenter && !full);
                    SetDCBrushColor(dc, sentinel);
                    for (int x=0; x<4; ++x) SetPixelV(dc,x,0,sentinel);
                    IntersectClipRect(dc,1,0,3,1);
                    const bool handled = eraseRootBackground(dc);
                    SelectClipRgn(dc,nullptr);
                    passed = handled == expectedHandled && GetDCBrushColor(dc) == sentinel;
                    for (int x=0; x<4; ++x)
                        passed &= GetPixel(dc,x,0) == (fillsClip && (x==1 || x==2) ? (solidPlaybackBackdrop ? RGB(0,0,0) : *libraryEraseColor) : sentinel);
                }
                if (old && old != HGDI_ERROR) SelectObject(dc,old);
                if (bits) DeleteObject(bits);
                DeleteDC(dc);
                return passed;
            };
            showPage(L"now");
            resizeSmokeViewport(1400, 900);
            co_await winrt::resume_after(std::chrono::milliseconds(50));
            co_await uiThread;
            root.UpdateLayout();
            const bool nowLayout = nav.Visibility() == xaml::Visibility::Collapsed &&
                                   nowArtwork.Visibility() == xaml::Visibility::Collapsed &&
                                   skipBackButton.Visibility() == xaml::Visibility::Visible &&
                                   skipForwardButton.Visibility() == xaml::Visibility::Visible &&
                                   root.RowDefinitions().GetAt(2).Height().Value == 117 &&
                                   nowTitle.FontSize() == 16 && playButton.Width() == 50 &&
                                   videoAnchor == nowHost &&
                                   std::abs(videoAnchor.ActualWidth() - root.ActualWidth()) < 1;
            startupLog(L"diag NowLayout root=" + std::to_wstring(root.ActualWidth()) + L" host=" +
                       std::to_wstring(videoAnchor.ActualWidth()) + L" footer=" +
                       std::to_wstring(root.RowDefinitions().GetAt(2).Height().Value) + L" play=" +
                       std::to_wstring(playButton.Width()) + L" font=" +
                       std::to_wstring(nowTitle.FontSize()));
            all = all && nowLayout;
            startupLog(nowLayout ? L"PRES-UI-001 now-playing-layout PASS"
                                 : L"PRES-UI-001 now-playing-layout FAIL");
            observeIdentity(L"playback-title-identity-and-insets", 32.);
            observeLayout(L"playback-uses-default-native-erase", checkNativeErase(solidPlaybackBackdrop), L"painted samples must be preserved");
            observeLayout(L"playback-back-available", backButton.Visibility() == xaml::Visibility::Visible &&
                backButton.IsEnabled() && backButton.ActualWidth() > 0 && std::abs(backButton.ActualHeight() - 32.) <= .5,
                L"enabled=" + std::to_wstring(backButton.IsEnabled()) + L" width/heightDip=" +
                std::to_wstring(backButton.ActualWidth()) + L"/" + std::to_wstring(backButton.ActualHeight()));
            media::presentation::TransportVisibilityInputs animationInputs;
            animationInputs.enabled=true;animationInputs.hostEligible=true;
            transportTestOverride=true;
            const auto animationStart=GetTickCount64();
            const auto retainedFooterHeight=root.RowDefinitions().GetAt(2).Height().Value;
            const auto retainedVideoWidth=videoAnchor.ActualWidth(),retainedVideoHeight=videoAnchor.ActualHeight();
            transportVisibility.update(animationInputs,animationStart);
            const bool timedAnimation=window.AppWindow().IsVisible();
            applyTransportTransition(transportVisibility.tick(animationStart+3000),timedAnimation);
            co_await winrt::resume_after(std::chrono::milliseconds(550));co_await uiThread;
            const bool hidden=footer.Visibility()==xaml::Visibility::Visible && footer.Opacity()==0 &&
                titlebarSurface.Visibility()==xaml::Visibility::Visible && titlebarSurface.Opacity()==0 &&
                !footer.IsHitTestVisible() && !titlebarSurface.IsHitTestVisible() &&
                video==retainedVideo && player.generation()==retainedGeneration &&
                root.RowDefinitions().GetAt(2).Height().Value==retainedFooterHeight &&
                std::abs(videoAnchor.ActualWidth()-retainedVideoWidth)<1 &&
                std::abs(videoAnchor.ActualHeight()-retainedVideoHeight)<1;
            startupLog(L"transport-hide-diagnostic status="+std::wstring(transportAnimation.statusName())+L" stage="+transportAnimation.lastStage()+L" hr="+std::to_wstring(transportAnimation.lastError())+L" opacity="+std::to_wstring(footer.Opacity()));
            applyTransportTransition(transportVisibility.activity(animationStart+3600),timedAnimation);
            co_await winrt::resume_after(std::chrono::milliseconds(350));co_await uiThread;
            root.UpdateLayout();
            const bool revealed=footer.Visibility()==xaml::Visibility::Visible && footer.Opacity()>.99 &&
                titlebarSurface.Visibility()==xaml::Visibility::Visible && titlebarSurface.Opacity()>.99 &&
                root.RowDefinitions().GetAt(2).Height().Value==retainedFooterHeight &&
                std::abs(videoAnchor.ActualWidth()-retainedVideoWidth)<1 &&
                std::abs(videoAnchor.ActualHeight()-retainedVideoHeight)<1;
            all=all&&hidden&&revealed;
            startupLog((timedAnimation?L"transport-storyboard-hide-reveal ":L"transport-hidden-snap-hide-reveal ")+std::wstring(hidden&&revealed?L"PASS":L"FAIL"));
            resetTransportAnimation(); transportVisibility={}; attachTransportAnimation(); transportTestOverride=false;
            const auto previousTitle = nowTitle.Text();
            nowTitle.Text(std::wstring(300, L'W'));
            for (double width : {900., 960.}) {
                resizeSmokeViewport(width, 900);
                co_await winrt::resume_after(std::chrono::milliseconds(50));
                co_await uiThread;
                root.UpdateLayout();
                const auto bounds = [&](xaml::FrameworkElement const &element) {
                    auto point = element.TransformToVisual(root).TransformPoint({0, 0});
                    return winrt::Windows::Foundation::Rect{point.X, point.Y, float(element.ActualWidth()),
                                                            float(element.ActualHeight())};
                };
                const auto center = bounds(centerControls), title = bounds(nowTitle),
                           right = bounds(rightControls);
                const auto informationHit = bounds(nowButton);
                bool bounded = informationHit.X + informationHit.Width <= center.X + .5 &&
                               title.X + title.Width <= center.X + .5 &&
                               center.X + center.Width <= right.X + .5 && right.X + right.Width <= width + .5;
                double previousRight = 0;
                for (auto control : {shuffleButton, previousButton, skipBackButton, playButton,
                                     skipForwardButton, nextButton, repeatButton}) {
                    const auto hit = bounds(control);
                    bounded = bounded && hit.X >= previousRight - .5 && hit.X >= 0 &&
                              hit.X + hit.Width <= width + .5;
                    previousRight = hit.X + hit.Width;
                }
                startupLog(L"diag width=" + std::to_wstring(width) + L" actualRoot=" +
                           std::to_wstring(root.ActualWidth()) + L" side=" +
                           std::to_wstring(transportLeft.Width().Value) + L" titleRight=" +
                           std::to_wstring(title.X + title.Width) + L" center=" + std::to_wstring(center.X) +
                           L".." + std::to_wstring(center.X + center.Width) + L" right=" +
                           std::to_wstring(right.X) + L".." + std::to_wstring(right.X + right.Width));
                all = all && bounded;
                startupLog(
                    L"PRES-UI-003 width=" + std::to_wstring(int(width)) +
                    (bounded ? L" long-title-and-hit-bounds PASS" : L" long-title-and-hit-bounds FAIL"));
            }
            nowTitle.Text(previousTitle);
            resizeSmokeViewport(1400, 900);
            co_await winrt::resume_after(std::chrono::milliseconds(50));
            co_await uiThread;
            root.UpdateLayout();
            if (options.experimentalFullscreenOverlay) {
                for (int cycle = 0; cycle < 2; ++cycle) {
                    toggleFull();
                    co_await winrt::resume_after(std::chrono::milliseconds(50));
                    co_await uiThread;
                    root.UpdateLayout();
                    const bool attached = full && fullscreenOverlay.active() &&
                        footer.XamlRoot() && footer.XamlRoot() != root.XamlRoot() &&
                        root.RowDefinitions().GetAt(2).Height().Value == 0 &&
                        video == retainedVideo && player.generation() == retainedGeneration;
                    all = all && attached;
                    startupLog(attached ? L"overlay-lifecycle-attach PASS" : L"overlay-lifecycle-attach FAIL");
                    toggleFull();
                    co_await winrt::resume_after(std::chrono::milliseconds(50));
                    co_await uiThread;
                    root.UpdateLayout();
                    std::uint32_t restoredIndex{};
                    const bool detached = !full && !fullscreenOverlay.active() &&
                        root.Children().IndexOf(footer, restoredIndex) && footer.XamlRoot() == root.XamlRoot() &&
                        root.RowDefinitions().GetAt(2).Height().Value == 117 &&
                        video == retainedVideo && player.generation() == retainedGeneration;
                    all = all && detached;
                    startupLog(detached ? L"overlay-lifecycle-restore PASS" : L"overlay-lifecycle-restore FAIL");
                }
                resizeSmokeViewport(1400, 900);
                co_await winrt::resume_after(std::chrono::milliseconds(50));
                co_await uiThread;
                root.UpdateLayout();
            }
            setCompact(true);
            co_await winrt::resume_after(std::chrono::milliseconds(50));
            co_await uiThread;
            root.UpdateLayout();
            bool mini = compact &&
                        window.AppWindow().Presenter().Kind() ==
                            winrt::Microsoft::UI::Windowing::AppWindowPresenterKind::CompactOverlay &&
                        root.RowDefinitions().GetAt(2).Height().Value == 48 &&
                        nav.Visibility() == xaml::Visibility::Collapsed &&
                        progressSurface.Visibility() == xaml::Visibility::Collapsed;
            all = all && mini;
            startupLog(mini ? L"compact-presenter-layout PASS" : L"compact-presenter-layout FAIL");
            setCompact(false);
            co_await winrt::resume_after(std::chrono::milliseconds(50));
            co_await uiThread;
            root.UpdateLayout();
            bool restored = !compact && root.RowDefinitions().GetAt(2).Height().Value == 117 &&
                            progressSurface.Visibility() == xaml::Visibility::Visible;
            all = all && restored;
            startupLog(restored ? L"compact-restore-layout PASS" : L"compact-restore-layout FAIL");
            showPage(L"home");
            resizeSmokeViewport(1400, 900);
            co_await winrt::resume_after(std::chrono::milliseconds(50));
            co_await uiThread;
            root.UpdateLayout();
            const bool libraryRestored = nav.Visibility() == xaml::Visibility::Visible &&
                                         nowArtwork.Visibility() == xaml::Visibility::Visible &&
                                         skipBackButton.Visibility() == xaml::Visibility::Collapsed &&
                                         root.RowDefinitions().GetAt(2).Height().Value == 116 &&
                                         nowTitle.FontSize() == 20 && video == retainedVideo &&
                                         player.generation() == retainedGeneration;
            all = all && libraryRestored;
            startupLog(libraryRestored ? L"PRES-UI-002 library-and-surface-restoration PASS"
                                       : L"PRES-UI-002 library-and-surface-restoration FAIL");
            // A size-only change must preserve the applied brush even when responsive
            // controls change width, disappear, and return on the next wide layout.
            const auto homeNoticeBrush = notice.Foreground();
            observeLayout(L"idle-home-native-erase-fills-only-clip", checkNativeErase(true), L"two inner pixels and DC brush");
            for (double width : {640., 639., 1400., 1300.}) {
                resizeSmokeViewport(width, 900);
                co_await winrt::resume_after(std::chrono::milliseconds(80));
                co_await uiThread;
                root.UpdateLayout();
                const auto expected = media::presentation::layout({}, root.ActualWidth());
                observeLayout(L"home-resize-retains-palette-and-updates-transport",
                    homeNoticeBrush && notice.Foreground() == homeNoticeBrush &&
                    std::abs(root.ActualWidth() - width) <= 1. &&
                    std::abs(transportLeft.Width().Value - expected.sideColumnWidth) < .01 &&
                    std::abs(transportRight.Width().Value - expected.sideColumnWidth) < .01 &&
                    (fullscreenButton.Visibility() == xaml::Visibility::Visible) == expected.windowButtonsVisible,
                    L"widthDip=" + std::to_wstring(root.ActualWidth()) +
                    L" columnDip=" + std::to_wstring(transportLeft.Width().Value));
            }
            // A sentinel distinguishes the full setter pass from a same-layout resize.
            const auto titleSize = nowTitle.FontSize();
            nowTitle.FontSize(titleSize + 1.);
            applyPresentation(true);
            const bool keptTitleSize = nowTitle.FontSize() == titleSize + 1.;
            applyPresentation();
            observeLayout(L"idle-home-equivalent-resize-skips-full-apply",
                keptTitleSize && nowTitle.FontSize() == titleSize, L"explicit presentation refresh restores the title");
            for (double width : {1400., 1000.}) {
                resizeSmokeViewport(width, 900);
                co_await winrt::resume_after(std::chrono::milliseconds(80));
                co_await uiThread;
                root.UpdateLayout();
                observeIdentity(L"home-title-identity-and-insets", 48.);
                const auto field = positionOf(search), back = positionOf(backButton);
                const auto home = nav.MenuItems().GetAt(0).as<controls::NavigationViewItem>();
                const auto row = positionOf(home);
                const auto themeBar = window.AppWindow().TitleBar();
                const auto idle = themeBar.ButtonBackgroundColor(), inactive = themeBar.ButtonInactiveBackgroundColor();
                const bool contrast = winrt::Windows::UI::ViewManagement::AccessibilitySettings().HighContrast();
                observeLayout(L"home-search-and-back-bounds", !backButton.IsEnabled() &&
                    std::abs(field.Y - 48.) <= 1 && field.Y >= back.Y + backButton.ActualHeight() &&
                    std::abs(search.ActualWidth() - 288.) <= 1 && std::abs(row.Y - 92.) <= 1,
                    L"search=" + std::to_wstring(field.X) + L"," + std::to_wstring(field.Y) +
                    L" backBottom=" + std::to_wstring(back.Y + backButton.ActualHeight()) +
                    L" firstRowY=" + std::to_wstring(row.Y));
                observeLayout(L"home-caption-background", contrast || (idle && !idle.Value().A && inactive && !inactive.Value().A),
                    contrast ? L"system contrast" : L"active and inactive transparent");
            }
            showPage(L"playlists");
            observeLayout(L"playlist-create-command",playlistForm && playlistAdd &&
                playlistForm->nameInput.Text()==L"Untitled playlist" && playlistForm->createButton.IsEnabled(),
                L"Playlists mounts the named creation input and action");
            if (visibleUiSmoke) {
                const auto oldQueue=store.queue;
                const auto oldSource=player.generation();
                controls::Button anchor{nullptr};
                for (auto const& child:libraryCommands.Children()) {
                    auto control=child.try_as<controls::Button>();
                    if (control && control.Flyout()==playlistForm->view) {anchor=control;break;}
                }
                if (!anchor) throw winrt::hresult_error(E_FAIL,L"Missing playlist creation control");
                const auto invoke=[](controls::Button const& control) {
                    xaml::Automation::Peers::ButtonAutomationPeer(control)
                        .GetPattern(xaml::Automation::Peers::PatternInterface::Invoke)
                        .as<xaml::Automation::Provider::IInvokeProvider>().Invoke();
                };
                invoke(anchor);
                for (int i=0;i!=60 && (!playlistForm->view.IsOpen() || !playlistForm->nameInput.SelectionLength());++i) {
                    co_await winrt::resume_after(std::chrono::milliseconds(25)); co_await uiThread;
                }
                observeLayout(L"playlist-name-focus",playlistForm->view.IsOpen() &&
                    playlistForm->nameInput.FocusState()!=xaml::FocusState::Unfocused &&
                    uint32_t(playlistForm->nameInput.SelectionLength())==playlistForm->nameInput.Text().size(),
                    L"the opened form selects its default name");
                playlistForm->nameInput.Text(L"invalid/name");
                for (int i=0;i!=40 && playlistForm->createButton.IsEnabled();++i) {
                    co_await winrt::resume_after(std::chrono::milliseconds(10)); co_await uiThread;
                }
                observeLayout(L"playlist-name-validation",!playlistForm->createButton.IsEnabled() &&
                    !playlistForm->error.Text().empty(),L"invalid input is explained in the flyout");
                const auto title=L"Playlist smoke "+std::to_wstring(GetTickCount64());
                playlistForm->nameInput.Text(title);
                for (int i=0;i!=40 && !playlistForm->createButton.IsEnabled();++i) {
                    co_await winrt::resume_after(std::chrono::milliseconds(10)); co_await uiThread;
                }
                invoke(playlistForm->createButton);
                for (int i=0;i!=200 && (!selectedPlaylist || playlistForm->view.IsOpen() ||
                     playlistAdd.FocusState()==xaml::FocusState::Unfocused);++i) {
                    co_await winrt::resume_after(std::chrono::milliseconds(25)); co_await uiThread;
                }
                auto row=list.SelectedItem().try_as<controls::StackPanel>();
                const bool created=selectedPlaylist && selectedPlaylist->ok && selectedPlaylist->entries.empty() &&
                    selectedPlaylist->title==title && row && row.Tag() &&
                    selectedPlaylist->path==fs::path(std::wstring(winrt::unbox_value<hstring>(row.Tag())));
                observeLayout(L"playlist-created-selected",created && playlistAdd.FocusState()!=xaml::FocusState::Unfocused,
                    L"the persisted empty file is selected and Add files receives focus");
                observeLayout(L"playlist-playback-preserved",store.queue==oldQueue && player.generation()==oldSource,
                    L"creating and selecting an empty file preserves the queue and playing source");
            }
            showPage(L"home");
            startupFailed = startupFailed || !all;
            stage(all ? L"startup-layout-theme-smoke-PASS" : L"startup-layout-theme-smoke-FAIL");
        } catch (winrt::hresult_error const &error) {
            startupFailed = true;
            startupLog(L"layout-smoke-error " + std::wstring(error.message()));
        } catch (...) {
            startupFailed = true;
            startupLog(L"layout-smoke-unexpected-error");
        }
        window.Close();
        xaml::Application::Current().Exit();
    }

// Native smoke drivers compiled as Ui members and invoked by the test entry points.
    static winrt::fire_and_forget watchPausedSeek(std::weak_ptr<Ui> owner,
                                                 std::uint64_t generation, int phase) {
        try {
            winrt::apartment_context uiThread;
            co_await winrt::resume_after(std::chrono::milliseconds(
                media::PendingSeekAck::acknowledgementBudgetMs + 1000));
            co_await uiThread;
            if (auto ui = owner.lock(); ui && !ui->closing && !ui->closePending &&
                options.featureSmoke && !options.resourceReplay && ui->smokeSeekPolicy &&
                ui->smokePhase == phase)
                ui->finishSmoke(false, ui->player.generation() != generation
                                          ? "Session changed during paused seek; watchdog performed no playback poll."
                                          : phase==5 ? "Resume did not wake the dormant paused UI; watchdog performed no playback poll."
                                          : "Paused seek did not converge under normal polling policy; "
                                            "watchdog performed no playback poll.");
        } catch (...) {
            // A completed test or closed dispatcher must not retain the UI.
        }
    }
    // Render the title alone so playback content and the desktop are never copied.
    winrt::Windows::Foundation::IAsyncOperation<bool> playbackCaptionSeam() {
        auto title=titlebarSurface;
        const auto padding=title.Padding();
        const int width=int(std::lround(title.ActualWidth())), height=int(std::lround(title.ActualHeight()));
        if (width<=16 || height<8 || std::abs(title.ActualWidth()-root.ActualWidth())>1.) co_return false;
        const int seam=int(std::lround(padding.Right>0 ? width-padding.Right : padding.Left));
        if (seam<5 || seam>=width-5) co_return false;
        mediaui::Imaging::RenderTargetBitmap bitmap;
        co_await bitmap.RenderAsync(title,width,height);
        const auto pixels=co_await bitmap.GetPixelsAsync();
        if (bitmap.PixelWidth()!=width || bitmap.PixelHeight()!=height ||
            pixels.Length()!=uint32_t(width*height*4)) co_return false;
        const auto data=pixels.data();
        for (int y=height-5;y<height-2;++y) {
            const auto a=data+4*(y*width+seam-4), b=data+4*(y*width+seam+4);
            if (!a[3] || !std::equal(a,a+4,b)) co_return false;
        }
        const auto bar=window.AppWindow().TitleBar();
        const auto active=bar.ButtonBackgroundColor(),inactive=bar.ButtonInactiveBackgroundColor();
        co_return accessibilitySettings.HighContrast() || (active && !active.Value().A && inactive && !inactive.Value().A);
    }
    bool playbackCaptionHit() {
        const auto caption=FindWindowExW(hwnd,nullptr,L"ReunionWindowingCaptionControls",nullptr);
        RECT native{},client{};
        if (!caption || !GetWindowRect(caption,&native) || !GetClientRect(hwnd,&client)) return false;
        const auto bar=window.AppWindow().TitleBar();
        MapWindowPoints(hwnd,nullptr,reinterpret_cast<POINT*>(&client),2);
        if (!media::presentation::captionAtReservedEdge(native,client,bar.LeftInset(),bar.RightInset(),GetDpiForWindow(hwnd)))
            return false;
        POINT screen{(native.left+native.right)/2,(native.top+native.bottom)/2}, point=screen;
        if (!ScreenToClient(hwnd,&point)) return false;
        const auto hit=ChildWindowFromPointEx(hwnd,point,CWP_SKIPINVISIBLE|CWP_SKIPDISABLED|CWP_SKIPTRANSPARENT);
        // WinUI can route the caption through InputNonClientPointerSource while
        // ReunionWindowingCaptionControls paints the buttons hit-transparently.
        return hit && IsChild(hwnd,hit) &&
               SendMessageW(hwnd,WM_NCHITTEST,0,MAKELPARAM(screen.x,screen.y))==HTMAXBUTTON;
    }
    // The same indexed 24 Hz fixture used by Test-VlcDisplayedPictureTime.py.
    // Observe only production dispatcher updates after commands. None of the
    // test waits poll the backend or substitute an expected clock for its time.
    winrt::Windows::Foundation::IAsyncOperation<bool> awaitClock(int expectedMs, bool precise) {
        winrt::apartment_context thread;
        const auto deadline = GetTickCount64() + 4500;
        while (GetTickCount64() < deadline) {
            if (state.status == media::Status::paused &&
                (expectedMs < 0 || (std::llround(state.position * 1000.) == expectedMs &&
                 (!precise || elapsed.Text() == media::presentation::frameClockText(state.position)))))
                co_return true;
            co_await winrt::resume_after(std::chrono::milliseconds(70)); co_await thread;
        }
        co_return false;
    }
    // This test invokes the same menu and dialog buttons as normal playback.
    static xaml::DependencyObject equalizerElement(xaml::DependencyObject const& node, winrt::hstring const& id) {
        if (xaml::Automation::AutomationProperties::GetAutomationId(node) == id) return node;
        using Tree = mediaui::VisualTreeHelper;
        const int count = Tree::GetChildrenCount(node);
        for (int index = 0; index < count; ++index)
            if (auto found = equalizerElement(Tree::GetChild(node, index), id)) return found;
        return nullptr;
    }
    static winrt::Windows::Foundation::IAsyncAction saveEqualizerView(controls::Grid surface, fs::path destination) {
        mediaui::Imaging::RenderTargetBitmap bitmap;
        co_await bitmap.RenderAsync(surface);
        auto pixels = co_await bitmap.GetPixelsAsync();
        const auto width = bitmap.PixelWidth(), height = bitmap.PixelHeight();
        if (width <= 0 || height <= 0 || pixels.Length() != std::uint64_t(width) * height * 4)
            throw std::runtime_error("the equalizer did not render");
        std::vector<std::uint8_t> bgra(pixels.Length());
        winrt::Windows::Storage::Streams::DataReader::FromBuffer(pixels).ReadBytes(bgra);
        BITMAPFILEHEADER file{};
        BITMAPINFOHEADER info{};
        file.bfType = 0x4d42;
        file.bfOffBits = sizeof(file) + sizeof(info);
        file.bfSize = file.bfOffBits + pixels.Length();
        info.biSize = sizeof(info);
        info.biWidth = width;
        info.biHeight = -height;
        info.biPlanes = 1;
        info.biBitCount = 32;
        std::ofstream out(destination, std::ios::binary);
        out.write(reinterpret_cast<char const*>(&file), sizeof(file));
        out.write(reinterpret_cast<char const*>(&info), sizeof(info));
        out.write(reinterpret_cast<char const*>(bgra.data()), bgra.size());
        out.close();
        if (!out) throw std::runtime_error("could not save the equalizer view");
    }
    winrt::fire_and_forget equalizerSmoke() {
        auto lifetime = shared_from_this();
        try {
            using Automation = xaml::Automation::AutomationProperties;
            using Peers = xaml::Automation::Peers::PatternInterface;
            using Invoke = xaml::Automation::Provider::IInvokeProvider;
            using Host = media::ui::equalizer::OwnedWindow;
            const auto generation = player.generation();
            const auto initialPosition = state.position;
            media::EqualizerSettings expected;
            expected.enabled = true;
            expected.bandDb[0] = -7;
            expected.bandDb[1] = -4;
            for (int pass = 0; pass != 2; ++pass) {
                auto flyout = moreButton.Flyout().as<controls::MenuFlyout>();
                populateMore(flyout);
                controls::MenuFlyoutItem command{nullptr};
                for (auto const& item : flyout.Items())
                    if (Automation::GetAutomationId(item) == L"EqualizerMenuItem")
                        command = item.as<controls::MenuFlyoutItem>();
                if (!command) throw std::runtime_error("Equalizer is missing from More");
                if (store.backend == L"mpc") {
                    smokeChecks.push_back({"unsupported-engine-menu", "private MPC-HC reports its actual capability", !command.IsEnabled()});
                    finishSmoke(true, "checked equalizer availability during MPC-HC playback");
                    co_return;
                }
                if (!command.IsEnabled()) throw std::runtime_error("Equalizer is disabled during VLC playback");
                smokeEqualizerSurface = {};
                xaml::Automation::Peers::MenuFlyoutItemAutomationPeer(command).GetPattern(Peers::Invoke).as<Invoke>().Invoke();
                auto deadline = GetTickCount64() + 5500;
                while (!smokeEqualizerSurface.get() && GetTickCount64() < deadline) co_await Host::pulse();
                auto surface = smokeEqualizerSurface.get();
                if (!surface) throw std::runtime_error("Equalizer did not open from More");
                surface.UpdateLayout();
                auto toggle = equalizerElement(surface, L"EqualizerEnabled").as<controls::ToggleSwitch>();
                auto chart = equalizerElement(surface, L"EqualizerFrequencyChart").as<controls::ScrollViewer>();
                auto preset = equalizerElement(surface, L"EqualizerPreset").as<controls::ComboBox>();
                const bool initialToggle = toggle.IsOn();
                bool valuesMatch = preset.SelectedIndex() == pass && initialToggle == (pass != 0);
                bool laidOut = chart.ScrollableWidth() < 1 && chart.ViewportWidth() > 0;
                double previousRight = 0;
                controls::Slider first{nullptr}, last{nullptr};
                std::string labels;
                for (std::size_t i = 0; i < expected.bandDb.size(); ++i) {
                    auto slider = equalizerElement(surface, winrt::hstring(L"EqualizerBand" + std::to_wstring(i))).as<controls::Slider>();
                    auto at = slider.TransformToVisual(surface).TransformPoint({0, 0});
                    const double right = at.X + slider.ActualWidth();
                    laidOut &= at.X >= previousRight && slider.ActualWidth() > 0 && slider.ActualHeight() > 0 && right <= surface.ActualWidth();
                    previousRight = right;
                    valuesMatch &= slider.Value() == (pass ? expected.bandDb[i] : 0);
                    if (i) labels += ", ";
                    labels += winrt::to_string(Automation::GetName(slider));
                    if (i == 0) first = slider;
                    last = slider;
                }
                if (!pass) {
                    smokeChecks.push_back({"ten-band-layout", labels, laidOut});
                    smokeChecks.push_back({"starts-bypassed-and-flat", "ten visible 0 dB values, Flat preset and Off switch", valuesMatch});
                    if (!options.smokeReport.empty()) {
                        auto image = options.smokeReport;
                        image.replace_extension(L".bmp");
                        co_await saveEqualizerView(surface, image);
                    }
                    // Only an explicitly visible, long-media test holds the dialog for a live visual inspection.
                    if (visibleUiSmoke && state.duration - state.position > 45) {
                        winrt::apartment_context thread;
                        co_await winrt::resume_after(std::chrono::seconds(30)); co_await thread;
                    }
                    toggle.IsOn(true);
                    first.Value(-7);
                } else {
                    smokeChecks.push_back({"confirmed-edit-reopened", "31.25 Hz at -7 dB, adjacent 62.5 Hz at -4 dB, Custom preset", valuesMatch});
                    last.Value(-3);
                }
                auto button = equalizerElement(surface, pass ? L"EqualizerCancel" : L"EqualizerApply").as<controls::Button>();
                xaml::Automation::Peers::ButtonAutomationPeer(button).GetPattern(Peers::Invoke).as<Invoke>().Invoke();
                deadline = GetTickCount64() + 6000;
                while ((modalDepth || !equalizerSession || equalizerSession->pending || equalizerSession->confirmed != expected) &&
                       GetTickCount64() < deadline) co_await Host::pulse();
                if (modalDepth || !equalizerSession || equalizerSession->pending || equalizerSession->confirmed != expected)
                    throw std::runtime_error(pass ? "Cancel did not preserve the applied settings" : "the native engine did not acknowledge Apply");
            }
            co_await Host::pulse();
            smokeChecks.push_back({"same-playback-session", "playback advanced across both dialogs", player.generation() == generation &&
                state.status == media::Status::playing && state.position > initialPosition});
            finishSmoke(true, "opened, applied, reopened and cancelled through the normal equalizer controls");
        } catch (winrt::hresult_error const& error) {
            finishSmoke(false, "equalizer test HRESULT " + std::to_string(error.code().value) + " " + winrt::to_string(error.message()));
        } catch (std::exception const& error) { finishSmoke(false, error.what()); }
    }
    // Exercise the actual shell drop handler, including ownership of the HDROP.
    void dropForQueueSmoke(std::vector<std::wstring> const& paths) {
        std::vector<wchar_t> names;
        for (const auto& path : paths) {
            names.insert(names.end(), path.begin(), path.end());
            names.push_back(0);
        }
        names.push_back(0);
        auto block = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + names.size()*sizeof(wchar_t));
        if (!block) throw std::bad_alloc();
        auto drop = static_cast<DROPFILES*>(GlobalLock(block));
        if (!drop) { GlobalFree(block); throw std::bad_alloc(); }
        drop->pFiles = sizeof(DROPFILES);
        drop->fWide = TRUE;
        std::copy(names.begin(), names.end(), reinterpret_cast<wchar_t*>(drop + 1));
        GlobalUnlock(block);
        if (!IsWindow(hwnd) || GetWindowThreadProcessId(hwnd,nullptr)!=GetCurrentThreadId()) {
            GlobalFree(block); throw std::runtime_error("Drop target disconnected");
        }
        SendMessageW(hwnd, WM_DROPFILES, reinterpret_cast<WPARAM>(block), 0);
    }
    winrt::Windows::Foundation::IAsyncOperation<bool> awaitQueueState(std::function<bool()> ready) {
        winrt::apartment_context ui;
        const auto deadline = GetTickCount64() + 7000;
        while (!ready()) {
            if (GetTickCount64() >= deadline) co_return false;
            co_await winrt::resume_after(std::chrono::milliseconds(75));
            co_await ui;
        }
        co_return true;
    }
    winrt::fire_and_forget queuePlaybackSmoke() {
        auto keepAlive = shared_from_this();
        winrt::apartment_context ui;
        try {
            using Paths = std::vector<std::wstring>;
            auto check = [&](std::string name, bool pass) {
                smokeChecks.push_back({std::move(name), media::utf8(fs::path(current).filename().wstring()) +
                    " at queue slot " + std::to_string(queueIndex), pass});
            };
            auto queueIs = [&](Paths const& paths, size_t index) {
                return queueIndex == index && store.queue == paths && media::Store(store.root).queue == paths;
            };
            auto playing = [&](const std::wstring& path) {
                return current == path && state.status == media::Status::playing && state.position > .2 &&
                    player.backend() && options.backend == player.backend()->id();
            };
            auto fixtures = store.root / L"queue-test";
            auto folder = fixtures / L"folder";
            fs::create_directories(folder);
            const auto a = (fixtures / L"first.mp4").wstring();
            const auto b = (fixtures / L"second.mp4").wstring();
            const auto f = (folder / L"folder.mp4").wstring();
            for (const auto& path : {a, b, f})
                fs::copy_file(options.initial, path, fs::copy_options::overwrite_existing);
            const auto bad = fixtures / L"circular.m3u8", good = fixtures / L"ordered.m3u8";
            std::ofstream(bad) << "#EXTM3U\nfirst.mp4\ncircular.m3u8\n";
            std::ofstream(good) << "#EXTM3U\nfirst.mp4\nsecond.mp4\nfirst.mp4\nsecond.mp4\n";
            const Paths original{a, b, bad.wstring()};
            dropForQueueSmoke(original);
            bool ready = co_await awaitQueueState([&]{ return playing(a); }); co_await ui;
            check("open-ordered-selection", ready && queueIs(original, 0));
            invoke(playButton);
            ready = co_await awaitClock(-1, false); co_await ui;
            const auto pausedGeneration = player.generation();
            const auto pausedPosition = state.position;
            openAt(2, false);
            check("rejected-queue-row", ready && queueIs(original, 0) && player.generation() == pausedGeneration);
            dropForQueueSmoke({bad.wstring()});
            check("rejected-drop-memory-disk", queueIs(original, 0));
            check("rejected-drop-paused-picture", player.generation() == pausedGeneration && current == a &&
                state.status == media::Status::paused && state.position == pausedPosition &&
                notice.Text() == L"This playlist contains a circular reference.");
            invoke(playButton);
            ready = co_await awaitQueueState([&]{ return playing(a) && state.position > pausedPosition + .1; }); co_await ui;
            check("resume-after-rejection", ready && player.generation() == pausedGeneration);
            invoke(nextButton);
            ready = co_await awaitQueueState([&]{ return playing(b); }); co_await ui;
            check("next-after-rejection", ready && queueIs(original, 1));

            store.setRememberRecent(false);
            // Both intents execute in this dispatcher turn. The worker can only publish its
            // real enumeration result after the newer drop has already returned.
            requestLibraryScan(true);
            openPickedFolders({folder.wstring()});
            const auto folderRequest = folderOpenCancel;
            check("folder-and-library-scan-independently", scanBusy && folderRequest &&
                libraryScanCancel && libraryScanCancel!=folderRequest);
            const Paths newer{b, a, b};
            dropForQueueSmoke(newer);
            const auto newerGeneration = player.generation();
            const bool cancelled = folderRequest && folderRequest->load() && !folderOpenCancel;
            ready = co_await awaitQueueState([&]{ return !folderOpenCancel && state.status == media::Status::playing && state.position > .2; });
            co_await ui;
            check("late-folder-preserves-new-drop", cancelled && ready && playing(b) && queueIs(newer, 0) && player.generation() == newerGeneration);
            check("private-history-stays-empty", media::Store(store.root).recent.empty());
            openPickedFolders({folder.wstring()});
            const auto previous=folderOpenCancel;
            cancelFolderOpen();
            openPickedFolders({folder.wstring()});
            check("new-folder-can-start-after-cancel", previous && previous->load() &&
                folderOpenCancel && previous!=folderOpenCancel);
            ready = co_await awaitQueueState([&]{ return !folderOpenCancel && playing(f); }); co_await ui;
            check("current-folder-opens", ready && queueIs({f}, 0));
            const Paths expanded{a, b, a, b};
            dropForQueueSmoke({good.wstring()});
            ready = co_await awaitQueueState([&]{ return playing(a); }); co_await ui;
            check("nested-entry-order-private-mode", ready && queueIs(expanded, 0));
            const auto firstGeneration = player.generation();
            openAt(2, false);
            ready = co_await awaitQueueState([&]{ return playing(a) && player.generation() != firstGeneration; }); co_await ui;
            check("duplicate-keeps-selected-slot", ready && queueIs(expanded, 2));
            invoke(nextButton);
            ready = co_await awaitQueueState([&]{ return playing(b); }); co_await ui;
            check("next-from-duplicate", ready && queueIs(expanded, 3));
            finishSmoke(true, "shell drops, playlist validation, real folder completion, duplicate slots and resumed playback");
        } catch (const winrt::hresult_error& error) {
            finishSmoke(false, winrt::to_string(error.message()));
        } catch (const std::exception& error) { finishSmoke(false, error.what()); }
    }
    winrt::fire_and_forget frameClockSmoke() {
        auto keepAlive = shared_from_this();
        winrt::apartment_context thread;
        try {
            const auto gen = player.generation();
            smokeSeekPolicy = true; // permit the normal idle/pending wakeup rules
            togglePlay();
            if (!(co_await awaitClock(-1, false))) { finishSmoke(false, "pause did not settle"); co_return; }
            co_await thread;
            seek(3.);
            if (!(co_await awaitClock(3000, false))) { finishSmoke(false, "did not land on the indexed 3-second picture"); co_return; }
            co_await thread;
            const bool admitted = stepFrame();
            const int firstMs = options.variableFrameClockFixture ? 3040 : 3042;
            const int sixthMs = options.variableFrameClockFixture ? 3320 : 3250;
            const bool single = co_await awaitClock(firstMs, true);
            co_await thread;
            smokeChecks.push_back({"single-step-clock", "display reads " + media::utf8(std::wstring(elapsed.Text())), admitted && single});
            bool keys = true;
            for (int i = 0; i < 5; ++i) keys = key('E') && keys;
            const bool burst = co_await awaitClock(sixthMs, true);
            co_await thread;
            smokeChecks.push_back({"five-more-steps", "display reads " + media::utf8(std::wstring(elapsed.Text())),
                                   keys && burst && gen == player.generation()});
            seek(3.);
            if (!(co_await awaitClock(3000, false))) { finishSmoke(false, "second indexed seek failed"); co_return; }
            co_await thread;
            keys = true;
            for (int i = 0; i < 6; ++i) keys = key('E') && keys;
            const bool rapid = co_await awaitClock(sixthMs, true);
            co_await thread;
            smokeChecks.push_back({"six-rapid-keys", "display reads " + media::utf8(std::wstring(elapsed.Text())),
                                   keys && rapid && gen == player.generation()});
            togglePlay();
            co_await winrt::resume_after(std::chrono::milliseconds(950)); co_await thread;
            smokeChecks.push_back({"resume-normal-clock", "running time and ordinary seconds display restored",
                                   state.status == media::Status::playing && state.position > sixthMs / 1000. &&
                                   elapsed.Text() == clockText(state.position)});
            finishSmoke(true, "indexed paused clock and normal playback resume");
        } catch (winrt::hresult_error const& error) {
            finishSmoke(false, "frame clock HRESULT " + std::to_string(error.code().value));
        }
    }
    bool composedPictureFits(controls::Grid const& host) {
        if (!composed || !pictureInXaml || IsWindowVisible(video) || !host || !host.XamlRoot()) return false;
        auto panel = composed->panel();
        if (!panel.XamlRoot() || panel.XamlRoot() != host.XamlRoot() || panel.ActualWidth() <= 0 ||
            panel.ActualHeight() <= 0 || host.ActualWidth() <= 0 || host.ActualHeight() <= 0) return false;
        const auto bounds = panel.TransformToVisual(host).TransformBounds(
            {0, 0, float(panel.ActualWidth()), float(panel.ActualHeight())});
        const double scale = std::min(host.ActualWidth() / panel.Width(), host.ActualHeight() / panel.Height());
        const double w = panel.Width() * scale, h = panel.Height() * scale;
        return std::abs(bounds.X - (host.ActualWidth() - w) / 2) <= 1. &&
               std::abs(bounds.Y - (host.ActualHeight() - h) / 2) <= 1. &&
               std::abs(bounds.Width - w) <= 1. && std::abs(bounds.Height - h) <= 1.;
    }
    winrt::Windows::Foundation::IAsyncOperation<bool> sweepPlaybackView(bool library) {
        using winrt::Windows::Foundation::Rect;
        using winrt::Windows::Graphics::RectInt32;
        MONITORINFO monitor{};
        monitor.cbSize = sizeof monitor;
        auto app = window.AppWindow();
        RECT original{};
        if (full || compact || !GetWindowRect(hwnd, &original) ||
            !GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) co_return false;
        const auto& work = monitor.rcWork;
        const LONG maxWidth = work.right-work.left-96, maxHeight = work.bottom-work.top-96;
        if (maxWidth < 780 || maxHeight < 510) co_return false;
        int sample = 0;
        bool fits = true;
        winrt::apartment_context ui;
        beginWindowGeometry(true);
        const RECT sizes[]{
            {0,0,2080,1320}, {0,0,2330,1470}, {0,0,1660,910}, {0,0,2910,930},
            {0,0,475,930}, {0,0,2140,1420}, {0,0,1960,820}, {0,0,2600,1420},
        };
        struct DrawnFrame {
            LONGLONG qpc{};
            double width{}, height{};
            LONG dx{}, dy{};
        };
        std::vector<DrawnFrame> drawn;
        drawn.reserve(16);
        // Time the framework's rendered client separately from the captured output.
        // Retain only a bounded sample and write to disk after the resize settles.
        auto observeDraw = mediaui::CompositionTarget::Rendered(winrt::auto_revoke, [&](auto const&, auto const&) {
            if (closing || closePending || drawn.size() == drawn.capacity()) return;
            const auto xamlRoot = root.XamlRoot();
            const auto island = xamlRoot ? xamlRoot.ContentIsland() : nullptr;
            POINT origin{};
            if (!island || !ClientToScreen(hwnd, &origin)) return;
            const auto position = island.CoordinateConverter().ConvertLocalToScreen(
                winrt::Windows::Foundation::Point{0,0});
            LARGE_INTEGER stamp{};
            QueryPerformanceCounter(&stamp);
            drawn.push_back({stamp.QuadPart, root.ActualWidth(), root.ActualHeight(),
                             position.X-origin.x, position.Y-origin.y});
        });
        for (const auto size : sizes) {
            const auto width=std::min(size.right,maxWidth), height=std::min(size.bottom,maxHeight);
            const bool leadingEdge=sample>=4;
            const auto x=leadingEdge ? work.right-width-40 : work.left+40;
            const auto y=leadingEdge ? work.bottom-height-40 : work.top+40;
            drawn.clear();
            app.MoveAndResize(RectInt32{x,y,width,height});
            RECT sensed{};
            GetClientRect(hwnd, &sensed);
            LARGE_INTEGER stamp{};
            QueryPerformanceCounter(&stamp);
            startupLog(L"view-sweep " + std::wstring(library ? L"home" : L"playback") + L" " +
                std::to_wstring(sample++) + L" qpc=" + std::to_wstring(stamp.QuadPart) +
                L" client=" + std::to_wstring(sensed.right) + L"x" + std::to_wstring(sensed.bottom));
            co_await winrt::resume_after(std::chrono::milliseconds(110));
            co_await ui;
            if (closing || closePending) co_return false;
            const auto viewport=nativePlaybackViewport();
            if (!viewport) { fits=false; break; }
            const auto client=viewport->dips();
            const auto rendered = std::find_if(drawn.begin(), drawn.end(), [&](const DrawnFrame& frame) {
                return frame.qpc >= stamp.QuadPart && std::abs(frame.width-client.Width) <= 2. &&
                       std::abs(frame.height-client.Height) <= 2. && std::abs(frame.dx) <= 1 && std::abs(frame.dy) <= 1;
            });
            startupLog(L"view-draw " + std::wstring(library ? L"home" : L"playback") + L" " +
                std::to_wstring(sample-1) + L" qpc=" + std::to_wstring(rendered == drawn.end() ? 0 : rendered->qpc) +
                L" callbacks=" + std::to_wstring(drawn.size()));
            const auto bounds=[&](xaml::FrameworkElement const& item) {
                return item.TransformToVisual(root).TransformBounds(
                    Rect{0,0,float(item.ActualWidth()),float(item.ActualHeight())});
            };
            const auto title=bounds(titlebarSurface), transport=bounds(footer), rail=bounds(seekBar);
            const auto play=bounds(playButton);
            const bool frameFits=std::abs(root.ActualWidth()-client.Width)<=2. &&
                std::abs(root.ActualHeight()-client.Height)<=2. && std::abs(title.X)<=1. && std::abs(title.Y)<=1. &&
                std::abs(title.Width-client.Width)<=2. && std::abs(transport.X)<=1. &&
                std::abs(transport.Width-client.Width)<=2. && std::abs(transport.Y+transport.Height-client.Height)<=2.;
            const bool controlsFit=play.Width>0 && rail.Width>0 && rail.X>=-1. &&
                rail.X+rail.Width <= client.Width+1. && play.Y>=transport.Y-1. &&
                play.Y+play.Height<=client.Height+1. && footer.IsHitTestVisible();
            bool pageFits = library ? page==L"home" && libraryCommands : composedPictureFits(nowHost);
            if (pageFits && library) {
                const auto command=bounds(libraryCommands);
                pageFits=command.Width>0 && command.X>=-1. && command.X+command.Width<=client.Width+1.;
            }
            fits=frameFits && controlsFit && pageFits && fits;
        }
        finishWindowGeometry();
        app.MoveAndResize({original.left,original.top,original.right-original.left,original.bottom-original.top});
        co_await winrt::resume_after(std::chrono::milliseconds(180));
        co_await ui;
        co_return fits;
    }
    winrt::fire_and_forget chromeSmoke() {
        auto lifetime = shared_from_this();
        winrt::apartment_context thread;
        const auto generation = player.generation();
        const auto worker = player.backend() ? player.backend()->ownedProcessId() : 0;
        const auto observe = [&](const char* name, bool ok, const char* detail) {
            smokeChecks.push_back({name, detail, ok});
        };
        const auto attached = [&] {
            uint32_t i{};
            const bool footerAttached = fullscreenOverlay.active()
                ? footer.XamlRoot() && footer.XamlRoot()!=root.XamlRoot()
                : root.Children().IndexOf(footer,i) && footer.XamlRoot()==root.XamlRoot();
            return footerAttached && root.Children().IndexOf(titlebarHost,i) && titlebarSurface.Parent()==titlebarHost &&
                   titlebarSurface.XamlRoot()==root.XamlRoot();
        };
        const auto transportFitsClient = [&] {
            const auto native = nativePlaybackViewport();
            if (!native || !attached() || footer.Visibility()!=xaml::Visibility::Visible ||
                footer.Opacity()<=0 || progressSurface.Visibility()!=xaml::Visibility::Visible ||
                progressSurface.XamlRoot()!=footer.XamlRoot() || centerControls.XamlRoot()!=footer.XamlRoot() ||
                !footer.IsHitTestVisible() || !seekBar.IsEnabled() || !playButton.IsEnabled())
                return false;
            const auto dimensions = native->dips();
            const auto play = playButton.ActualSize();
            const auto center = playButton.TransformToVisual(footer).TransformPoint({play.x/2,play.y/2});
            return std::abs(footer.ActualWidth()-dimensions.Width)<=1. &&
                   std::abs(center.X-dimensions.Width/2)<=1. &&
                   center.Y>progressSurface.ActualHeight() && center.Y<footer.ActualHeight();
        };
        try {
            for (const auto limit = GetTickCount64()+5000; GetTickCount64()<limit && !composedPictureFits(nowHost);) {
                co_await winrt::resume_after(std::chrono::milliseconds(50)); co_await thread;
            }
            observe("single-tree-picture", composedPictureFits(nowHost), "fitted XAML panel holds the offered source in the playback root");
            observe("root-chrome", attached() && !window.SystemBackdrop() && nowHost.Background()==playbackMatte && root.Background()==playbackMatte,
                    "title and transport are attached to owned playback surfaces");
            if (winrt::Microsoft::UI::Windowing::AppWindowTitleBar::IsCustomizationSupported()) {
                const auto bar = window.AppWindow().TitleBar();
                using Color = winrt::Windows::UI::Color;
                const auto hover = bar.ButtonHoverBackgroundColor();
                const auto pressed = bar.ButtonPressedBackgroundColor();
                const auto inactive = bar.ButtonInactiveForegroundColor();
                const auto normal = bar.ButtonForegroundColor();
                const bool followsTheme = accessibilitySettings.HighContrast()
                    ? !hover && !pressed && !inactive && !normal
                    : hover && hover.Value() == Color{24,255,255,255} &&
                      pressed && pressed.Value() == Color{16,255,255,255} &&
                      inactive && inactive.Value() == Color{255,172,172,172} &&
                      normal && normal.Value() == Color{255,241,241,241};
                observe("caption-button-states", followsTheme,
                    "WinUI has matching dark playback caption states or the system contrast palette");
            }
            const bool sweep=GetEnvironmentVariableW(L"MEDIA_PLAYER_VIEWPORT_SWEEP",nullptr,0)!=0;
            if (sweep) {
                const bool fitted=co_await sweepPlaybackView(false); co_await thread;
                observe("playing-view-resize-viewport", fitted, "Playback title, fitted picture and full transport share the resized client from both corners");
            }
            togglePlay();
            const auto paused = co_await awaitClock(-1,false); co_await thread;
            beginWindowGeometry(true);
            const bool continuous=co_await playbackCaptionSeam(); co_await thread;
            observe("playback-caption-seam",continuous,"rendered playback title has equal nonzero BGRA across the reserved inset and transparent native button backgrounds");
            observe("playback-caption-hit",playbackCaptionHit(),"owned native input receiver at the reserved center returns the maximize-button hit on its owner");
            if (!composedPictureFits(nowHost)) {
                finishWindowGeometry();
                finishSmoke(false,"composition output did not reach the WinUI panel");
                co_return;
            }
            const auto startingSize = window.AppWindow().Size();
            window.AppWindow().Resize({800,480});
            co_await winrt::resume_after(std::chrono::milliseconds(400)); co_await thread;
            observe("paused-resize", paused && composedPictureFits(nowHost) && attached() &&
                titlebarSurface.Visibility() == xaml::Visibility::Visible && footer.Visibility() == xaml::Visibility::Visible,
                "paused picture and both controls remain in the resized root");
            bool continuousTransport=true;
            constexpr winrt::Windows::Graphics::SizeInt32 resizeTargets[]{{670,400},{1060,610},{670,400}};
            for (const auto size : resizeTargets) {
                window.AppWindow().Resize(size);
                co_await winrt::resume_after(std::chrono::milliseconds(75)); co_await thread;
                continuousTransport = transportFitsClient() && composedPictureFits(nowHost) && continuousTransport;
            }
            observe("active-resize-transport", continuousTransport,
                    "the seek rail and command row stay together through paused resize reversals");
            finishWindowGeometry();
            SetFocus(hwnd);
            SendMessageW(hwnd,WM_KEYDOWN,VK_F11,1);
            co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
            observe("narrow-fullscreen-transport", full && composedPictureFits(nowHost) && transportFitsClient(),
                    "native-owner F11 keeps the actual rail and commands together in fullscreen");
            SetFocus(hwnd);
            SendMessageW(hwnd,WM_KEYDOWN,VK_ESCAPE,1);
            co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
            observe("narrow-escape-transport", !full && composedPictureFits(nowHost) && transportFitsClient(),
                    "native-owner Escape restores the narrow client with the same controls");
            window.AppWindow().Resize(startingSize);
            co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
            invoke(backButton);
            co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
            observe("library-preview", !videoPage && composedPictureFits(artworkHost) && attached() && window.SystemBackdrop(),
                "same output fits inside the clickable library artwork and the library backdrop returns");
            if (sweep) {
                const bool fitted=co_await sweepPlaybackView(true); co_await thread;
                observe("home-resize-viewport", fitted, "Home title, open command and transport fit during move and resize from both corners");
            }
            invoke(nowButton);
            co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
            observe("return-from-preview", videoPage && composedPictureFits(nowHost) &&
                    !window.SystemBackdrop(), "Now playing restores the fitted video");
            const auto buttonSize = fullscreenButton.ActualSize();
            const auto chromeRoot = fullscreenButton.XamlRoot().Content();
            const auto buttonTransform = fullscreenButton.TransformToVisual(chromeRoot);
            const auto buttonPoint = buttonTransform.TransformPoint({buttonSize.x/2, buttonSize.y/2});
            bool hitFullscreen{};
            for (auto element : mediaui::VisualTreeHelper::FindElementsInHostCoordinates(buttonPoint,chromeRoot)) {
                if (element == fullscreenButton) { hitFullscreen = true; break; }
            }
            observe("fullscreen-button-hit", hitFullscreen, "visual hit testing reaches the fullscreen button above the video");
            RECT beforeFullscreen{};
            const bool savedFrame = GetWindowRect(hwnd, &beforeFullscreen) != FALSE;
            constexpr LONG_PTR sizingStyle = WS_THICKFRAME | WS_CAPTION | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
            const auto beforeStyle = GetWindowLongPtrW(hwnd, GWL_STYLE) & sizingStyle;
            invoke(fullscreenButton);
            co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
            observe("fullscreen", full && composedPictureFits(nowHost) && attached(), "fullscreen changes the existing panel and keeps controls in the root");
            observe("fullscreen-transport-layout",transportFitsClient(),
                    "the real seek bar and command row use the same fullscreen transport area");
            SetFocus(hwnd);
            SendMessageW(hwnd,WM_KEYDOWN,VK_SPACE,1);
            for (const auto limit=GetTickCount64()+1500; state.status!=media::Status::playing && GetTickCount64()<limit;) {
                co_await winrt::resume_after(std::chrono::milliseconds(50)); co_await thread;
            }
            const bool nativeSpaceResumed=state.status==media::Status::playing;
            SetFocus(hwnd);
            SendMessageW(hwnd,WM_KEYDOWN,VK_SPACE,LPARAM{1} | (LPARAM{1}<<30));
            co_await winrt::resume_after(std::chrono::milliseconds(300)); co_await thread;
            const bool nativeSpaceHeld=state.status==media::Status::playing;
            SetFocus(hwnd);
            SendMessageW(hwnd,WM_KEYDOWN,VK_SPACE,1);
            const bool nativeSpacePaused=co_await awaitClock(-1,false); co_await thread;
            observe("fullscreen-native-space",nativeSpaceResumed && nativeSpaceHeld && nativeSpacePaused,
                    "Space on the native owner resumes and pauses once per press");
            // A video can fit its host perfectly while the whole XAML tree is
            // still smaller than the accepted native fullscreen client.
            RECT client{};
            LARGE_INTEGER sampled{};
            QueryPerformanceCounter(&sampled);
            const bool clientRead = GetClientRect(hwnd, &client) != FALSE;
            const auto xr = root.XamlRoot();
            const auto island = xr.Size();
            const double scale = xr.RasterizationScale();
            const auto viewport = nowHost.TransformToVisual(root).TransformBounds(
                {0, 0, float(nowHost.ActualWidth()), float(nowHost.ActualHeight())});
            const auto fitsClient = [&](double width, double height) {
                return std::abs(width * scale - client.right) <= 1. && std::abs(height * scale - client.bottom) <= 1.;
            };
            const bool coversClient = clientRead && full && scale > 0 &&
                fitsClient(island.Width, island.Height) && fitsClient(root.ActualWidth(), root.ActualHeight()) &&
                std::abs(viewport.X * scale) <= 1. && std::abs(viewport.Y * scale) <= 1. &&
                fitsClient(viewport.Width, viewport.Height);
            std::ostringstream extents;
            extents << "QPC=" << sampled.QuadPart << " scale=" << scale << " clientPx=" << client.right << 'x' << client.bottom
                    << " xamlRootDip=" << island.Width << 'x' << island.Height
                    << " gridDip=" << root.ActualWidth() << 'x' << root.ActualHeight()
                    << " videoHostDip=[" << viewport.X << ',' << viewport.Y << ',' << viewport.Width << ',' << viewport.Height << ']';
            smokeChecks.push_back({"fullscreen-client-coverage", extents.str(), coversClient});
            const bool heldInFullscreen = key(VK_F11, root.XamlRoot(), true) && full;
            const bool restoredByKey = key(VK_F11);
            const bool heldDuringRestore = key(VK_F11, root.XamlRoot(), true);
            co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
            observe("fullscreen-key-repeat", heldInFullscreen && restoredByKey && heldDuringRestore && !full &&
                    key(VK_F11, root.XamlRoot(), true) && !full,
                    "a fresh F11 restores once and repeated key-downs preserve either presenter");
            observe("restore", !full && composedPictureFits(nowHost) && attached(), "floating client retains the same panel after F11");
            RECT afterFullscreen{};
            observe("restore-native-frame", savedFrame && GetWindowRect(hwnd, &afterFullscreen) &&
                    EqualRect(&beforeFullscreen, &afterFullscreen) &&
                    (GetWindowLongPtrW(hwnd, GWL_STYLE) & sizingStyle) == beforeStyle,
                    "F11 restores the original outer rectangle and native sizing and caption styles");
            if (GetEnvironmentVariableW(L"MEDIA_PLAYER_MAXIMIZED_FULLSCREEN_CHECK",nullptr,0)) {
                using winrt::Microsoft::UI::Windowing::OverlappedPresenter;
                const auto app=window.AppWindow();
                invoke(fullscreenButton);
                key(VK_F11,root.XamlRoot());
                co_await winrt::resume_after(std::chrono::milliseconds(300)); co_await thread;
                RECT cancelled{};
                observe("fullscreen-reversal",!full && !IsZoomed(hwnd) &&
                    GetWindowRect(hwnd,&cancelled) && EqualRect(&beforeFullscreen,&cancelled) &&
                    composedPictureFits(nowHost) && attached(),
                    "two immediate independent fullscreen requests leave the original floating player intact");
                auto floating=app.Presenter().as<OverlappedPresenter>();
                floating.Maximize();
                co_await winrt::resume_after(std::chrono::milliseconds(300)); co_await thread;
                RECT maximized{},restoredMax{};
                const bool maximizedBefore=IsZoomed(hwnd) && GetWindowRect(hwnd,&maximized);
                invoke(fullscreenButton);
                co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
                const bool entered=full && composedPictureFits(nowHost);
                key(VK_F11,root.XamlRoot());
                co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
                observe("maximized-fullscreen-return",maximizedBefore && entered && !full && IsZoomed(hwnd) &&
                    GetWindowRect(hwnd,&restoredMax) && EqualRect(&maximized,&restoredMax) && composedPictureFits(nowHost),
                    "F11 returns the maximized player to the same native bounds and fitted source");
                app.Presenter().as<OverlappedPresenter>().Restore();
                co_await winrt::resume_after(std::chrono::milliseconds(300)); co_await thread;
                RECT normal{};
                observe("normal-after-maximized-fullscreen",!IsZoomed(hwnd) && savedFrame &&
                    GetWindowRect(hwnd,&normal) && EqualRect(&beforeFullscreen,&normal) &&
                    (GetWindowLongPtrW(hwnd,GWL_STYLE)&sizingStyle)==beforeStyle,
                    "restoring from maximized still returns to the original floating placement");
            }
            if (GetEnvironmentVariableW(L"MEDIA_PLAYER_PRESENTER_SYNC_CHECK", nullptr, 0)) {
                using winrt::Microsoft::UI::Windowing::AppWindowPresenterKind;
                const auto app = window.AppWindow();
                const auto floating = app.Presenter();
                app.SetPresenter(AppWindowPresenterKind::FullScreen);
                co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
                observe("external-fullscreen-enter", full && !compact && transportFullIcon &&
                    titlebarSurface.Visibility() == xaml::Visibility::Collapsed && transportFitsClient() &&
                    composedPictureFits(nowHost), "a fullscreen mode accepted outside the command updates the existing chrome");
                app.SetPresenter(floating);
                co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;

                const bool enteredByKey = key(VK_F11) && full;
                app.SetPresenter(floating);
                co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
                observe("external-fullscreen-return", enteredByKey && !full && !compact && !transportFullIcon &&
                    window.ExtendsContentIntoTitleBar() && titlebarSurface.Visibility() == xaml::Visibility::Visible &&
                    transportFitsClient() && composedPictureFits(nowHost),
                    "native exit restores title, fitted video, transport and fullscreen command state");
                if (full) toggleFull(); // Restore the baseline for the remaining checks.

                setCompact(true);
                co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
                const bool enteredMini = compact && app.Presenter().Kind() == AppWindowPresenterKind::CompactOverlay;
                app.SetPresenter(floating);
                co_await winrt::resume_after(std::chrono::milliseconds(350)); co_await thread;
                observe("external-mini-return", enteredMini && !compact && !transportMiniIcon &&
                    titlebarSurface.Visibility() == xaml::Visibility::Visible && transportFitsClient() &&
                    composedPictureFits(nowHost), "native exit from compact restores the same playback view and control row");
                if (compact) setCompact(false);
            }
            togglePlay();
            co_await winrt::resume_after(std::chrono::milliseconds(850)); co_await thread;
            observe("renderer-lifetime", player.generation()==generation && player.backend() && worker &&
                player.backend()->ownedProcessId()==worker && state.status==media::Status::playing,
                "one owned decoder resumes after resize, library, fullscreen and restore");
            finishSmoke(true, "WinUI playback composition checks completed");
        } catch (winrt::hresult_error const& error) {
            finishSmoke(false, "WinUI composition HRESULT " + std::to_string(error.code().value) +
                ": " + media::utf8(std::wstring(error.message())));
        }
    }
    void smokeStep(ULONGLONG now) {
        if (smokePhase == 30)
            return;
        if (now - smokeStarted > (options.featureSmoke ? 35000 : 18000) ||
            state.status == media::Status::error) {
            finishSmoke(false, "playback phase " + std::to_string(smokePhase) +
                ", status " + std::to_string(static_cast<int>(state.status)) +
                ", position " + std::to_string(state.position) + "/" + std::to_string(state.duration) +
                ", generation " + std::to_string(player.generation()) + " (was " + std::to_string(smokeGeneration) +
                "), queue index " + std::to_string(queueIndex) + " of " + std::to_string(store.queue.size()) +
                ", repeat " + std::to_string(repeatMode) + ", " + media::utf8(state.error));
            return;
        }
        if (smokePhase == 0 && state.status == media::Status::playing && state.position > .5 &&
            state.duration >= 9.5) {
            smokeChecks.push_back({"open-and-playing", "real controller position advanced", true});
            smokeChecks.push_back({"native-video-host", pictureInXaml ? "WinUI live panel fits the picture" : "child window and positive arranged bounds",
                                   pictureInXaml ? composedPictureFits(nowHost) : IsWindow(video) && positionedVideo &&
                                       videoBounds.right - videoBounds.left > 1 &&
                                       videoBounds.bottom - videoBounds.top > 1});
            smokeChecks.push_back({"now-playing-measured-layout",
                                   "sidebar/artwork hidden; measured footer, title and skip controls",
                                   nav.Visibility() == xaml::Visibility::Collapsed &&
                                       nowArtwork.Visibility() == xaml::Visibility::Collapsed &&
                                       root.RowDefinitions().GetAt(2).Height().Value == (fullscreenOverlay.active() ? 0. : 117.) &&
                                       nowTitle.FontSize() == 16 &&
                                       skipBackButton.Visibility() == xaml::Visibility::Visible &&
                                       skipForwardButton.Visibility() == xaml::Visibility::Visible});
            togglePlay();
            smokePhase = 1;
            smokePhaseAt = now;
        } else if (smokePhase == 1 && state.status == media::Status::paused) {
            smokeChecks.push_back({"pause-action", "existing togglePlay action reached Paused", true});
            smokePausedAt = state.position;
            smokePhaseAt = now;
            smokePhase = 2;
        } else if (smokePhase == 2 && now - smokePhaseAt >= 1000) {
            smokeChecks.push_back({"paused-clock",
                                   "clock drift=" + std::to_string(std::abs(state.position - smokePausedAt)),
                                   std::abs(state.position - smokePausedAt) < .2});
            if (options.featureSmoke) {
                smokeGeneration = player.generation();
                // Model the real dormant paused UI. The production seek path,
                // rather than forced smoke polling, must restart observations.
                smokeSeekPolicy = true;
                KillTimer(hwnd, playbackTimer);
                smokePhase = 22;
                watchPausedSeek(weak_from_this(), smokeGeneration, 22);
                smokePausedAt = std::min(15., state.duration - 1.);
                seekBar.Value(smokePausedAt);
            } else {
                seekBar.Value(5);
                smokePhase = 3;
            }
        } else if (smokePhase == 22 && std::abs(state.position - smokePausedAt) < .6) {
            const bool converged = state.status == media::Status::paused &&
                player.generation() == smokeGeneration &&
                !pendingSeekIntent.waiting(seekAckContext(now)) &&
                elapsed.Text() == clockText(state.position) &&
                std::abs(seekBar.Value() - state.position) < .01;
            smokeChecks.push_back({"paused-slider-normal-polling",
                                   "raw backend clock, rendered clock and thumb converged without test polling",
                                   converged});
            smokePhase = 23;
            watchPausedSeek(weak_from_this(), smokeGeneration, 23);
            showPage(L"home");
            invoke(skipBackButton);
        } else if (smokePhase == 23 && std::abs(state.position - std::max(0., smokePausedAt - 10.)) < .6) {
            smokeChecks.push_back({"skip-back-ten-real-button",
                                   "library button Click from " + std::to_string(smokePausedAt) + " reached " +
                                       std::to_string(state.position) + " seconds",
                                   player.generation() == smokeGeneration && !videoPage &&
                                   skipBackButton.Visibility() == xaml::Visibility::Visible});
            smokeChecks.push_back({"paused-skip-normal-polling",
                                   "paused raw clock and final thumb converged before returning test polling",
                                   state.status == media::Status::paused &&
                                       !pendingSeekIntent.waiting(seekAckContext(now)) &&
                                       elapsed.Text() == clockText(state.position) &&
                                       std::abs(seekBar.Value() - state.position) < .01});
            smokeSeekPolicy = false;
            invoke(nowButton);
            seekBar.Value(5);
            smokePhase = 3;
            postPlaybackPoll();
        } else if (smokePhase == 3 && std::abs(state.position - 5) < .6) {
            smokeChecks.push_back(
                {"seek-slider-event", "actual Slider.ValueChanged moved backend to five seconds", true});
            smokeAckPolling = options.featureSmoke;
            volumeBar.Value(37);
            smokePhase = 4;
        } else if (smokePhase == 4 && state.volume == 37) {
            smokeChecks.push_back(
                {"volume-slider-event", "actual Slider.ValueChanged reached volume 37", true});
            if (options.featureSmoke) {
                auto rejected = command({CommandId::setVolume, 0., player.generation() ^ 1ull});
                smokeChecks.push_back({"shared-command-stale-session",
                                       "stale popup generation left actual volume and stored intent unchanged",
                                       rejected.outcome == media::commands::Outcome::staleGeneration &&
                                           state.volume == 37 && store.volume == 37 && volumeBar.Value() == 37});
                smokeVolumeMuteIntent = !state.muted;
                if (!invokeVolumeMute())
                    return;
                smokePhase = 27;
            } else {
                togglePlay();
                smokePhase = 5;
            }
        } else if (smokePhase == 27 && state.muted == smokeVolumeMuteIntent) {
            smokeChecks.push_back({"volume-flyout-mute-command",
                                   "native flyout mute Click reached the actual backend", true});
            smokeChecks.push_back({"volume-flyout-value-feedback",
                                   "backend volume remained37 and numeric feedback synchronized",
                                   state.volume == 37 && volumeComponent->displayedVolume() == L"37"});
            if (!invokeVolumeMute())
                return;
            smokePhase = 28;
        } else if (smokePhase == 28 && state.muted != smokeVolumeMuteIntent) {
            smokeChecks.push_back({"volume-flyout-mute-restoration",
                                   "second native mute Click restored the previous mute state", true});
            smokeAckPolling = false;
            smokeSeekPolicy = true; // Resume must wake the genuinely dormant paused UI.
            togglePlay();
            postPlaybackPoll();
            smokePhase = 5;
            watchPausedSeek(weak_from_this(),smokeGeneration,5);
        } else if (smokePhase == 5 && state.status == media::Status::playing && state.position > 5.7) {
            smokeChecks.push_back({"resume-action", "existing togglePlay action resumed clock", true});
            if(options.featureSmoke)smokeChecks.push_back({"resume-normal-polling","actual Playing and advancing clock resumed without forced test polling",smokeSeekPolicy});
            smokeSeekPolicy=false;
            if (!options.featureSmoke) {
                finishSmoke(true, "UI dispatcher/control-event playback smoke completed");
                return;
            }
            smokeGeneration = player.generation();
            markAb(false,smokeGeneration); seek(state.position+1.2);
            smokePhase=100;
        } else if(smokePhase==100 && state.position>abRepeat.start()+.8) {
            markAb(true,smokeGeneration); seek(abRepeat.start());smokePhase=101;
        } else if(smokePhase==101 && abRepeat.loops()>0 && state.position<abRepeat.start()+.5) {
            smokeChecks.push_back({"ab-repeat-real-backend","opt-in A/B range crossed B and actual clock returned to A",abRepeat.active()&&player.generation()==smokeGeneration});
            clearAb();
            smokeChecks.push_back({"ab-repeat-cleared","ordinary playback restored after explicit clear",!abRepeat.active()&&!abRepeat.hasA()});
            const bool range=abRepeat.setA(2,state.duration,smokeGeneration)&&abRepeat.setB(state.duration,state.duration,smokeGeneration);
            if(!range){finishSmoke(false,"EOF A/B test range could not be established.");return;}
            seek(state.duration-.15,true);smokePhase=102;
        } else if(smokePhase==102 && abRestart.pending()) {
            smokeChecks.push_back({"ab-eof-restart-observed","actual Ended admitted bounded Play-before-seek restart",player.generation()==smokeGeneration});
            smokePhase=103;
        } else if(smokePhase==103 && !abRestart.pending() && abRepeat.active() &&
            state.status==media::Status::playing && state.position>=1.8 && state.position<=2.6 &&
            !pendingSeekIntent.waiting(seekAckContext(now))) {
            smokeChecks.push_back({"ab-eof-returned-to-a","same generation actual restarted clock converged to nonzero A",player.generation()==smokeGeneration});
            clearAb();setCompact(true);smokePhase=20;
        } else if (smokePhase == 6 && shuffle) {
            smokeChecks.push_back(
                {"shuffle-button-on", "native automation-peer Invoke reached the real Click handler", true});
            invoke(shuffleButton);
            invoke(repeatButton);
            smokePhase = 7;
        } else if (smokePhase == 7 && !shuffle && repeatMode == 1) {
            smokeChecks.push_back({"shuffle-button-off", "real Click toggled shuffle off", true});
            smokeChecks.push_back({"repeat-all-button", "real Click selected repeat all", true});
            invoke(repeatButton);
            smokePhase = 8;
        } else if (smokePhase == 8 && repeatMode == 2) {
            smokeChecks.push_back({"repeat-one-button", "real Click selected repeat one", true});
            invoke(repeatButton);
            smokePhase = 9;
        } else if (smokePhase == 9 && repeatMode == 0 && state.position > 3. &&
                   !pendingSeekIntent.waiting(seekAckContext(now))) {
            smokeChecks.push_back({"repeat-off-button", "real Click selected repeat off", true});
            invoke(previousButton);
            smokePhase = 10;
        } else if (smokePhase == 10 && state.position < 2 && state.status == media::Status::playing &&
                   state.duration >= 9.5 && !pendingSeekIntent.waiting(seekAckContext(now))) {
            smokeChecks.push_back({"previous-restarts-current",
                                   "real Previous Click reset a track beyond three seconds in the same session",
                                   player.generation() == smokeGeneration});
            store.queue = {current, current};
            queueIndex = 0;
            smokeGeneration = player.generation();
            seekBar.Value(state.duration - .5);
            smokePhase = 11;
        } else if (smokePhase == 11 && player.generation() > smokeGeneration &&
                   state.status == media::Status::playing && state.position < 2 && queueIndex == 1) {
            smokeChecks.push_back({"eof-duplicate-queue-advance",
                                   "real EOF advanced to duplicate queue entry index one", true});
            invoke(repeatButton);
            smokePhase = 12;
        } else if (smokePhase == 12 && repeatMode == 1) {
            invoke(repeatButton);
            smokePhase = 13;
        } else if (smokePhase == 13 && repeatMode == 2 && state.duration >= 9.5) {
            smokeGeneration = player.generation();
            seekBar.Value(state.duration - .5);
            smokePhase = 14;
        } else if (smokePhase == 14 && player.generation() > smokeGeneration &&
                   state.status == media::Status::playing && state.position < 2 && queueIndex == 1) {
            smokeChecks.push_back({"eof-repeat-one", "real EOF repeated the selected queue entry", true});
            invoke(repeatButton);
            smokePhase = 15;
        } else if (smokePhase == 15 && repeatMode == 0) {
            invoke(repeatButton);
            smokePhase = 16;
        } else if (smokePhase == 16 && repeatMode == 1 && state.duration >= 9.5) {
            smokeGeneration = player.generation();
            seekBar.Value(state.duration - .5);
            smokePhase = 17;
        } else if (smokePhase == 17 && player.generation() > smokeGeneration &&
                   state.status == media::Status::playing && state.position < 2 && queueIndex == 0) {
            smokeChecks.push_back(
                {"eof-repeat-all-wrap", "real EOF wrapped the final queue entry to index zero", true});
            togglePlay();
            smokePhase = 24;
        } else if (smokePhase == 24 && state.status == media::Status::paused) {
            showPage(L"home");
            smokePausedAt = state.position;
            smokeGeneration = player.generation();
            invoke(skipForwardButton);
            smokePhase = 25;
        } else if (smokePhase == 25 && state.duration > 0 && state.position >= state.duration - .6 &&
                   state.position <= state.duration + .2) {
            smokeChecks.push_back({"skip-forward-thirty-clamps-real-button",
                                   "library button Click from " + std::to_string(smokePausedAt) + " reached the end at " +
                                       std::to_string(state.position) + " seconds",
                                   !videoPage && skipForwardButton.Visibility() == xaml::Visibility::Visible &&
                                       player.generation() == smokeGeneration && state.position - smokePausedAt > 1.});
            finishSmoke(true,
                        "UI events plus measured presentation, skip and EOF queue regression completed");
        } else if (smokePhase == 20 && compact &&
                   window.AppWindow().Presenter().Kind() ==
                       winrt::Microsoft::UI::Windowing::AppWindowPresenterKind::CompactOverlay) {
            smokeChecks.push_back(
                {"compact-overlay-presenter", "real presenter selected during playback", true});
            const auto backOrigin = skipBackButton.TransformToVisual(root).TransformPoint({0, 0});
            const auto playOrigin = playButton.TransformToVisual(root).TransformPoint({0, 0});
            const auto forwardOrigin = skipForwardButton.TransformToVisual(root).TransformPoint({0, 0});
            smokeChecks.push_back({"compact-video-seek-buttons", "both seek targets fit on opposite sides of Play",
                                   skipBackButton.Visibility() == xaml::Visibility::Visible &&
                                   skipForwardButton.Visibility() == xaml::Visibility::Visible &&
                                   skipBackButton.IsEnabled() && skipForwardButton.IsEnabled() &&
                                   skipBackButton.ActualWidth() >= 36 && skipForwardButton.ActualWidth() >= 36 &&
                                   backOrigin.X >= 0 && backOrigin.X + skipBackButton.ActualWidth() <= playOrigin.X + .5 &&
                                   playOrigin.X + playButton.ActualWidth() <= forwardOrigin.X + .5 &&
                                   forwardOrigin.X + skipForwardButton.ActualWidth() <= root.ActualWidth() + .5});
            setCompact(false);
            smokePhase = 21;
        } else if (smokePhase == 21 && !compact && state.status == media::Status::playing) {
            smokeChecks.push_back({"compact-restores-playback",
                                   "same backend generation survives compact and restore",
                                   player.generation() == smokeGeneration});
            invoke(shuffleButton);
            smokePhase = 6;
        }
    }
    bool invokeVolumeMute() {
        try {
            auto peer = xaml::Automation::Peers::ButtonAutomationPeer(volumeComponent->muteButton());
            peer.GetPattern(xaml::Automation::Peers::PatternInterface::Invoke)
                .as<xaml::Automation::Provider::IInvokeProvider>()
                .Invoke();
            return true;
        } catch (winrt::hresult_error const &error) {
            finishSmoke(false,
                        "native volume mute Invoke failed HRESULT=" + std::to_string(unsigned(error.code())));
            return false;
        }
    }
    void invoke(controls::Button const &control) {
        try {
            auto peer = xaml::Automation::Peers::ButtonAutomationPeer(control);
            peer.GetPattern(xaml::Automation::Peers::PatternInterface::Invoke)
                .as<xaml::Automation::Provider::IInvokeProvider>()
                .Invoke();
        } catch (winrt::hresult_error const &error) {
            finishSmoke(false,
                        "native button Invoke failed HRESULT=" + std::to_string(unsigned(error.code())));
        }
    }
    static std::string escapeDiagnostic(std::string_view value) {
        constexpr char hex[]="0123456789abcdef";
        std::string out;
        for (unsigned char c : value) {
            if (c=='"' || c=='\\') out+='\\';
            if (c<32) { out+="\\u00"; out+=hex[c>>4]; out+=hex[c&15]; }
            else out+=static_cast<char>(c);
        }
        return out;
    }
    winrt::fire_and_forget finishSmoke(bool success, std::string detail) {
        if(smokePhase==30) co_return;
        const auto hold=shared_from_this();
        winrt::apartment_context dispatcher;
        const auto sampledUtc=media::smoke_receipt::utc();
        const fs::path initial=options.initial;
        if (smokeFirstAdoptedPictureFit.has_value())
            smokeChecks.push_back({"first-adopted-picture-fit", "Measured the panel against its host on its first adoption turn",
                                   *smokeFirstAdoptedPictureFit});
        std::optional<winrt::Windows::Foundation::Rect> panelRect;
        std::optional<std::pair<unsigned,unsigned>> presentedExtent;
        try {if(pictureInXaml && composed && root.XamlRoot()){
            const auto panel=composed->panel();
            if(panel && panel.XamlRoot()==root.XamlRoot()){
                panelRect=panel.TransformToVisual(root).TransformBounds({0,0,float(panel.ActualWidth()),float(panel.ActualHeight())});
                if(panel.Width()>0 && panel.Width()<=65535 && panel.Height()>0 && panel.Height()<=65535)
                    presentedExtent.emplace(unsigned(panel.Width()),unsigned(panel.Height()));
            }
        }} catch(const winrt::hresult_error&) {} // A detached panel has no measurable root-relative rectangle.
        smokePhase = 30;
        smokeSeekPolicy = false;
        pendingSeekIntent.reset();
        options.playbackSmoke = false;
        const DWORD owned = player.backend() ? player.backend()->ownedProcessId() : 0;
        winrt::handle ownedProcess{owned ? OpenProcess(SYNCHRONIZE, FALSE, owned) : nullptr};
        player.shutdown();
        smokeChecks.push_back({"backend-cleanup", "controller released backend before window destruction",
                               player.backend() == nullptr});
        if (owned) {
            const bool exited = ownedProcess && WaitForSingleObject(ownedProcess.get(), 0) == WAIT_OBJECT_0;
            smokeChecks.push_back({"owned-process-exit", "retained the private player handle through shutdown", exited});
        }

        bool pass = success;
        for (auto const &check : smokeChecks)
            pass = pass && check.pass;
        startupFailed = !pass;
        auto report = options.smokeReport.empty()
                          ? rootPath / L"artifacts" / L"native-winui" /
                                (L"ui-playback-smoke-" + std::to_wstring(GetCurrentProcessId()) + L".json")
                          : options.smokeReport;
        std::error_code ec;
        fs::create_directories(report.parent_path(), ec);
        const auto runtime=rootPath/L"runtimes/mpc-hc-x64";
        co_await winrt::resume_background();
        std::array<wchar_t,32768> module{};
        const DWORD length=GetModuleFileNameW(nullptr,module.data(),DWORD(module.size()));
        const auto shell=length && length<module.size()?media::smoke_receipt::measure(module.data(),UINT64_MAX):std::nullopt;
        const auto clip=media::smoke_receipt::measure(initial);
        media::MediaDetails fixtureDetails{};
        if(clip && clip->size<=media::smoke_receipt::maxFixtureHashBytes){
            try {media::MediaProbe probe(runtime);fixtureDetails=probe.inspect(initial);}
            catch(...) {} // Raw result still records null dimensions for an unprobed fixture.
        }
        try {co_await dispatcher;} catch(...) {co_return;}
        std::ofstream out(report, std::ios::binary);
        out << "{\"schemaVersion\":1,\"pass\":" << (pass ? "true" : "false") << ",\"backend\":\""
            << escapeDiagnostic(media::utf8(store.backend))
            << "\",\"scope\":" << (options.chromeSmoke ?
                "\"WinUI panel geometry, root controls, playback and owned process lifetime\"" :
                "\"Real WinUI dispatcher and playback controls; no physical colour or visual comparison\"")
            << ",\"run\":{\"pid\":" << GetCurrentProcessId() << ",\"backendPid\":" << owned
            << ",\"utc\":\"" << sampledUtc << "\",\"shellSha256\":"
            << (shell && !shell->sha256.empty()?"\""+shell->sha256+"\"":"null") << ",\"initialClipSha256\":"
            << (clip && !clip->sha256.empty()?"\""+clip->sha256+"\"":"null") << ",\"initialClipFile\":";
        if(clip)out<<"{\"volumeSerial32\":\""<<clip->volume<<"\",\"fileIndex64\":\""<<clip->fileId
                   <<"\",\"bytes\":"<<clip->size<<",\"lastWriteFileTime100ns\":\""<<clip->lastWrite
                   <<"\",\"hashStatus\":\""<<(clip->size>media::smoke_receipt::maxFixtureHashBytes ?
                       "omitted-over-64-MiB":clip->sha256.empty()?"unavailable":"complete")<<"\"}";
        else out<<"null";
        out<<",\"finalRendererDisplayExtent\":";
        if(presentedExtent)out<<"["<<presentedExtent->first<<","<<presentedExtent->second<<"]";else out<<"null";
        out<<",\"initialVideoStream0Dimensions\":";
        if(fixtureDetails.width.empty() || fixtureDetails.height.empty())out<<"null";
        else out<<"{\"width\":\""<<escapeDiagnostic(media::utf8(fixtureDetails.width))<<"\",\"height\":\""
                <<escapeDiagnostic(media::utf8(fixtureDetails.height))<<"\"}";
        out<<",\"finalPanelRectRootDip\":";
        if(panelRect)out<<"["<<panelRect->X<<","<<panelRect->Y<<","<<panelRect->Width<<","<<panelRect->Height<<"]";
        else out<<"null";
        out << "},\"detail\":\""
            << escapeDiagnostic(detail) << "\",\"checks\":[";
        bool first = true;
        for (auto const &check : smokeChecks) {
            if (!first)
                out << ',';
            first = false;
            out << "{\"name\":\"" << escapeDiagnostic(check.name) << "\",\"pass\":" << (check.pass ? "true" : "false")
                << ",\"detail\":\"" << escapeDiagnostic(check.detail) << "\"}";
        }
        out << "]}";
        out.close();
        if (!out)
            startupFailed = true;
        startupLog(pass ? L"UI-playback-smoke-PASS" : L"UI-playback-smoke-FAIL");
        if (player.backend()) {
            closePending = true;
            root.IsHitTestVisible(false);
            nav.IsEnabled(false);
            seekBar.IsEnabled(false);
            volumeBar.IsEnabled(false);
            SetTimer(hwnd, playbackTimer, 250, nullptr);
        } else {
            window.Close();
            xaml::Application::Current().Exit();
        }
    }

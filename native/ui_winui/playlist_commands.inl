// Playlist page commands, selected-file editing and queue export.
    void playlistNameChanged() {
        if (!playlistForm) return;
        std::wstring error;
        const bool valid=media::playlist_creation::validateTitle(playlistForm->nameInput.Text(),error);
        playlistForm->createButton.IsEnabled(valid && !playlistWritePending);
        playlistForm->error.Text(error);
        playlistForm->error.Visibility(error.empty() ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
    }

    void addPlaylistCommands(controls::StackPanel const& commands) {
        auto anchor=button(L"Create playlist");
        playlistForm=media::ui::reference_playlist_creation::create();
        styleAccent(playlistForm->createButton,false);
        auto currentPage=[owner=weak_from_this(),generation=playlistPageGeneration] {
            auto ui=owner.lock();
            return ui && !ui->closing && !ui->closePending && ui->playlistPageGeneration==generation && ui->playlistForm ? ui : nullptr;
        };
        playlistForm->nameInput.TextChanged([currentPage](auto const&,auto const&) {
            if (auto ui=currentPage()) ui->playlistNameChanged();
        });
        playlistForm->nameInput.KeyDown([currentPage](auto const&,xaml::Input::KeyRoutedEventArgs const& args) {
            if (args.Key()!=winrt::Windows::System::VirtualKey::Enter) return;
            if (auto ui=currentPage();ui && ui->playlistForm->createButton.IsEnabled()) {
                args.Handled(true);
                ui->createPlaylist();
            }
        });
        playlistForm->createButton.Click(action([](Ui& ui){ui.createPlaylist();}));
        playlistForm->view.Opened([currentPage](auto const&,auto const&) {
            if (auto ui=currentPage();ui && !ui->playlistWritePending) {
                ui->playlistNameChanged();
                ui->playlistForm->nameInput.Focus(xaml::FocusState::Programmatic);
                ui->playlistForm->nameInput.SelectAll();
            }
        });
        playlistForm->view.Closed([currentPage](auto const&,auto const&) {
            if (auto ui=currentPage();ui && std::exchange(ui->focusCreatedPlaylist,false) && ui->playlistAdd)
                ui->playlistAdd.Focus(xaml::FocusState::Programmatic);
        });
        anchor.Flyout(playlistForm->view);
        commands.Children().Append(anchor);
        playlistAdd=button(L"Add files");
        playlistAdd.Visibility(xaml::Visibility::Collapsed);
        playlistAdd.Click(action([](Ui& ui){ui.addPlaylistFiles();}));
        commands.Children().Append(playlistAdd);
    }

    void selectOwnedPlaylist(fs::path const& path,bool playPopulated) {
        if (page!=L"playlists" || playlistWritePending) return;
        auto loaded=media::playlist_creation::loadForEditing(store.root,path);
        if (!loaded.ok) {
            if (playPopulated && loaded.win32Error==ERROR_FILE_TOO_LARGE) open(path.wstring());
            else {
                selectedPlaylist.reset();
                refresh();
                notify(loaded.error);
            }
            return;
        }
        if (playPopulated && !loaded.entries.empty()) {open(path.wstring());return;}
        selectedPlaylist=std::move(loaded);
        if (!query.empty() && media::lower(nameOf(path.wstring())).find(media::lower(query))==std::wstring::npos)
            search.Text(L"");
        refresh();
        if (playPopulated && playlistAdd && playlistAdd.Visibility()==xaml::Visibility::Visible)
            playlistAdd.Focus(xaml::FocusState::Programmatic);
    }

    static winrt::fire_and_forget writePlaylist(std::weak_ptr<Ui> owner,uint64_t generation,
        bool creating,std::function<media::playlist_creation::Result()> write) {
        winrt::apartment_context uiThread;
        media::playlist_creation::Result result;
        try {
            co_await winrt::resume_background();
            result=write();
        } catch (...) {result.error=L"The playlist could not be saved.";}
        try {
            co_await uiThread;
            auto ui=owner.lock();
            if (!ui || ui->closing || ui->closePending) co_return;
            if (ui->playlistPageGeneration!=generation || !ui->playlistForm) {
                if (!result.ok) ui->notify(result.error);
                // The user returned to Playlists while the write was in flight.
                if (result.ok && ui->playlistForm && !ui->playlistWritePending) ui->refresh();
                co_return;
            }
            ui->playlistWritePending=false;
            ui->playlistAdd.IsEnabled(true);
            ui->playlistForm->nameInput.IsEnabled(true);
            ui->playlistNameChanged();
            if (!result.ok) {
                ui->notify(result.error);
                if (creating) {
                    ui->playlistForm->error.Text(result.error);
                    ui->playlistForm->error.Visibility(xaml::Visibility::Visible);
                    if (ui->playlistForm->view.IsOpen()) ui->playlistForm->nameInput.Focus(xaml::FocusState::Programmatic);
                }
                co_return;
            }
            ui->selectOwnedPlaylist(result.path,false);
            if (creating) {
                ui->focusCreatedPlaylist=ui->playlistForm->view.IsOpen();
                ui->playlistForm->view.Hide();
                ui->playlistForm->nameInput.Text(L"Untitled playlist");
            }
        } catch (...) {startupLog(L"playlist UI completion unavailable");}
    }

    void startPlaylistWrite(bool creating,std::function<media::playlist_creation::Result()> write) {
        if (!playlistForm || !playlistAdd || playlistWritePending || closing || closePending) return;
        playlistWritePending=true;
        playlistAdd.IsEnabled(false);
        playlistForm->nameInput.IsEnabled(false);
        playlistForm->createButton.IsEnabled(false);
        writePlaylist(weak_from_this(),playlistPageGeneration,creating,std::move(write));
    }

    void createPlaylist() {
        if (!playlistForm || playlistWritePending || closing || closePending) return;
        playlistNameChanged();
        if (!playlistForm->createButton.IsEnabled()) return;
        auto title=std::wstring(playlistForm->nameInput.Text());
        startPlaylistWrite(true,[profile=store.root,title=std::move(title)] {
            std::error_code ec;
            fs::create_directory(profile,ec); // This app owns the chosen profile immediately below its runtime root.
            if (ec) return media::playlist_creation::Result{false,{},L"The player profile could not be opened.",DWORD(ec.value())};
            return media::playlist_creation::createEmptyPlaylist(profile,title);
        });
    }

    void addPlaylistFiles() {
        if (!playlistForm || !selectedPlaylist || playlistWritePending) return;
        auto model=*selectedPlaylist;
        const auto generation=playlistPageGeneration;
        auto files=withModalPicker([&]{return pickFiles(hwnd);});
        if (files.empty() || closing || closePending || playlistPageGeneration!=generation) return;
        model.entries.insert(model.entries.end(),files.begin(),files.end());
        startPlaylistWrite(false,[profile=store.root,model=std::move(model)] {
            return media::playlist_creation::saveEntries(profile,model.path,model.entries,model.revision);
        });
    }

    static winrt::fire_and_forget exportQueue(std::weak_ptr<Ui> owner,fs::path profile,
                                               std::vector<std::wstring> entries,ULONGLONG tick) {
        winrt::apartment_context uiThread;
        media::playlist_creation::Result result;
        try {
            co_await winrt::resume_background();
            std::error_code ec;
            fs::create_directory(profile,ec);
            if(ec) result.error=L"The player profile could not be opened.";
            else result=media::playlist_creation::exportQueue(profile,entries,tick);
        } catch(...) {result.error=L"The queue playlist could not be saved.";}
        try {
            co_await uiThread;
            if(auto ui=owner.lock();ui && !ui->closing && !ui->closePending) {
                ui->notify(result.ok ? L"Saved to Playlists." : result.error);
                if(result.ok && ui->page==L"playlists")ui->refresh();
            }
        } catch(...) {startupLog(L"queue playlist completion unavailable");}
    }
    void savePlaylist() {
        if (store.queue.empty()) {notify(L"Add media to the play queue first.");return;}
        exportQueue(weak_from_this(),store.root,store.queue,GetTickCount64());
    }

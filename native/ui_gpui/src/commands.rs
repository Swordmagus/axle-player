//! Player, library and settings actions after owner, modal and menu validation.
use super::*;

pub(super) fn modal_allows(command: Command, properties: bool, open_media: bool) -> bool {
    (!properties || matches!(command, Command::CloseProperties | Command::OpenReportFolder))
        && (!open_media || matches!(command, Command::Media(..) | Command::Close))
}

pub(super) fn keeps_menu(previous: Option<Menu>, command: Command) -> bool {
    matches!(command, Command::ToggleMenu(_) | Command::Submenu(_) | Command::BackMenu
        | Command::TimingDelay(..) | Command::Loop(_) | Command::AddBookmark | Command::ClearBookmarks)
        || matches!((previous, command), (Some(Menu::Volume), Command::Native(Action::Mute, _)))
}

impl MediaApp {
    pub(super) fn change_page(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match command {
            Command::Page(page) => {
                self.cancel_scrub(cx);
                self.restore_mini(window);
                if self.page != page {
                    self.navigation_motion = navigation::Motion::retarget(
                        self.navigation_motion.as_ref(),
                        self.page,
                        Instant::now(),
                        cx.reduce_motion(),
                    );
                }
                if self.now_playing || self.sidebar_open {
                    window.focus(&self.focus, cx);
                }
                if self.page != page || self.now_playing {
                    self.page_animation = self.page_animation.wrapping_add(1);
                    self.clear_search();
                    self.browser.selected.clear();
                    self.browser.selected_playlist = None;
                }
                self.page = page;
                self.now_playing = false;
                self.sidebar_open = false;
            }
            _ => unreachable!("validated command group"),
        }
    }

    pub(super) fn update_setting(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match command {
            Command::Theme(theme) => {
                if self
                    .appearance
                    .set_theme(self.options.profile.as_deref(), theme)
                    .is_err()
                {
                    self.error = Some(self.reports.issue(
                        "settings",
                        "MediaApp::command",
                        "Could not save the app theme.",
                    ));
                }
            }
            Command::Accent(system) => {
                self.appearance.update_system(window.appearance());
                if self
                    .appearance
                    .set_accent(self.options.profile.as_deref(), system)
                    .is_err()
                {
                    self.error = Some(self.reports.issue(
                        "settings",
                        "MediaApp::command",
                        "Could not save the accent color.",
                    ));
                }
            }
            Command::SettingsSection(section) => {
                if !self.browser.settings.remove(&section) {
                    self.browser.settings.insert(section);
                }
            }
            Command::RefreshLibraries => {
                self.route_work.invalidate_files();
                self.refresh_libraries(cx);
            }
            Command::RememberRecent => self.toggle_history(),
            Command::LibraryFolder(audio) => self.open_picker(
                if audio {
                    Picker::LibraryMusic
                } else {
                    Picker::LibraryVideo
                },
                window,
                cx,
            ),
            Command::RemoveLibraryFolder(audio, row) => {
                if let Some(folder) = self.browser.location_path(audio, row).cloned() {
                    self.change_folder(audio, folder, false, cx);
                }
            }
            _ => unreachable!("validated command group"),
        }
    }

    pub(super) fn act_on_library(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match command {
            Command::LibrarySort(order) => self.sort_library(order),
            Command::VideoFolders(folders) => {
                if self.browser.folders != folders {
                    self.browser.folders = folders;
                    self.browser.folder = None;
                    self.browser.selected.clear();
                    self.browser.invalidate_gallery();
                }
            }
            Command::ShowFolder(row) => self.browser.show_folder(row),
            Command::BrowseVideoFolder(card) => {
                if let Some(path) = self.browser.card_path(self.page, card) {
                    self.browser.folder = Some(path.to_owned());
                    self.browser.selected.clear();
                    self.browser.invalidate_gallery();
                }
            }
            Command::UpVideoFolder => {
                self.browser.folder = self.browser.parent_folder();
                self.browser.selected.clear();
                self.browser.invalidate_gallery();
            }
            Command::ToggleSelected(card) => {
                if let Some(path) = self.browser.card_path(self.page, card).map(Path::to_owned)
                    && !self.browser.selected.remove(&path)
                {
                    self.browser.selected.insert(path);
                }
            }
            Command::SelectAllVisible => self.select_all_visible(),
            Command::ClearSelection => self.browser.selected.clear(),
            Command::LibraryProperties => library_ui::show_properties(self, window, cx),
            Command::PlayLibrary(only_selected) => {
                let items = self.library_selection(only_selected);
                if !items.is_empty() {
                    self.browser.selected.clear();
                    self.open(items, cx);
                }
            }
            Command::QueueSelection(next) => self.queue_selection(next),
            Command::AddSelectionToPlaylist(row) => {
                if let Some(playlist) = self.browser.playlist_path(row).cloned() {
                    self.add_playlist_entries(playlist, &self.library_selection(true), cx);
                }
            }
            Command::ClearQueue => {
                self.open_request = self.open_request.wrapping_add(1);
                self.picker_open = false;
                self.clear_queue_profile();
            }
            Command::PlayQueueItem(row) => {
                if let Some(index) = self.browser.queue_slot(row) {
                    self.open_slot(index, cx);
                }
            }
            Command::CreatePlaylist(from_queue) => self.request_playlist(from_queue, window, cx),
            Command::Playlist(row, action) => self.playlist_action(row, action, window, cx),
            Command::PlayLibraryCard(card) => match card {
                LibraryCard::Media(_) => {
                    if let Some(path) = self.browser.card_path(self.page, card) {
                        self.open_path(path.to_owned(), cx);
                    }
                }
                LibraryCard::Folder(_) => {
                    let items = self.browser.card_media(self.page, card);
                    if !items.is_empty() {
                        self.open(items, cx);
                    }
                }
            },
            Command::QueueLibraryCard(card, next) => {
                self.enqueue(self.browser.card_media(self.page, card), next);
            }
            _ => unreachable!("validated command group"),
        }
    }

    pub(super) fn toggle_menu(&mut self, menu: Menu, previous_anchor: Option<Menu>, window: &mut Window, cx: &mut Context<Self>) {
        self.dismiss_menu();
        if previous_anchor != Some(menu) {
            if let Menu::Playlist(row) = menu {
                if self.browser.playlist_selection(row).is_none() {
                    self.playlist_action(row, PlaylistAction::Select, window, cx);
                }
                if self.browser.playlist_selection(row).is_some()
                    && self.page == Page::Playlists
                    && !self.now_playing
                {
                    self.prepare_menu(menu);
                }
            } else {
                self.prepare_menu(menu);
            }
        }
    }

    pub(super) fn enter_submenu(&mut self, menu: Menu, previous_menu: Option<Menu>) {
        if let Some(parent) = previous_menu
            && parent != menu
        {
            self.menu_parents.push(MenuParent {
                menu: parent,
                row: self.menu_index.unwrap_or(0),
                generation: self.menu_generation,
                opened_at: self.menu_opened_at,
            });
        }
        self.prepare_menu(menu);
    }

    pub(super) fn select_track(&mut self, generation: u64, action: Action, id: i32) {
        let accepted = self
            .player
            .as_ref()
            .is_some_and(|player| player.session_command(generation, action, id.into()));
        self.options
            .record(&format!("command {action:?} {id} accepted {accepted}"));
        if accepted {
            self.watch_track_change(generation, action, id);
        } else {
            self.error = Some(self.reports.issue("playback", "MediaApp::select_track", "That track is no longer available."));
        }
    }

    pub(super) fn set_caption_style(&mut self, style: CaptionStyle) {
        if self
            .appearance
            .set_captions(self.options.profile.as_deref(), style)
            .is_err()
        {
            self.error = Some(self.reports.issue("playback", "MediaApp::set_caption_style", "Could not save the subtitle style."));
        }
    }

    pub(super) fn open_properties(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if let Some(path) = &self.current {
            let mut fields = vec![("Location", path.display().to_string()),
                ("Duration", controls::clock(self.state.duration))];
            if self.state.extent != 0 {
                fields.push(("Resolution", format!("{} × {}", self.state.extent >> 16, self.state.extent & 0xffff)));
            }
            if let Some(explanation) = self.route_work.explanation(self.engine) {
                fields.push(("Playback route", explanation));
            }
            if let Some((output, presentation)) = self.describe_presentation() {
                fields.push(("Current Windows display", output));
                fields.push(("Source presentation", presentation));
            }
            if self.state.supports(Capability::RtxAvailable) {
                let message = if self.state.supports(Capability::RtxConfigured) {
                    "Enabled in the renderer. The NVIDIA app controls quality and reports driver activity."
                } else if self.state.supports(Capability::RtxRequested) {
                    "Requested. The renderer has not confirmed Super Resolution."
                } else if self.engine == Engine::Vlc {
                    "Available. VLC reloads this file at the current position when you switch VSR."
                } else {
                    "Available for this video. Turn it on with the VSR button."
                };
                fields.push(("RTX Video Super Resolution", message.to_owned()));
            }
            if self.is_bluray() && self.navigation.as_ref().is_some_and(Navigation::has_menu) {
                fields.push(("Disc menu", "Home opens the top menu. P opens the pop-up. Use the arrows and Enter to select.".to_owned()));
            }
            self.show_properties("Media properties", fields, window, cx);
        }
    }

    pub(super) fn open_equalizer(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let generation = self.state.generation;
        let settings = self
            .confirmed_equalizer
            .filter(|(confirmed, _)| *confirmed == generation)
            .map_or_else(EqualizerConfig::default, |(_, settings)| settings);
        self.equalizer = Some(EqualizerPanel {
            generation,
            settings,
            advanced: false,
            linked: true,
            preset_open: false,
            drag_lane: None,
            pending: false,
            error: false,
        });
        window.focus(&self.equalizer_focus, cx);
    }

    pub(super) fn edit_equalizer(&mut self, command: Command, window: &mut Window, cx: &mut Context<Self>) {
        if let Some(editor) = self.equalizer.as_mut().filter(|editor| !editor.pending) {
            match command {
                Command::EqToggle => editor.settings.enabled ^= 1,
                Command::EqGain(lane, gain) => editor.set_gain(lane, gain),
                Command::EqLink => editor.linked = !editor.linked,
                Command::EqAdvanced => editor.advanced = !editor.advanced,
                Command::EqPreset => editor.preset_open = !editor.preset_open,
                Command::EqReset => {
                    editor.preset_open = false;
                    editor.settings.preamp = 0;
                    editor.settings.bands = [0; 10];
                }
                Command::EqApply => {
                    editor.pending = self.player.as_ref().is_some_and(|player| {
                        player.apply_equalizer(editor.generation, &editor.settings)
                    });
                    editor.error = !editor.pending;
                }
                Command::EqClose => {
                    self.equalizer = None;
                    window.focus(&self.focus, cx);
                }
                _ => {}
            }
        }
    }

    pub(super) fn toggle_playing_page(&mut self, command: Command, window: &mut Window, cx: &mut Context<Self>) {
        self.cancel_scrub(cx);
        if self.current.is_some() {
            self.now_playing = matches!(command, Command::ShowPlaying) || !self.now_playing;
            if !self.now_playing {
                self.restore_mini(window);
            }
            window.focus(&self.focus, cx);
        }
    }

    pub(super) fn request_fullscreen(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        // Focus the persistent root before the initiating button
        // disappears. F11 and Escape must work in the new mode.
        window.focus(&self.focus, cx);
        if !window.is_fullscreen() && self.current.is_some() {
            self.now_playing = true;
        }
        self.cancel_scrub(cx);
        self.chrome_protected_until = Instant::now() + Duration::from_millis(500);
        window.toggle_fullscreen();
        self.options.record("fullscreen-request");
    }

    pub(super) fn toggle_mini(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.cancel_scrub(cx);
        if !window.is_fullscreen() {
            window.focus(&self.focus, cx);
            if self.compact_restore.is_some() {
                self.restore_mini(window);
            } else {
                self.compact_restore = Some(window.viewport_size());
                self.now_playing = true;
                window.resize(size(px(450.0), px(300.0)));
            }
        }
    }

    pub(super) fn toggle_pin(&mut self) {
        let pinned = !self.pinned;
        if self
            .player
            .as_ref()
            .is_some_and(|player| player.set_window_pin(pinned))
        {
            self.pinned = pinned;
        }
    }

    pub(super) fn invoke_navigation(&mut self, kind: NavigationKind, id: i32) {
        if let (Some(player), Some(choices)) = (&self.player, &self.navigation) {
            let accepted = player.navigate(choices, kind, id);
            if !accepted {
                self.error = Some(self.reports.issue("playback", "MediaApp::invoke_navigation", "That navigation choice is no longer available"));
            }
            self.options
                .record(&format!("navigation {kind:?} {id} accepted {accepted}"));
            self.next_navigation = Instant::now();
        }
    }

    pub(super) fn transport_command(&mut self, command: Command, cx: &mut Context<Self>) {
        match command {
            Command::VolumeDelta(delta) => self.set_volume(self.displayed_volume() + delta, cx),
            Command::PlayPause if self.current.is_none() => {
                self.select_adjacent(Step::Next, cx);
            }
            Command::PlayPause => {
                let action = if self.state.playing() {
                    Action::Pause
                } else {
                    Action::Play
                };
                self.native(action, 0.0);
            }
            Command::Native(action, value) => self.native(action, value),
            Command::Previous => self.select_adjacent(Step::Previous, cx),
            Command::Next => self.select_adjacent(Step::Next, cx),
            Command::Shuffle => {
                self.route_work.queue_changed();
                self.queue.toggle_shuffle();
                self.options.record(if self.queue.shuffled() {
                    "queue-shuffle on"
                } else {
                    "queue-shuffle off"
                });
            }
            Command::Repeat => {
                self.repeat = match self.repeat {
                    Repeat::Off => Repeat::All,
                    Repeat::All => Repeat::One,
                    Repeat::One => Repeat::Off,
                }
            }
            _ => unreachable!("dispatch selected a different command group"),
        }
    }

    pub(super) fn timeline_command(&mut self, command: Command, window: &mut Window, cx: &mut Context<Self>) {
        match command {
            Command::EnterDelay(target) => {
                if self.menu_session == self.state.generation
                    && target.available(self.engine, &self.state)
                {
                    self.show_entry(EntryKind::Delay(target), window, cx);
                }
            }
            Command::TimingDelay(target, delay) => {
                if !self.request_delay(target, self.menu_session, delay) {
                    self.error = Some(self.reports.issue("playback", "MediaApp::command", "The player could not submit this timing change."));
                }
            }
            Command::Loop(action) => {
                if let Some(player) = &self.player {
                    player.loop_action(action, &mut self.loop_markers);
                }
            }
            Command::AddBookmark if self.state.can_seek() => {
                if let Some(path) = self.current.clone() {
                    let items = self.bookmarks.entry(path).or_default();
                    let seconds = self.state.position;
                    if items.len() < 50 && !items.iter().any(|old| (old - seconds).abs() < 0.25) {
                        items.push(seconds);
                        items.sort_by(f64::total_cmp);
                    }
                }
            }
            Command::AddBookmark => {}
            Command::SeekBookmark(seconds) if self.state.can_seek() => {
                self.native(Action::Seek, seconds)
            }
            Command::SeekBookmark(_) => {}
            Command::ClearBookmarks => {
                if let Some(path) = &self.current {
                    self.bookmarks.remove(path);
                }
            }
            _ => unreachable!("dispatch selected a different command group"),
        }
    }

    pub(super) fn file_command_action(&mut self, command: Command, window: &mut Window, cx: &mut Context<Self>) {
        match command {
            Command::OpenFiles => self.open_picker(Picker::Files, window, cx),
            Command::OpenFolder => self.open_picker(Picker::Folder, window, cx),
            Command::OpenDvd => self.open_picker(Picker::Dvd, window, cx),
            Command::OpenNetwork if self.options.engines.contains(&Engine::Vlc) => {
                self.media_action(open_media::Action::Show(open_media::Tab::Network), window, cx)
            }
            Command::OpenNetwork => {}
            Command::OpenRecent(index) => {
                if let Some(path) = self.recent.get(index).cloned() {
                    self.open(vec![path], cx);
                }
            }
            Command::SavePlaylist => self.save_playlist(window, cx),
            Command::GoTo if self.state.can_seek() => self.show_entry(EntryKind::Time, window, cx),
            Command::GoTo => {}
            Command::SubmitEntry => self.submit_entry(window, cx),
            Command::CancelEntry => self.close_entry(window, cx),
            Command::SubtitleFile => self.open_picker(Picker::Subtitle, window, cx),
            Command::SaveSnapshot => self.save_snapshot(window, cx),
            _ => unreachable!("dispatch selected a different command group"),
        }
    }
}

#[cfg(test)]
mod command_tests {
    use super::*;

    #[test]
    fn owner_and_modal_commands_use_the_same_permissions() {
        use Command as C;
        for (command, properties, media) in [
            (C::OpenReportFolder, true, false),
            (C::CloseProperties, true, false),
            (C::Close, false, true),
            (C::Media(open_media::Action::Show(open_media::Tab::Network)), false, true),
            (C::PlayPause, false, false),
            (C::Rtx(3, true), false, false),
            (C::OpenFiles, false, false),
            (C::MenuItem(Menu::Playback, 1, 4), false, false),
        ] {
            assert!(modal_allows(command, false, false));
            assert_eq!(modal_allows(command, true, false), properties);
            assert_eq!(modal_allows(command, false, true), media);
        }
    }

    #[test]
    fn menu_retention_is_explicit_and_anchor_dependent() {
        use Command as C;
        let mute = C::Native(Action::Mute, 0.0);
        assert!(keeps_menu(Some(Menu::Volume), mute));
        assert!(!keeps_menu(Some(Menu::Audio), mute));
        for action in [C::ToggleMenu(Menu::Video), C::Submenu(Menu::SubtitleTracks), C::BackMenu,
            C::AddBookmark, C::ClearBookmarks] {
            assert!(keeps_menu(Some(Menu::Playback), action));
        }
        for action in [C::PlayPause, C::OpenFiles, C::Next, C::Rtx(1, true), C::Mini, C::Fullscreen] {
            assert!(!keeps_menu(Some(Menu::Playback), action));
        }
    }
}

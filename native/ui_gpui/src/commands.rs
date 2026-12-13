//! Player, library and settings actions after owner, modal and menu validation.
use super::*;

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
}

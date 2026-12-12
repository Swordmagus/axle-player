//! Library and settings actions after owner, modal and menu validation.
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
}

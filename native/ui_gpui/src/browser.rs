use std::{
    collections::{BTreeMap, HashMap, HashSet, VecDeque},
    path::{Path, PathBuf},
};

use gpui::{Context, Task, Window};

use crate::{
    EntryKind, MediaApp, Page, Picker,
    library::{self, MediaItem, Sort, Source},
};

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
pub enum SettingsSection {
    Music,
    Video,
    Refresh,
    Theme,
    Accent,
    About,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum LibraryCard {
    Folder(usize),
    Media(usize),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct PlaylistRow {
    index: usize,
    revision: u64,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum PlaylistAction {
    Select,
    Play,
    Enqueue,
    AddFiles,
}

pub struct SelectedPlaylist {
    pub path: PathBuf,
    pub count: Option<Result<usize, &'static str>>,
    pub queued: bool,
    // Replacing the selection cancels its pending UI completion, even if the
    // user selected the same path again while the native reader was running.
    _read: Task<()>,
}

impl SelectedPlaylist {
    pub fn playable(&self) -> bool {
        matches!(self.count, Some(Ok(n)) if n > 0)
    }

    pub fn status(&self) -> String {
        match self.count {
            None => "Reading playlist…".into(),
            Some(Err(error)) => error.into(),
            Some(Ok(0)) => "This playlist is empty. Add files to get started.".into(),
            Some(Ok(n)) => {
                let items = if n == 1 { "item" } else { "items" };
                if self.queued {
                    format!("Added {n} {items} to the play queue.")
                } else {
                    format!("{n} {items}")
                }
            }
        }
    }
}

pub struct VideoFolder {
    pub path: PathBuf,
    pub parent: Option<PathBuf>,
    pub title: String,
    pub count: usize,
}

fn folder_key(path: &Path) -> String {
    path.to_string_lossy()
        .trim_end_matches(['\\', '/'])
        .to_lowercase()
}

pub fn same_folder(a: &Path, b: &Path) -> bool {
    a == b || folder_key(a) == folder_key(b)
}

fn index_video_folders(roots: &[PathBuf], videos: &[MediaItem]) -> Vec<VideoFolder> {
    let roots: BTreeMap<_, _> = roots
        .iter()
        .filter_map(|root| std::path::absolute(root).ok())
        .map(|path| (folder_key(&path), path))
        .collect();
    let mut nodes = roots
        .iter()
        .map(|(key, path)| (key.clone(), (path.clone(), 0)))
        .collect::<BTreeMap<_, _>>();

    for video in videos {
        let mut parents: Vec<_> = video.path.ancestors().skip(1).collect();
        if let Some(last_root) = parents
            .iter()
            .rposition(|path| roots.contains_key(&folder_key(path)))
        {
            parents.truncate(last_root + 1);
            for parent in parents {
                nodes
                    .entry(folder_key(parent))
                    .or_insert_with(|| (parent.into(), 0))
                    .1 += 1;
            }
        }
    }

    nodes
        .values()
        .map(|(path, count)| {
            let parent = path
                .parent()
                .and_then(|path| nodes.get(&folder_key(path)))
                .map(|(parent, _)| parent.clone());
            VideoFolder {
                path: path.clone(),
                parent,
                title: path
                    .file_name()
                    .unwrap_or(path.as_os_str())
                    .to_string_lossy()
                    .into_owned(),
                count: *count,
            }
        })
        .collect()
}

#[derive(Default)]
pub struct BrowserData {
    pub music: Vec<MediaItem>,
    pub videos: Vec<MediaItem>,
    pub locations: [Vec<PathBuf>; 2],
    pub playlists: Vec<PathBuf>,
    pub video_folders: Vec<VideoFolder>,
}

pub struct Browser {
    pub data: BrowserData,
    pub selected: HashSet<PathBuf>,
    pub sort: Sort,
    pub folders: bool,
    pub folder: Option<PathBuf>,
    pub settings: HashSet<SettingsSection>,
    pub remember: bool,
    pub scanning: bool,
    pub ready: bool,
    pub refresh_again: bool,
    pub selected_playlist: Option<SelectedPlaylist>,
    playlist_revision: u64,
    pub durations: HashMap<PathBuf, Option<u64>>,
    duration_queue: VecDeque<PathBuf>,
    duration_active: usize,
    duration_epoch: u64,
    draft_playlist: Vec<PathBuf>,
}

impl Default for Browser {
    fn default() -> Self {
        Self {
            data: BrowserData::default(),
            selected: HashSet::new(),
            sort: Sort::Ascending,
            folders: false,
            folder: None,
            settings: HashSet::new(),
            remember: true,
            scanning: false,
            ready: false,
            refresh_again: false,
            selected_playlist: None,
            playlist_revision: 0,
            durations: HashMap::new(),
            duration_queue: VecDeque::new(),
            duration_active: 0,
            duration_epoch: 0,
            draft_playlist: Vec::new(),
        }
    }
}

impl Browser {
    pub fn playlist_row(&self, index: usize) -> PlaylistRow {
        PlaylistRow {
            index,
            revision: self.playlist_revision,
        }
    }

    pub fn playlist_path(&self, row: PlaylistRow) -> Option<&PathBuf> {
        self.data
            .playlists
            .get(row.index)
            .filter(|_| row.revision == self.playlist_revision)
    }

    pub fn playlist_selection(&self, row: PlaylistRow) -> Option<&SelectedPlaylist> {
        let path = self.playlist_path(row)?;
        self.selected_playlist.as_ref().filter(|s| &s.path == path)
    }

    pub fn items(&self, page: Page) -> &[MediaItem] {
        if page == Page::Music {
            &self.data.music
        } else {
            &self.data.videos
        }
    }

    pub fn visible(&self, page: Page, item: &MediaItem, query: &str) -> bool {
        item.matches(query)
            && (page != Page::Videos
                || !self.folders
                || self.folder.as_ref().is_some_and(|folder| {
                    item.path
                        .parent()
                        .is_some_and(|parent| same_folder(parent, folder))
                }))
    }

    pub fn visible_folders(&self, query: &str) -> Vec<usize> {
        let mut folders = self
            .data
            .video_folders
            .iter()
            .enumerate()
            .filter_map(|(index, folder)| {
                let at_level = match (&self.folder, &folder.parent) {
                    (None, None) => true,
                    (Some(current), Some(parent)) => same_folder(current, parent),
                    _ => false,
                };
                (at_level && (query.is_empty() || folder.title.to_lowercase().contains(query)))
                    .then_some(index)
            })
            .collect::<Vec<_>>();
        if self.sort == Sort::Descending {
            folders.reverse();
        }
        folders
    }

    pub fn visible_cards(&self, page: Page, query: &str) -> Vec<LibraryCard> {
        let folders = if page == Page::Videos && self.folders {
            self.visible_folders(query)
        } else {
            Vec::new()
        };
        folders
            .into_iter()
            .map(LibraryCard::Folder)
            .chain(
                self.items(page)
                    .iter()
                    .enumerate()
                    .filter_map(|(index, item)| {
                        self.visible(page, item, query)
                            .then_some(LibraryCard::Media(index))
                    }),
            )
            .collect()
    }

    pub fn card_path(&self, page: Page, card: LibraryCard) -> Option<&Path> {
        match card {
            LibraryCard::Folder(index) => self
                .data
                .video_folders
                .get(index)
                .map(|folder| folder.path.as_path()),
            LibraryCard::Media(index) => {
                self.items(page).get(index).map(|item| item.path.as_path())
            }
        }
    }

    pub fn card_has_media(&self, page: Page, card: LibraryCard) -> bool {
        match card {
            LibraryCard::Folder(index) => self
                .data
                .video_folders
                .get(index)
                .is_some_and(|folder| folder.count > 0),
            LibraryCard::Media(index) => self.items(page).get(index).is_some(),
        }
    }

    pub fn card_media(&self, page: Page, card: LibraryCard) -> Vec<PathBuf> {
        let Some(path) = self.card_path(page, card) else {
            return Vec::new();
        };
        match card {
            LibraryCard::Folder(_) => self
                .data
                .videos
                .iter()
                .filter(|item| in_folder(&item.path, path))
                .map(|item| item.path.clone())
                .collect(),
            LibraryCard::Media(_) => vec![path.to_owned()],
        }
    }

    pub fn configured_video_folder(&self, index: usize) -> Option<PathBuf> {
        let path = std::path::absolute(self.data.locations[1].get(index)?).ok()?;
        self.data
            .video_folders
            .iter()
            .find(|folder| same_folder(&folder.path, &path))
            .map(|folder| folder.path.clone())
    }

    pub fn parent_folder(&self) -> Option<PathBuf> {
        let current = self.folder.as_ref()?;
        self.data
            .video_folders
            .iter()
            .find(|folder| same_folder(&folder.path, current))?
            .parent
            .clone()
    }
}

fn in_folder(path: &Path, folder: &Path) -> bool {
    path.starts_with(folder)
        || path
            .ancestors()
            .skip(1)
            .any(|parent| same_folder(parent, folder))
}

impl MediaApp {
    pub(crate) fn queue_durations(
        &mut self,
        paths: impl IntoIterator<Item = PathBuf>,
        cx: &mut Context<Self>,
    ) {
        if self.closing {
            return;
        }
        for path in paths {
            if self.browser.duration_queue.len() == 96 {
                break;
            }
            if let std::collections::hash_map::Entry::Vacant(slot) =
                self.browser.durations.entry(path.clone())
            {
                slot.insert(None);
                self.browser.duration_queue.push_back(path);
            }
        }
        self.probe_durations(cx);
    }

    fn probe_durations(&mut self, cx: &mut Context<Self>) {
        while !self.closing && self.browser.duration_active < 2 {
            let Some(path) = self.browser.duration_queue.pop_front() else {
                break;
            };
            let runtime = self.options.runtime.clone();
            let epoch = self.browser.duration_epoch;
            self.browser.duration_active += 1;
            cx.spawn(async move |view, cx| {
                let (path, duration) = cx
                    .background_executor()
                    .spawn(async move {
                        let duration = library::duration(&runtime, &path);
                        (path, duration)
                    })
                    .await;
                let _ = view.update(cx, |view, cx| {
                    view.browser.duration_active -= 1;
                    if epoch == view.browser.duration_epoch && duration.is_some() {
                        view.browser.durations.insert(path, duration);
                        cx.notify();
                    }
                    view.probe_durations(cx);
                });
            })
            .detach();
        }
    }

    pub(crate) fn refresh_libraries(&mut self, cx: &mut Context<Self>) {
        let Some(profile) = self.options.profile.clone() else {
            return;
        };
        if self.browser.scanning {
            self.browser.refresh_again = true;
            return;
        }
        self.browser.scanning = true;
        cx.spawn(async move |view, cx| {
            let loaded = cx
                .background_executor()
                .spawn(async move {
                    let items = |source| {
                        library::list(&profile, source)
                            .map(|paths| paths.into_iter().map(MediaItem::new).collect::<Vec<_>>())
                    };
                    let music = items(Source::Music)?;
                    let videos = items(Source::Video)?;
                    let locations = [
                        library::list(&profile, Source::MusicFolders)?,
                        library::list(&profile, Source::VideoFolders)?,
                    ];
                    let playlists = library::list(&profile, Source::Playlists)?;
                    let video_folders = index_video_folders(&locations[1], &videos);
                    Some(BrowserData {
                        music,
                        videos,
                        locations,
                        playlists,
                        video_folders,
                    })
                })
                .await;
            let _ = view.update(cx, |view, cx| {
                if view.closing {
                    return;
                }
                view.browser.scanning = false;
                // A write or folder change requested a new snapshot. Do not
                // revert selection or publish a list that predates the change.
                if std::mem::take(&mut view.browser.refresh_again) {
                    view.refresh_libraries(cx);
                    return;
                }
                if loaded.is_some()
                    && matches!(
                        view.menu_anchor(),
                        Some(
                            crate::Menu::LibraryCard(_)
                                | crate::Menu::LibraryAddTo
                                | crate::Menu::Playlist(_)
                        )
                    )
                {
                    view.dismiss_menu();
                }
                let browser = &mut view.browser;
                browser.ready = true;
                if let Some(mut data) = loaded {
                    MediaItem::sort(&mut data.music, browser.sort);
                    MediaItem::sort(&mut data.videos, browser.sort);
                    if !browser.selected.is_empty() {
                        let present: HashSet<_> = data
                            .music
                            .iter()
                            .chain(&data.videos)
                            .map(|item| &item.path)
                            .chain(data.video_folders.iter().map(|folder| &folder.path))
                            .collect();
                        browser.selected.retain(|path| present.contains(path));
                    }
                    if browser.folder.as_ref().is_some_and(|path| {
                        !data
                            .video_folders
                            .iter()
                            .any(|folder| same_folder(&folder.path, path))
                    }) {
                        browser.folder = None;
                    }
                    if browser
                        .selected_playlist
                        .as_ref()
                        .is_some_and(|s| !data.playlists.contains(&s.path))
                    {
                        browser.selected_playlist = None;
                    }
                    browser.playlist_revision = browser.playlist_revision.wrapping_add(1);
                    browser.data = data;
                    browser.duration_epoch = browser.duration_epoch.wrapping_add(1);
                    browser.durations.clear();
                    browser.duration_queue.clear();
                    view.queue_thumbnails(cx);
                } else {
                    view.error = Some(view.reports.issue("library", "MediaApp::refresh_libraries", "Could not refresh the library folders."));
                }
                cx.notify();
            });
        })
        .detach();
    }

    pub(crate) fn change_folder(
        &mut self,
        audio: bool,
        path: PathBuf,
        add: bool,
        cx: &mut Context<Self>,
    ) {
        let Some(profile) = &self.options.profile else {
            return;
        };
        if library::set_folder(profile, audio, add, &path) {
            self.refresh_libraries(cx);
        } else {
            self.error = Some(self.reports.issue("library", "MediaApp::change_folder", "Could not update the library folders."));
        }
    }

    pub(crate) fn sort_library(&mut self, order: Sort) {
        self.browser.sort = order;
        MediaItem::sort(&mut self.browser.data.music, order);
        MediaItem::sort(&mut self.browser.data.videos, order);
    }

    pub(crate) fn library_selection(&self, only_selected: bool) -> Vec<PathBuf> {
        let folders = if self.page == Page::Videos && self.browser.folders {
            self.browser
                .visible_folders(&self.library_query)
                .into_iter()
                .map(|index| self.browser.data.video_folders[index].path.as_path())
                .filter(|path| !only_selected || self.browser.selected.contains(*path))
                .collect::<Vec<_>>()
        } else {
            Vec::new()
        };
        self.browser
            .items(self.page)
            .iter()
            .filter(|item| {
                (self.browser.visible(self.page, item, &self.library_query)
                    && (!only_selected || self.browser.selected.contains(&item.path)))
                    || folders.iter().any(|path| in_folder(&item.path, path))
            })
            .map(|item| item.path.clone())
            .collect()
    }

    pub(crate) fn select_all_visible(&mut self) {
        let visible = self
            .browser
            .visible_cards(self.page, &self.library_query)
            .into_iter()
            .filter_map(|card| self.browser.card_path(self.page, card).map(Path::to_owned))
            .collect::<Vec<_>>();
        if visible
            .iter()
            .all(|path| self.browser.selected.contains(path))
        {
            self.browser.selected.clear();
        } else {
            self.browser.selected.extend(visible);
        }
    }

    pub(crate) fn save_queue_profile(&mut self) {
        self.route_work.queue_changed();
        if let Some(profile) = &self.options.profile
            && !library::save_queue(profile, &self.queue)
        {
            self.error = Some(self.reports.issue("library", "MediaApp::save_queue_profile", "Could not save the play queue."));
        }
    }

    pub(crate) fn queue_selection(&mut self, next: bool) {
        let items = self.library_selection(true);
        if items.is_empty() {
            return;
        }
        self.enqueue(items, next);
        self.browser.selected.clear();
    }

    pub(crate) fn enqueue(&mut self, items: Vec<PathBuf>, next: bool) {
        if items.is_empty() {
            return;
        }
        match self.queue.enqueue(items, next) {
            Ok(()) => self.save_queue_profile(),
            Err(message) => self.error = Some(self.reports.ui_error("library", "MediaApp::enqueue", "The selected items could not be queued.", message.into())),
        }
    }

    pub(crate) fn request_playlist(
        &mut self,
        queue: bool,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.browser.draft_playlist = if queue {
            self.queue.to_vec()
        } else if matches!(self.page, Page::Music | Page::Videos) {
            self.library_selection(true)
        } else {
            Vec::new()
        };
        self.show_entry(EntryKind::Playlist, window, cx);
    }

    pub(crate) fn create_owned_playlist(&mut self, title: &str, cx: &mut Context<Self>) -> bool {
        let Some(profile) = &self.options.profile else {
            return false;
        };
        match library::create_playlist(profile, title) {
            Ok(path) => {
                let items = std::mem::take(&mut self.browser.draft_playlist);
                if !items.is_empty()
                    && let Err(error) = library::extend_playlist(profile, &path, &items)
                {
                    self.error = Some(self.reports.ui_error("library", "MediaApp::create_owned_playlist", "The library could not complete playlist creation.", format!("Created the playlist but could not add the items. {error}").into()));
                }
                self.browser.data.playlists.insert(0, path.clone());
                self.browser.playlist_revision = self.browser.playlist_revision.wrapping_add(1);
                self.browser.refresh_again |= self.browser.scanning;
                self.page = Page::Playlists;
                self.now_playing = false;
                self.browser.selected.clear();
                self.clear_search();
                self.read_playlist(path, PlaylistAction::Select, cx);
                true
            }
            Err(error) => {
                self.error = Some(self.reports.ui_error("library", "MediaApp::create_owned_playlist", "The library could not complete playlist creation.", error.into()));
                false
            }
        }
    }

    pub(crate) fn playlist_action(
        &mut self,
        row: PlaylistRow,
        action: PlaylistAction,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self.page != Page::Playlists || self.now_playing {
            return;
        }
        let Some(path) = self.browser.playlist_path(row).cloned() else {
            return;
        };
        if !library::playlist_matches(&path, &self.library_query)
            || (action != PlaylistAction::Select && self.browser.playlist_selection(row).is_none())
        {
            return;
        }
        if action == PlaylistAction::AddFiles {
            self.open_picker(Picker::PlaylistFiles, window, cx);
        } else {
            self.read_playlist(path, action, cx);
        }
    }

    fn read_playlist(&mut self, path: PathBuf, action: PlaylistAction, cx: &mut Context<Self>) {
        // Read the file again before acting. A stale preview must not replace
        // the queue if the playlist has changed or is no longer readable.
        let request = self.open_request;
        let file = path.clone();
        let read = cx.spawn(async move |view, cx| {
            let result = cx
                .background_executor()
                .spawn(async move { library::owned_playlist_entries(&file) })
                .await;
            let _ = view.update(cx, |view, cx| {
                let Some(selected) = &mut view.browser.selected_playlist else {
                    return;
                };
                selected.count = Some(result.as_ref().map(Vec::len).map_err(|e| *e));
                cx.notify();
                if view.closing
                    || view.now_playing
                    || view.page != Page::Playlists
                    || request != view.open_request
                    || !selected.playable()
                {
                    return;
                }
                if let Ok(items) = result {
                    match action {
                        PlaylistAction::Play => view.open(items, cx),
                        PlaylistAction::Enqueue => {
                            let length = view.queue.len() + items.len();
                            view.enqueue(items, false);
                            if let Some(selected) = &mut view.browser.selected_playlist {
                                selected.queued = view.queue.len() == length;
                            }
                        }
                        _ => {}
                    }
                }
            });
        });
        self.browser.selected_playlist = Some(SelectedPlaylist {
            path,
            count: None,
            queued: false,
            _read: read,
        });
    }

    pub(crate) fn add_playlist_entries(
        &mut self,
        path: PathBuf,
        entries: &[PathBuf],
        cx: &mut Context<Self>,
    ) {
        if let Some(profile) = &self.options.profile {
            if let Err(error) = library::extend_playlist(profile, &path, entries) {
                self.error = Some(self.reports.ui_error("library", "MediaApp::add_playlist_entries", "The library could not append the selected items.", error.into()));
            } else {
                self.browser.selected.clear();
                if self.page == Page::Playlists {
                    self.read_playlist(path, PlaylistAction::Select, cx);
                }
            }
        }
    }

    pub(crate) fn toggle_history(&mut self) {
        let enabled = !self.browser.remember;
        if let Some(profile) = &self.options.profile
            && library::remember_recent(profile, Some(enabled)).is_none()
        {
            self.error = Some(self.reports.issue("library", "MediaApp::toggle_history", "Could not save the recent media preference."));
            return;
        }
        self.browser.remember = enabled;
        if !enabled {
            self.recent.clear();
        }
    }
}

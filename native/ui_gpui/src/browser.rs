use std::{
    collections::{BTreeMap, HashMap, HashSet, VecDeque},
    path::{Path, PathBuf},
};

use gpui::{Context, Window};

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
    pub selected_playlist: Option<PathBuf>,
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
            durations: HashMap::new(),
            duration_queue: VecDeque::new(),
            duration_active: 0,
            duration_epoch: 0,
            draft_playlist: Vec::new(),
        }
    }
}

impl Browser {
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
                if loaded.is_some()
                    && matches!(view.menu_anchor(), Some(crate::Menu::LibraryCard(_)))
                {
                    view.dismiss_menu();
                }
                let browser = &mut view.browser;
                browser.scanning = false;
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
                        .is_some_and(|path| !data.playlists.contains(path))
                    {
                        browser.selected_playlist = None;
                    }
                    browser.data = data;
                    browser.duration_epoch = browser.duration_epoch.wrapping_add(1);
                    browser.durations.clear();
                    browser.duration_queue.clear();
                    view.queue_thumbnails(cx);
                } else {
                    view.error = Some("Could not refresh the library folders.".into());
                }
                if std::mem::take(&mut view.browser.refresh_again) && !view.closing {
                    view.refresh_libraries(cx);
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
            self.error = Some("Could not update the library folders.".into());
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
        if let Some(profile) = &self.options.profile
            && !library::save_queue(profile, &self.queue)
        {
            self.error = Some("Could not save the play queue.".into());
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

    pub(crate) fn enqueue(&mut self, mut items: Vec<PathBuf>, next: bool) {
        if items.is_empty() {
            return;
        }
        let at = if next {
            items.retain(|path| self.current.as_ref() != Some(path));
            let scheduled: HashSet<_> = items.iter().collect();
            self.queue.retain(|path| !scheduled.contains(path));
            self.current
                .as_ref()
                .and_then(|current| self.queue.iter().position(|path| path == current))
                .map_or(0, |position| position + 1)
        } else {
            let queued: HashSet<_> = self.queue.iter().collect();
            items.retain(|path| !queued.contains(path));
            self.queue.len()
        };
        self.queue.splice(at..at, items);
        self.save_queue_profile();
    }

    pub(crate) fn request_playlist(
        &mut self,
        queue: bool,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.browser.draft_playlist = if queue {
            self.queue.clone()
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
                    self.error = Some(error.into());
                }
                self.browser.selected_playlist = Some(path);
                self.page = Page::Playlists;
                self.now_playing = false;
                self.browser.selected.clear();
                self.clear_search();
                self.refresh_libraries(cx);
                true
            }
            Err(error) => {
                self.error = Some(error.into());
                false
            }
        }
    }

    pub(crate) fn select_playlist(&mut self, path: PathBuf, play: bool, cx: &mut Context<Self>) {
        self.browser.selected_playlist = Some(path.clone());
        if play {
            if let Some(files) = library::playlist_entries(&path) {
                self.open(files, cx);
            } else {
                self.error = Some("This playlist has no playable entries.".into());
            }
        }
    }

    pub(crate) fn add_playlist_entries(&mut self, path: PathBuf, entries: &[PathBuf]) {
        if let Some(profile) = &self.options.profile {
            if let Err(error) = library::extend_playlist(profile, &path, entries) {
                self.error = Some(error.into());
            } else {
                self.browser.selected.clear();
            }
        }
    }

    pub(crate) fn add_playlist_files(&mut self, window: &Window, cx: &mut Context<Self>) {
        if self.browser.selected_playlist.is_some() {
            self.open_picker(Picker::PlaylistFiles, window, cx);
        }
    }

    pub(crate) fn toggle_history(&mut self) {
        let enabled = !self.browser.remember;
        if let Some(profile) = &self.options.profile
            && library::remember_recent(profile, Some(enabled)).is_none()
        {
            self.error = Some("Could not save the recent media preference.".into());
            return;
        }
        self.browser.remember = enabled;
        if !enabled {
            self.recent.clear();
        }
    }
}

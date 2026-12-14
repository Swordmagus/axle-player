#![forbid(unsafe_code)]

use std::{
    cell::RefCell,
    collections::HashSet,
    ops::Range,
    time::Instant,
    path::{Path, PathBuf},
};

use gpui::{Context, Task, Window};
use media_player_client::queue::{MAX_ENTRIES, PlayQueue};

use crate::{
    EntryKind, MediaApp, Page, Picker,
    library::{self, MediaItem, Sort},
};

#[path = "browser/folders.rs"]
mod folders;
#[path = "browser/durations.rs"]
mod durations;
#[path = "browser/projection.rs"]
mod projection;
pub use projection::{CardRow, LocationRow, QueueRow};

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
    Folder(CardRow),
    Media(CardRow),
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

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum QueueEdit {
    NoChange,
    Rejected,
    Local,
    Saved,
}

impl QueueEdit {
    fn applied(self) -> bool {
        matches!(self, Self::Local | Self::Saved)
    }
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
    parent: Option<usize>,
    pub title: String,
    direct_count: usize,
    pub count: usize,
}

pub fn same_folder(a: &Path, b: &Path) -> bool {
    folders::same(a, b)
}

#[derive(Default)]
pub struct BrowserData {
    pub music: Vec<MediaItem>,
    pub videos: Vec<MediaItem>,
    pub locations: [Vec<PathBuf>; 2],
    pub playlists: Vec<PathBuf>,
    pub video_folders: folders::Index,
}

pub struct Browser {
    pub data: BrowserData,
    caches_parked: bool,
    gallery_cache: RefCell<projection::GalleryCache>,
    queue_cache: projection::QueueCache,
    published_viewport: Option<(u64, usize, usize)>,
    deferred_probe: bool,
    pub(crate) render_sequence: u64,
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
    locations_revision: u64,
    durations: durations::Durations,
    pending_viewport: Option<(u64, Range<usize>)>,
    duration_retry: Option<(Instant, Task<()>)>,
    draft_playlist: Vec<PathBuf>,
}

impl Default for Browser {
    fn default() -> Self {
        Self {
            data: BrowserData::default(),
            caches_parked: false,
            gallery_cache: RefCell::default(),
            queue_cache: projection::QueueCache::default(),
            published_viewport: None,
            deferred_probe: false,
            render_sequence: 0,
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
            locations_revision: 0,
            durations: durations::Durations::default(),
            pending_viewport: None,
            duration_retry: None,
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

    fn visible_folders(&self, current: Option<usize>, query: &str) -> Vec<usize> {
        if self.folder.is_some() && current.is_none() { return Vec::new(); }
        let mut folders = self
            .data
            .video_folders
            .iter()
            .enumerate()
            .filter_map(|(index, folder)| {
                let at_level = current == folder.parent;
                (at_level && (query.is_empty() || folder.title.to_lowercase().contains(query)))
                    .then_some(index)
            })
            .collect::<Vec<_>>();
        if self.sort == Sort::Descending {
            folders.reverse();
        }
        folders
    }

    pub fn card_path(&self, page: Page, card: LibraryCard) -> Option<&Path> {
        if !self.valid_card(page, card) {
            return None;
        }
        match card {
            LibraryCard::Folder(row) => self
                .data
                .video_folders
                .get(row.index)
                .map(|folder| folder.path.as_path()),
            LibraryCard::Media(row) => {
                self.items(page).get(row.index).map(|item| item.path.as_path())
            }
        }
    }

    pub fn card_has_media(&self, page: Page, card: LibraryCard) -> bool {
        if !self.valid_card(page, card) {
            return false;
        }
        match card {
            LibraryCard::Folder(row) => self
                .data
                .video_folders
                .get(row.index)
                .is_some_and(|folder| folder.count > 0),
            LibraryCard::Media(row) => self.items(page).get(row.index).is_some(),
        }
    }

    pub fn card_media(&self, page: Page, card: LibraryCard) -> Vec<PathBuf> {
        let Some(path) = self.card_path(page, card) else {
            return Vec::new();
        };
        match card {
            LibraryCard::Folder(row) => {
                let folders = &self.data.video_folders;
                let selected = folders.descendants([row.index]);
                self.data.videos.iter()
                    .filter(|item| folders.media_parent(&item.path).is_some_and(|id| selected[id]))
                    .map(|item| item.path.clone())
                    .collect()
            }
            LibraryCard::Media(_) => vec![path.to_owned()],
        }
    }

    pub fn parent_folder(&self) -> Option<PathBuf> {
        let current = self.folder.as_ref()?;
        let folders = &self.data.video_folders;
        let parent = folders[folders.find(current)?].parent?;
        Some(folders[parent].path.clone())
    }
}

impl Browser {
    pub fn duration(&self, path: &Path) -> Option<u64> {
        self.durations.duration(path)
    }

    pub fn clear_viewport(&mut self) {
        self.durations.viewport(Vec::new());
        self.duration_retry = None;
        self.pending_viewport = None;
        self.published_viewport = None;
        self.deferred_probe = false;
    }

    fn schedule_viewport(&mut self, revision: u64, range: Range<usize>) -> bool {
        // A changed measurement may already be pending. Even when the final
        // request matches the last publication it must replace that measurement.
        if self.pending_viewport.is_none()
            && self.published_viewport == Some((revision, range.start, range.end))
        {
            return false;
        }
        self.pending_viewport.replace((revision, range)).is_none()
    }
}

impl MediaApp {
    pub(crate) fn queue_durations(
        &mut self,
        revision: u64,
        range: Range<usize>,
        cx: &mut Context<Self>,
    ) {
        // GPUI first measures an arbitrary row, then requests the visible
        // range. Keep only the last range from each render pass.
        if self.closing || self.now_playing ||
            !self.browser.schedule_viewport(revision, range)
        {
            return;
        }
        let weak = cx.weak_entity();
        cx.defer(move |cx| {
            let _ = weak.update(cx, |view, cx| {
                let Some((revision, range)) = view.browser.pending_viewport.take() else { return };
                if view.closing || view.now_playing || !matches!(view.page, Page::Music | Page::Videos) {
                    view.browser.clear_viewport();
                    return;
                }
                let browser = &mut view.browser;
                let cards = browser.visible_cards(view.page, &view.library_query);
                if revision != cards.revision || range.end > cards.len() { return; }
                let key = (revision, range.start, range.end);
                let deferred = std::mem::take(&mut browser.deferred_probe);
                if browser.published_viewport.replace(key) == Some(key) {
                    // A timer or native completion can arrive during prepaint.
                    if deferred {
                        view.probe_durations(cx);
                    }
                    return;
                }
                if view.options.trace.is_some() {
                    browser.render_sequence = browser.render_sequence.wrapping_add(1);
                    let root = if !browser.folders || view.page != Page::Videos {
                        "off".to_owned()
                    } else if let Some(folder) = &browser.folder {
                        browser.data.locations[1].iter()
                            .position(|path| same_folder(path, folder))
                            .map_or_else(|| "nested".to_owned(), |index| index.to_string())
                    } else {
                        "all".to_owned()
                    };
                    let ids = cards.range(range.clone()).map(|card| match card {
                        LibraryCard::Folder(row) => format!("F{}",row.index),
                        LibraryCard::Media(row) => format!("M{}",row.index),
                    }).collect::<Vec<_>>().join(",");
                    view.options.record(&format!(
                        "library-render seq={} revision={revision} root={root} cards={ids}",
                        browser.render_sequence
                    ));
                }
                let visible = cards.range(range).filter_map(|card| match card {
                    LibraryCard::Media(row) => browser.items(view.page).get(row.index)
                        .map(|item| (item.path.clone(), item.modified)),
                    LibraryCard::Folder(_) => None,
                }).take(durations::MAX_VISIBLE).collect();
                browser.durations.publish(visible, Instant::now());
                view.probe_durations(cx);
            });
        });
    }

    fn probe_durations(&mut self, cx: &mut Context<Self>) {
        if self.closing || self.now_playing || !matches!(self.page, Page::Music | Page::Videos) {
            self.browser.clear_viewport();
            return;
        }
        if self.browser.pending_viewport.is_some() {
            self.browser.deferred_probe = true;
            return;
        }
        while let Some((path, modified, cancelled)) = self.browser.durations.next(Instant::now()) {
            let runtime = self.options.runtime.clone();
            cx.spawn(async move |view, cx| {
                let (path, duration) = cx.background_executor().spawn(async move {
                    let duration = if cancelled.load(std::sync::atomic::Ordering::Relaxed) {
                        None
                    } else {
                        library::duration(&runtime, &path)
                    };
                    (path, duration)
                }).await;
                let _ = view.update(cx, |view, cx| {
                    if view.browser.durations.finish(path, modified, duration, Instant::now())
                        && !view.closing && !view.now_playing
                    {
                        cx.notify();
                    }
                    view.probe_durations(cx);
                });
            }).detach();
        }
        let deadline = self.browser.durations.retry_deadline();
        if deadline != self.browser.duration_retry.as_ref().map(|(at, _)| *at) {
            self.browser.duration_retry = deadline.map(|at| {
                let timer = cx.spawn(async move |view, cx| {
                    cx.background_executor().timer(at.saturating_duration_since(Instant::now())).await;
                    let _ = view.update(cx, |view, cx| {
                        view.browser.duration_retry = None;
                        view.probe_durations(cx);
                    });
                });
                (at, timer)
            });
        }
    }

    // The gallery and Home covers are never displayed in Now Playing. Release
    // their decoded pixels and GPUI atlas entries once, on the transition.
    // A later return requests the same source-quality thumbnails on demand.
    pub(crate) fn sync_library_cache(&mut self, cx: &mut Context<Self>) {
        if self.now_playing || !matches!(self.page, Page::Music | Page::Videos)
            || self.browser.visible_cards(self.page, &self.library_query).len() == 0
        {
            self.browser.clear_viewport();
        }
        if !self.now_playing && self.thumbnail_policy.may_need_trim() {
            let weak = cx.weak_entity();
            cx.defer(move |cx| {
                let _ = weak.update(cx, |view, cx| {
                    if view.closing || view.now_playing {
                        return;
                    }
                    let visible = !view.thumbnail_requests.visible.is_empty();
                    for path in view.thumbnail_policy.trim_offscreen(visible) {
                        if let Some(Some(image)) = view.thumbnails.remove(&path) {
                            cx.drop_image(image, None);
                        }
                    }
                });
            });
        }
        if self.browser.caches_parked == self.now_playing {
            return;
        }
        self.browser.caches_parked = self.now_playing;
        if !self.now_playing {
            return;
        }
        self.browser.release_projections();
        self.trace_thumbnails();
        // Do not permit an old thumbnail task to publish if the user switches
        // pages again while it runs. Its slot stays occupied until completion.
        self.thumbnail_requests.epoch = self.thumbnail_requests.epoch.wrapping_add(1);
        self.thumbnail_policy = Default::default();
        if !self.thumbnails.is_empty() {
            let retired = std::mem::take(&mut self.thumbnails);
            // During render the current window is absent from App.windows.
            // Defer until its atlas is reachable too.
            cx.defer(move |cx| {
                for image in retired.into_values().flatten() {
                    cx.drop_image(image, None);
                }
            });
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
        let scan_sort = self.browser.sort;
        cx.spawn(async move |view, cx| {
            let loaded = cx
                .background_executor()
                .spawn(async move {
                    let snapshot = library::snapshot_items(&profile)?;
                    let mut music = snapshot.music;
                    let mut videos = snapshot.videos;
                    let locations = snapshot.locations;
                    let playlists = snapshot.playlists;
                    let video_folders = folders::index(&locations[1], &videos);
                    // Keep large, comparator-heavy sorts off the UI thread.
                    MediaItem::sort(&mut music, scan_sort);
                    MediaItem::sort(&mut videos, scan_sort);
                    let warning = snapshot.partial.then(|| {
                        let suffix = if snapshot.truncated {
                            " The scan reached its limit. Choose fewer or smaller folders."
                        } else {
                            " Check folder access or reconnect the drive and refresh."
                        };
                        format!("Showing partial library results. Unavailable locations: {}.{suffix}", snapshot.unavailable)
                    });
                    Some((BrowserData {
                        music,
                        videos,
                        locations,
                        playlists,
                        video_folders,
                    }, warning))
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
                                | crate::Menu::LibraryFolders
                                | crate::Menu::Playlist(_)
                        )
                    )
                {
                    view.dismiss_menu();
                }
                let browser = &mut view.browser;
                browser.ready = true;
                if let Some((mut data, warning)) = loaded {
                    if let Some(warning) = warning {
                        view.error = Some(view.reports.ui_error(
                            "library", "MediaApp::refresh_libraries",
                            "The library scan returned partial results.", warning.into(),
                        ));
                    }
                    if scan_sort != browser.sort {
                        MediaItem::sort(&mut data.music, browser.sort);
                        MediaItem::sort(&mut data.videos, browser.sort);
                    }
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
                        data.video_folders.find(path).is_none()
                    }) {
                        browser.folder = None;
                        browser.selected.clear();
                    }
                    if browser
                        .selected_playlist
                        .as_ref()
                        .is_some_and(|s| !data.playlists.contains(&s.path))
                    {
                        browser.selected_playlist = None;
                    }
                    browser.playlist_revision = browser.playlist_revision.wrapping_add(1);
                    browser.locations_revision = browser.locations_revision.wrapping_add(1);
                    browser.invalidate_gallery();
                    browser.data = data;
                    browser.durations.refresh(browser.data.music.iter().chain(&browser.data.videos)
                        .map(|item| (item.path.as_path(), item.modified)));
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
        if self.browser.sort == order {
            return;
        }
        self.browser.invalidate_gallery();
        self.browser.sort = order;
        MediaItem::sort(&mut self.browser.data.music, order);
        MediaItem::sort(&mut self.browser.data.videos, order);
    }

    pub(crate) fn library_selection(&self, only_selected: bool) -> Vec<PathBuf> {
        self.browser.selection(self.page, &self.library_query, only_selected)
    }

    pub(crate) fn select_all_visible(&mut self) {
        let visible = self
            .browser
            .visible_cards(self.page, &self.library_query)
            .iter()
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

    // Explicit edits commit the displayed order, playback cursor and pending
    // promotions together. A rejected save leaves retrying the same selection
    // safe even when some paths already occur more than once in this queue.
    fn commit_queue_edit(&mut self, candidate: PlayQueue) -> QueueEdit {
        if !self.flush_profile() {
            return QueueEdit::Rejected;
        }
        let outcome = if let Some(profile) = &self.options.profile {
            if !library::save_queue(profile, &candidate) {
                self.error = Some(self.reports.issue(
                    "library",
                    "MediaApp::commit_queue_edit",
                    "Could not save the play queue. The queue is unchanged. Check profile access and try again.",
                ));
                return QueueEdit::Rejected;
            }
            QueueEdit::Saved
        } else {
            QueueEdit::Local
        };
        self.route_work.queue_changed();
        self.browser.queue_changed();
        self.queue = candidate;
        outcome
    }

    pub(crate) fn clear_queue_profile(&mut self) {
        let mut candidate = self.queue.clone();
        candidate.clear();
        self.commit_queue_edit(candidate);
    }

    pub(crate) fn queue_selection(&mut self, next: bool) {
        let items = self.library_selection(true);
        if self.enqueue(items, next).applied() {
            self.browser.selected.clear();
        }
    }

    pub(crate) fn enqueue(&mut self, items: Vec<PathBuf>, next: bool) -> QueueEdit {
        if items.is_empty() {
            return QueueEdit::NoChange;
        }
        let mut candidate = self.queue.clone();
        if let Err(message) = candidate.enqueue(items, next) {
            let available = MAX_ENTRIES.saturating_sub(self.queue.len());
            let plural = if available == 1 { "" } else { "s" };
            self.error = Some(self.reports.ui_error(
                "library",
                "MediaApp::enqueue",
                "The selected items could not be queued.",
                format!("{message} {available} slot{plural} available. Select fewer items or free space and try again.").into(),
            ));
            return QueueEdit::Rejected;
        }
        self.commit_queue_edit(candidate)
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
                            let outcome = view.enqueue(items, false);
                            if let Some(selected) = &mut view.browser.selected_playlist {
                                selected.queued = outcome.applied();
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
        if !self.flush_profile() {
            return;
        }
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

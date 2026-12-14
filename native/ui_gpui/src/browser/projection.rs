//! A row is an index in a particular source revision, never its visual rank.
//! This distinguishes duplicate queue paths and lets a delayed command fail
//! closed when the underlying vector has been replaced or reordered.
use std::{
    cell::RefCell,
    ops::Range,
    path::PathBuf,
    rc::Rc,
};

use super::{Browser, LibraryCard, Page, Sort};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct LocationRow {
    audio: bool,
    index: usize,
    revision: u64,
}

impl LocationRow {
    pub fn element_id(self) -> u64 {
        (self.revision << 32) | ((self.index as u64) << 1) | u64::from(self.audio)
    }
}

impl Browser {
    pub fn location_row(&self, audio: bool, index: usize) -> LocationRow {
        LocationRow { audio, index, revision: self.locations_revision }
    }

    pub fn location_path(&self, audio: bool, row: LocationRow) -> Option<&PathBuf> {
        if audio != row.audio || row.revision != self.locations_revision {
            return None;
        }
        self.data.locations[usize::from(!audio)].get(row.index)
    }

    pub fn show_folder(&mut self, row: Option<LocationRow>) {
        // A stale row is different from a deliberate "All folders" action.
        self.folder = match row {
            None => None,
            Some(row) => {
                let Some(path) = self.location_path(false, row)
                    .and_then(|path| std::path::absolute(path).ok())
                else { return };
                let folders = &self.data.video_folders;
                let Some(id) = folders.find(&path) else { return };
                Some(folders[id].path.clone())
            }
        };
        self.selected.clear();
        self.invalidate_gallery();
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct QueueRow {
    pub(crate) slot: usize,
    revision: u64,
}

impl QueueRow {
    pub fn element_id(self) -> u64 {
        (self.revision << 32) | self.slot as u64
    }
}

#[derive(Clone, Debug)]
pub struct QueueProjection {
    revision: u64,
    count: usize,
    slots: Option<Rc<[usize]>>,
}

impl QueueProjection {
    pub fn len(&self) -> usize {
        self.count
    }

    pub fn is_empty(&self) -> bool {
        self.count == 0
    }

    pub fn row(&self, visible: usize) -> QueueRow {
        QueueRow {
            revision: self.revision,
            slot: self.slots.as_ref().map_or(visible, |slots| slots[visible]),
        }
    }
}

#[derive(Default)]
pub(super) struct QueueCache {
    revision: u64,
    // The common empty search takes a direct range and needs no title index.
    titles: RefCell<Vec<String>>,
    filtered: RefCell<Option<(String, QueueProjection)>>,
}

impl Browser {
    pub fn queue_revision(&self) -> u64 {
        self.queue_cache.revision
    }

    pub fn queue_changed(&mut self) {
        let cache = &mut self.queue_cache;
        cache.revision = cache.revision.wrapping_add(1);
        cache.titles.get_mut().clear();
        *cache.filtered.get_mut() = None;
    }

    pub(super) fn release_projections(&mut self) {
        self.invalidate_gallery();
        // Dropping computed search data does not change slot identity.
        let cache = &mut self.queue_cache;
        *cache.titles.get_mut() = Vec::new();
        *cache.filtered.get_mut() = None;
    }

    pub fn queue_slot(&self, row: QueueRow) -> Option<usize> {
        (row.revision == self.queue_cache.revision).then_some(row.slot)
    }

    pub fn queue_projection(&self, entries: &[PathBuf], query: &str) -> QueueProjection {
        let cache = &self.queue_cache;
        let revision = cache.revision;
        if query.is_empty() {
            return QueueProjection { revision, count: entries.len(), slots: None };
        }
        let mut filtered = cache.filtered.borrow_mut();
        if let Some((term, projection)) = filtered.as_ref()
            && term == query
        {
            return projection.clone();
        }
        let mut titles = cache.titles.borrow_mut();
        if titles.is_empty() {
            titles.extend(entries.iter().map(|path| crate::media_title(path).to_lowercase()));
        }
        let slots: Rc<[usize]> = titles.iter().enumerate()
            .filter_map(|(slot, title)| title.contains(query).then_some(slot))
            .collect();
        let projection = QueueProjection { revision, count: slots.len(), slots: Some(slots) };
        *filtered = Some((query.into(), projection.clone()));
        projection
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct CardRow {
    pub(crate) index: usize,
    revision: u64,
}

impl LibraryCard {
    pub fn element_id(self) -> u64 {
        let (Self::Media(row) | Self::Folder(row)) = self;
        (row.revision << 32) | ((row.index as u64) << 1) | u64::from(matches!(self, Self::Folder(_)))
    }
}

#[derive(Clone)]
pub struct Cards {
    pub revision: u64,
    count: usize,
    rows: Option<Rc<[LibraryCard]>>,
}

impl Cards {
    pub fn len(&self) -> usize { self.count }

    pub fn range(&self, range: Range<usize>) -> impl Iterator<Item = LibraryCard> + '_ {
        range.map(|index| match &self.rows {
            Some(rows) => rows[index],
            None => LibraryCard::Media(CardRow { index, revision: self.revision }),
        })
    }

    pub fn iter(&self) -> impl Iterator<Item = LibraryCard> + '_ {
        self.range(0..self.len())
    }
}

struct Gallery {
    page: Page,
    sort: Sort,
    folders: bool,
    folder: Option<PathBuf>,
    query: String,
    cards: Cards,
}

impl Gallery {
    fn matches(&self, browser: &Browser, page: Page) -> bool {
        self.page == page && self.sort == browser.sort
            && self.folders == browser.folders && self.folder == browser.folder
    }
}

#[derive(Default)]
pub(super) struct GalleryCache {
    revision: u64,
    gallery: Option<Gallery>,
}

impl Browser {
    pub fn invalidate_gallery(&mut self) {
        self.gallery_cache.get_mut().gallery = None;
        self.clear_viewport();
    }

    pub(super) fn valid_card(&self, page: Page, card: LibraryCard) -> bool {
        let (LibraryCard::Media(row) | LibraryCard::Folder(row)) = card;
        self.gallery_cache.borrow().gallery.as_ref().is_some_and(|gallery| {
            row.revision == gallery.cards.revision && gallery.matches(self, page)
        })
    }

    pub fn visible_cards(&self, page: Page, query: &str) -> Cards {
        let mut cache = self.gallery_cache.borrow_mut();
        if let Some(gallery) = cache.gallery.as_ref()
            && gallery.matches(self, page) && gallery.query == query
        {
            return gallery.cards.clone();
        }
        cache.revision = cache.revision.wrapping_add(1);
        let revision = cache.revision;
        let items = self.items(page);
        let folder_view = page == Page::Videos && self.folders;
        let cards = if query.is_empty() && !folder_view {
            Cards { revision, count: items.len(), rows: None }
        } else {
            let index = &self.data.video_folders;
            let current = self.folder.as_ref().and_then(|path| index.find(path));
            let folders = if folder_view { self.visible_folders(current, query) } else { Vec::new() };
            // The top level and branches containing only folders never need
            // to walk the media vector. Count before filtering by search so
            // later matches in a partially filtered directory remain visible.
            let limit = if folder_view {
                current.map_or(0, |id| index[id].direct_count)
            } else {
                items.len()
            };
            let rows: Rc<[LibraryCard]> = folders.into_iter()
                .map(|index| LibraryCard::Folder(CardRow { index, revision }))
                .chain(items.iter().enumerate()
                    .filter(|(_, item)| !folder_view || index.media_parent(&item.path) == current)
                    .take(limit)
                    .filter(|(_, item)| item.matches(query))
                    .map(|(slot, _)| LibraryCard::Media(CardRow { index: slot, revision })))
                .collect();
            Cards { revision, count: rows.len(), rows: Some(rows) }
        };
        cache.gallery = Some(Gallery {
            page, sort: self.sort, folders: self.folders,
            folder: self.folder.clone(), query: query.into(), cards: cards.clone(),
        });
        cards
    }

    pub(super) fn selection(&self, page: Page, query: &str, only_selected: bool) -> Vec<PathBuf> {
        let cards = self.visible_cards(page, query);
        let items = self.items(page);
        let folders = &self.data.video_folders;
        let mut rows = cards.iter().peekable();
        let mut roots = Vec::new();
        // Folder rows precede media, and media retain source order. For a
        // filtered view with no selected folders, visit only matching rows.
        while let Some(LibraryCard::Folder(row)) = rows.peek().copied() {
            rows.next();
            if !only_selected || self.selected.contains(&folders[row.index].path) {
                roots.push(row.index);
            }
        }
        let mut direct = rows.filter_map(|card| match card {
            LibraryCard::Media(row) if !only_selected || self.selected.contains(&items[row.index].path) => Some(row.index),
            _ => None,
        }).peekable();
        if roots.is_empty() {
            return direct.map(|i| items[i].path.clone()).collect();
        }
        let nested = folders.descendants(roots);
        // Each sorted item contributes at most once, including overlapping roots.
        items.iter().enumerate()
            .filter(|&(i, item)| {
                direct.next_if_eq(&i).is_some()
                    || folders.media_parent(&item.path).is_some_and(|id| nested[id])
            })
            .map(|(_, item)| item.path.clone())
            .collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::library::MediaItem;

    #[test]
    fn unchanged_prepaint_reuses_publication_and_overrides_measurement() {
        let mut browser = Browser { published_viewport: Some((2, 24, 48)), ..Browser::default() };
        for _ in 0..1_000 {
            assert!(!browser.schedule_viewport(2, 24..48));
        }
        assert!(browser.pending_viewport.is_none());
        assert!(browser.schedule_viewport(2, 0..6));
        assert!(!browser.schedule_viewport(2, 24..48));
        assert_eq!(browser.pending_viewport.take(), Some((2, 24..48)));
        assert!(browser.schedule_viewport(3, 24..48));
        browser.clear_viewport();
        assert!(browser.schedule_viewport(2, 24..48));
    }

    #[test]
    fn mixed_folder_selection_merges_direct_and_nested_matches_in_source_order() {
        let root = std::path::absolute("mixed-folder-test").unwrap();
        let child = root.join("nested");
        let mut browser = Browser { folders: true, folder: Some(root.clone()), ..Browser::default() };
        let paths = [root.join("first.mp4"), child.join("child.mp4"), root.join("last.mp4")];
        browser.data.videos = paths.iter().cloned().map(MediaItem::new).collect();
        browser.data.video_folders = super::super::folders::index(
            std::slice::from_ref(&root), &browser.data.videos,
        );
        let page = Page::Videos;
        assert_eq!(browser.selection(page, "", false), paths);
        assert_eq!(browser.selection(page, "last", false), paths[2..]);
        browser.selected.extend([child, paths[2].clone()]);
        assert_eq!(browser.selection(page, "", true), paths[1..]);
        assert_eq!(browser.selection(page, "last", true), paths[2..]);
        assert!(browser.selection(page, "first", true).is_empty());
        browser.folder = None;
        assert_eq!(browser.visible_cards(page, "").len(), 1);
        assert_eq!(browser.selection(page, "", false), paths);
    }

    #[test]
    fn five_thousand_videos_keep_folder_navigation_and_sorted_selection() {
        let root = std::path::absolute("gallery-parent").unwrap();
        let mut browser = Browser { folders: true, ..Browser::default() };
        // Construct one metadata fixture and reuse it without opening 5,000 paths.
        let item = MediaItem::new(root.join("clip.mp4"));
        browser.data.videos = (0..5_000).map(|n| {
            let mut row = item.clone();
            row.path = root.join(format!("series-{:03}", n % 250))
                .join("season").join(format!("{n:04}.mp4"));
            row
        }).collect();
        browser.data.locations[1] = vec![root.clone(), root.join("SERIES-001")];
        browser.data.video_folders = super::super::folders::index(
            &browser.data.locations[1], &browser.data.videos,
        );
        let page = Page::Videos;
        browser.show_folder(Some(browser.location_row(false, 0)));
        assert_eq!(browser.visible_cards(page, "").len(), 250);
        assert_eq!(browser.selection(page, "", false).len(), 5_000);
        let row = browser.visible_cards(page, "series-001").iter().next().unwrap();
        let series = browser.card_path(page, row).unwrap().to_owned();
        browser.selected.insert(series.clone());
        let chosen = browser.selection(page, "", true);
        assert_eq!(chosen.len(), 20);
        assert_eq!(chosen[0], browser.data.videos[1].path);
        browser.show_folder(Some(browser.location_row(false, 1)));
        assert_eq!(browser.parent_folder(), Some(root));
        let season = browser.visible_cards(page, "").iter().next().unwrap();
        browser.folder = Some(browser.card_path(page, season).unwrap().to_owned());
        assert_eq!(browser.parent_folder(), Some(series));
        browser.data.videos.reverse();
        browser.invalidate_gallery();
        assert_eq!(browser.selection(page, "", false), chosen.into_iter().rev().collect::<Vec<_>>());
    }

    #[test]
    fn old_folder_targets_neither_remove_nor_browse_a_replacement() {
        let mut browser = Browser::default();
        let a = std::path::absolute("A").unwrap();
        let b = std::path::absolute("B").unwrap();
        browser.data.locations = [vec![b.clone()], vec![a.clone(), b.clone()]];
        browser.data.video_folders = super::super::folders::index(&browser.data.locations[1], &[]);
        let row = browser.location_row(false, 0);
        assert_eq!(browser.location_path(false, row), Some(&a));
        assert_eq!(browser.location_path(true, row), None);
        browser.show_folder(Some(row));
        assert_eq!(browser.folder, Some(a.clone()));
        browser.selected.insert(a.clone());
        browser.data.locations[1].reverse();
        browser.locations_revision += 1;
        assert_eq!(browser.location_path(false, row), None);
        browser.show_folder(Some(row));
        assert_eq!(browser.folder, Some(a.clone()));
        assert!(browser.selected.contains(&a));
        browser.show_folder(Some(browser.location_row(false, 0)));
        assert_eq!(browser.folder, Some(b));
        assert!(browser.selected.is_empty());
        browser.show_folder(None);
        assert!(browser.folder.is_none());
    }

    #[test]
    fn duplicate_slots_survive_filtering_and_expire_on_promotion() {
        let mut browser = Browser::default();
        let entries = vec!["A.mp4".into(), "B.mp4".into(), "A.mp4".into()];
        let rows = browser.queue_projection(&entries, "a");
        let duplicate = rows.row(1);
        assert_eq!(browser.queue_slot(duplicate), Some(2));
        assert_eq!(browser.queue_slot(rows.row(0)), Some(0));
        browser.queue_changed();
        assert_eq!(browser.queue_slot(duplicate), None);
        let reordered = vec!["A.mp4".into(), "A.mp4".into(), "B.mp4".into()];
        assert_eq!(browser.queue_projection(&reordered, "a").row(1).slot, 1);
    }

    #[test]
    fn playback_releases_search_data_without_forgetting_selection_or_slots() {
        let mut browser = Browser::default();
        let entries = (0..10_000)
            .map(|i| PathBuf::from(format!("Title {i}.mp4")))
            .collect::<Vec<_>>();
        let row = browser.queue_projection(&entries, "title 9").row(0);
        browser.selected.insert(entries[0].clone());
        browser.visible_cards(Page::Videos, "x");
        assert_eq!(browser.queue_cache.titles.borrow().len(), 10_000);
        browser.release_projections();
        assert_eq!(browser.queue_cache.titles.borrow().capacity(), 0);
        assert!(browser.queue_cache.filtered.borrow().is_none());
        assert!(browser.gallery_cache.borrow().gallery.is_none());
        assert!(browser.selected.contains(&entries[0]));
        assert_eq!(browser.queue_slot(row), Some(9));
        assert_eq!(browser.queue_projection(&entries, "title 9").row(0), row);
    }

    #[test]
    fn ten_thousand_rows_cache_only_when_filtered() {
        let browser = Browser::default();
        let entries = (0..10_000).map(|i| PathBuf::from(format!("Title {i}.mp4"))).collect::<Vec<_>>();
        assert_eq!(browser.queue_projection(&entries, "").len(), 10_000);
        assert!(browser.queue_cache.titles.borrow().is_empty());
        let rows = browser.queue_projection(&entries, "title 9");
        assert_eq!(rows.len(), 1_111);
        for _ in 0..120 {
            let tick = browser.queue_projection(&entries, "title 9");
            assert!(Rc::ptr_eq(rows.slots.as_ref().unwrap(), tick.slots.as_ref().unwrap()));
        }
        let titles = browser.queue_cache.titles.borrow().as_ptr();
        assert_eq!(browser.queue_projection(&entries, "title 99").len(), 111);
        assert_eq!(browser.queue_cache.titles.borrow().as_ptr(), titles);
    }

    #[test]
    fn sorted_refreshed_or_filtered_rows_never_resolve_to_another_item() {
        let mut browser = Browser::default();
        browser.data.videos = ["Alpha.mp4","Zulu.mp4"].into_iter()
            .map(|name| MediaItem::new(name.into())).collect();
        let page = Page::Videos;
        let rows = browser.visible_cards(page, "");
        let alpha = rows.iter().next().unwrap();
        assert_eq!(browser.visible_cards(page, "").revision, rows.revision);
        assert!(browser.card_path(page, alpha).is_some());
        assert!(browser.card_path(Page::Music, alpha).is_none());
        browser.sort = Sort::Descending;
        MediaItem::sort(&mut browser.data.videos, browser.sort);
        assert!(browser.card_path(page, alpha).is_none());
        let zulu = browser.visible_cards(page, "").iter().next().unwrap();
        assert!(!browser.card_has_media(page, alpha));
        browser.invalidate_gallery();
        assert!(browser.card_media(page, zulu).is_empty());
        let zulu = browser.visible_cards(page, "zul").iter().next().unwrap();
        let filtered = browser.visible_cards(page, "alp");
        assert_eq!(filtered.len(), 1);
        assert!(browser.card_path(page, zulu).is_none());
    }
}


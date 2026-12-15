//! Cost accounting independent of the GPUI image handles. Decoded BGRA bytes
//! exclude allocator, renderer and driver overhead; `CacheTelemetry` also
//! reports an explicit GPU atlas occupancy estimate and active texture count.
#![forbid(unsafe_code)]

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant, SystemTime};

// Strict 6 MiB decoded BGRA CPU cache cap (BUG-043 / R10) keeps Library view
// well under the 100 MB process working-set budget while holding a full visible
// viewport (~30 covers at 224x224x4).
const MAX_BYTES: usize = 6 * 1024 * 1024;
// Keep a compact 1 MiB off-screen scrollback ring; older off-screen artwork is
// evicted promptly after prepaint and all GPU textures drop on leaving Library.
const MAX_OFFSCREEN_BYTES: usize = 1024 * 1024;
const MAX_NEGATIVE: usize = 32;
const RETRY: Duration = Duration::from_secs(20);

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) struct CacheTelemetry {
    pub resident_entries: usize,
    pub resident_bgra_bytes: usize,
    pub estimated_atlas_bytes: usize,
    pub active_gpu_textures: usize,
    pub shell_fetches: u64,
    pub cache_hits: u64,
    pub evictions: u64,
    pub stale_epoch_rejections: u64,
}

struct Entry {
    modified: Option<SystemTime>,
    cost: usize,
    last: u64,
    retry: Option<Instant>,
}

#[derive(Default)]
pub(super) struct Policy {
    entries: HashMap<PathBuf, Entry>,
    serial: u64,
    bytes: usize,
    active_gpu_textures: usize,
    shell_fetches: u64,
    hits: u64,
    evictions: u64,
    stale_epoch_rejections: u64,
}

impl Policy {
    #[allow(dead_code)]
    pub fn budget_bytes() -> usize {
        MAX_BYTES
    }

    #[allow(dead_code)]
    pub fn offscreen_budget_bytes() -> usize {
        MAX_OFFSCREEN_BYTES
    }

    pub fn telemetry(&self) -> CacheTelemetry {
        CacheTelemetry {
            resident_entries: self.entries.len(),
            resident_bgra_bytes: self.bytes,
            // Account for ~25% D3D11 sprite-atlas tile packing and row-pitch overhead.
            estimated_atlas_bytes: self.bytes.saturating_add(self.bytes / 4),
            active_gpu_textures: self.active_gpu_textures,
            shell_fetches: self.shell_fetches,
            cache_hits: self.hits,
            evictions: self.evictions,
            stale_epoch_rejections: self.stale_epoch_rejections,
        }
    }

    #[allow(dead_code)]
    pub fn record_shell_fetch(&mut self) {
        self.shell_fetches = self.shell_fetches.saturating_add(1);
    }

    #[allow(dead_code)]
    pub fn record_stale_rejection(&mut self) {
        self.stale_epoch_rejections = self.stale_epoch_rejections.saturating_add(1);
    }

    pub fn trace(&self) -> String {
        let stats = self.telemetry();
        format!(
            "resident={} bgra={} atlas_est={} gpu_textures={} shell_fetches={} positive_touches={} evictions={} stale_rejections={}",
            stats.resident_entries,
            stats.resident_bgra_bytes,
            stats.estimated_atlas_bytes,
            stats.active_gpu_textures,
            stats.shell_fetches,
            stats.cache_hits,
            stats.evictions,
            stats.stale_epoch_rejections,
        )
    }

    fn discard(&mut self, path: &Path) -> Option<PathBuf> {
        let (key, entry) = self.entries.remove_entry(path)?;
        self.bytes = self.bytes.saturating_sub(entry.cost);
        if entry.cost > 0 {
            self.active_gpu_textures = self.active_gpu_textures.saturating_sub(1);
        }
        Some(key)
    }

    // Release all cached thumbnail metadata and return every key so the UI drops
    // all resident GPU textures cleanly when navigating away from Library view.
    #[allow(dead_code)]
    pub fn leave_library(&mut self) -> Vec<PathBuf> {
        if self.entries.is_empty() {
            return Vec::new();
        }
        let dropped_textures = self.active_gpu_textures as u64;
        self.bytes = 0;
        self.active_gpu_textures = 0;
        self.evictions = self.evictions.saturating_add(dropped_textures);
        self.entries.drain().map(|(path, _)| path).collect()
    }

    pub fn may_need_trim(&self) -> bool {
        self.bytes > MAX_OFFSCREEN_BYTES
    }

    // Run after prepaint. The last touch marks the actual viewport, replacing
    // the arbitrary row measured first by uniform_list. Pages with no artwork
    // clear the request list without a touch, so nothing stays pinned there.
    pub fn trim_offscreen(&mut self, has_viewport: bool) -> Vec<PathBuf> {
        if !self.may_need_trim() {
            return Vec::new();
        }
        let offscreen = |e: &Entry| e.cost > 0 && (!has_viewport || e.last != self.serial);
        let mut bytes: usize = self.entries.values().filter(|e| offscreen(e)).map(|e| e.cost).sum();
        if bytes <= MAX_OFFSCREEN_BYTES {
            return Vec::new();
        }
        let mut candidates = self.entries.iter().filter(|(_, e)| offscreen(e)).collect::<Vec<_>>();
        candidates.sort_unstable_by_key(|(_, e)| e.last);
        let mut expired = Vec::new();
        for (path, e) in candidates {
            expired.push(path.clone());
            bytes = bytes.saturating_sub(e.cost);
            if bytes <= MAX_OFFSCREEN_BYTES {
                break;
            }
        }
        let mut removed = Vec::with_capacity(expired.len());
        for path in &expired {
            if let Some(key) = self.discard(path) {
                removed.push(key);
            }
        }
        self.evictions = self.evictions.saturating_add(removed.len() as u64);
        removed
    }

    pub fn refresh<'a>(
        &mut self,
        files: impl Iterator<Item = (&'a Path, Option<SystemTime>)>,
    ) -> Vec<PathBuf> {
        if self.entries.is_empty() {
            return Vec::new();
        }
        let mut stale = self
            .entries
            .keys()
            .cloned()
            .collect::<std::collections::HashSet<_>>();
        for (path, revision) in files {
            if revision.is_some()
                && self
                    .entries
                    .get(path)
                    .is_some_and(|e| e.modified == revision)
            {
                stale.remove(path);
                if stale.is_empty() {
                    return Vec::new();
                }
            }
        }
        stale.into_iter().filter_map(|path| self.discard(&path)).collect()
    }

    pub fn touch(&mut self, visible: &[PathBuf], now: Instant) -> Vec<PathBuf> {
        self.serial = self.serial.wrapping_add(1);
        let mut expired = Vec::new();
        for path in visible {
            let mut expired_retry = false;
            if let Some(e) = self.entries.get_mut(path) {
                e.last = self.serial;
                if e.retry.is_some_and(|deadline| now >= deadline) {
                    expired_retry = true;
                } else if e.cost > 0 {
                    self.hits = self.hits.saturating_add(1);
                }
            }
            if expired_retry && let Some(key) = self.discard(path) {
                expired.push(key);
            }
        }
        expired
    }

    pub fn insert(
        &mut self,
        path: &Path,
        cost: usize,
        modified: Option<SystemTime>,
        visible: &[PathBuf],
        now: Instant,
        limit: usize,
    ) -> Vec<PathBuf> {
        let mut drop_list = Vec::new();
        if let Some(old) = self.entries.remove(path) {
            self.bytes = self.bytes.saturating_sub(old.cost);
            if old.cost > 0 {
                self.active_gpu_textures = self.active_gpu_textures.saturating_sub(1);
            }
        }
        let mut negatives = if cost == 0 {
            self.entries.values().filter(|e| e.retry.is_some()).count()
        } else {
            0
        };
        while self.bytes.saturating_add(cost) > MAX_BYTES
            || self.entries.len() >= limit
            || (cost == 0 && negatives >= MAX_NEGATIVE)
        {
            // Visible failures stay pinned until retry, even if there are
            // more than MAX_NEGATIVE. They may not bypass the hard entry
            // limit when all remaining offscreen candidates are positives.
            let negative_limit = cost == 0 && negatives >= MAX_NEGATIVE;
            let full = self.entries.len() >= limit;
            let victim = self
                .entries
                .iter()
                .filter(|(p, e)| !visible.contains(p) && (!negative_limit || full || e.retry.is_some()))
                .min_by_key(|(_, e)| (negative_limit && e.retry.is_none(), e.last))
                .map(|(p, e)| (p.clone(), e.retry.is_some()));
            let Some((old, negative)) = victim else { break };
            if negative && cost == 0 {
                negatives = negatives.saturating_sub(1);
            }
            if let Some(key) = self.discard(&old) {
                drop_list.push(key);
                self.evictions = self.evictions.saturating_add(1);
            }
        }
        self.bytes = self.bytes.saturating_add(cost);
        if cost > 0 {
            self.active_gpu_textures = self.active_gpu_textures.saturating_add(1);
        }
        self.entries.insert(
            path.to_owned(),
            Entry {
                modified,
                cost,
                last: self.serial,
                retry: (cost == 0).then_some(now + RETRY),
            },
        );
        drop_list
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_full_viewport_stays_pinned_then_releases_on_an_empty_page() {
        let mut policy = Policy::default();
        let now = Instant::now();
        let bytes = 224 * 224 * 4;
        // 30 covers (~5.74 MiB) fit inside the 6 MiB budget; 18 visible + 12 offscreen.
        let paths = (0..30).map(|n| PathBuf::from(format!("{n}.mka"))).collect::<Vec<_>>();
        for path in &paths {
            policy.touch(std::slice::from_ref(path), now);
            policy.insert(path, bytes, None, std::slice::from_ref(path), now, 128);
        }
        // The measurement pass can name a different row from prepaint.
        policy.touch(&paths[0..1], now);
        let visible = &paths[12..];
        policy.touch(visible, now);
        let retained = MAX_OFFSCREEN_BYTES / bytes;
        let evicted = policy.trim_offscreen(true);
        assert_eq!(evicted.len(), 12 - retained);
        assert!(visible.iter().all(|path| policy.entries.contains_key(path)));
        assert!(policy.entries.contains_key(&paths[11]));
        assert_eq!(policy.bytes, (retained + 18) * bytes);
        assert!(policy.trim_offscreen(true).is_empty());
        assert_eq!(policy.trim_offscreen(false).len(), 18);
        assert_eq!(policy.bytes, retained * bytes);
        assert!(!policy.may_need_trim());
    }

    #[test]
    fn leave_library_drops_all_gpu_textures_and_updates_telemetry() {
        let mut policy = Policy::default();
        let now = Instant::now();
        let bytes = 224 * 224 * 4;
        let paths = (0..8).map(|n| PathBuf::from(format!("cover-{n}.jpg"))).collect::<Vec<_>>();
        for path in &paths {
            policy.record_shell_fetch();
            policy.insert(path, bytes, None, std::slice::from_ref(path), now, 128);
        }
        policy.insert(Path::new("missing.jpg"), 0, None, &[], now, 128);
        policy.record_stale_rejection();
        policy.touch(&paths[..4], now);

        let before = policy.telemetry();
        assert_eq!(before.resident_entries, 9);
        assert_eq!(before.resident_bgra_bytes, 8 * bytes);
        assert_eq!(before.estimated_atlas_bytes, 8 * bytes + (8 * bytes) / 4);
        assert_eq!(before.active_gpu_textures, 8);
        assert_eq!(before.shell_fetches, 8);
        assert_eq!(before.cache_hits, 4);
        assert_eq!(before.stale_epoch_rejections, 1);

        let dropped = policy.leave_library();
        assert_eq!(dropped.len(), 9);
        let after = policy.telemetry();
        assert_eq!(after.resident_entries, 0);
        assert_eq!(after.resident_bgra_bytes, 0);
        assert_eq!(after.estimated_atlas_bytes, 0);
        assert_eq!(after.active_gpu_textures, 0);
        assert_eq!(after.evictions, 8);
    }

    #[test]
    fn empty_refresh_and_replacements_do_not_scan_or_double_charge() {
        let mut p = Policy::default();
        assert!(p.refresh(std::iter::from_fn(|| panic!("no thumbnail to refresh"))).is_empty());
        let path = Path::new("A");
        let revision = Some(SystemTime::UNIX_EPOCH);
        for cost in [1024, 2048, 0, 512] {
            p.insert(path, cost, revision, &[], Instant::now(), 128);
            assert_eq!(p.bytes, cost);
            assert_eq!(p.entries.len(), 1);
            assert_eq!(p.telemetry().active_gpu_textures, usize::from(cost > 0));
        }
        let files = std::iter::once((path, revision))
            .chain(std::iter::from_fn(|| panic!("already verified all thumbnails")));
        assert!(p.refresh(files).is_empty());
    }

    #[test]
    fn evicts_oldest_offscreen_by_cost_and_reuses_unchanged_files() {
        let mut p = Policy::default();
        let now = Instant::now();
        let revision = Some(SystemTime::UNIX_EPOCH);
        for key in ["a", "b", "c"] {
            p.touch(&[], now);
            p.insert(Path::new(key), MAX_BYTES / 3, revision, &[], now, 128);
        }
        let visible = [PathBuf::from("a")];
        p.touch(&visible, now);
        assert_eq!(
            p.insert(Path::new("d"), 1, revision, &visible, now, 128),
            [PathBuf::from("b")]
        );
        assert!(p.bytes <= MAX_BYTES);
        assert_eq!(
            p.refresh([(Path::new("a"), revision), (Path::new("d"), None)].into_iter())
                .len(),
            2
        );
        assert_eq!(p.bytes, MAX_BYTES / 3);
    }

    #[test]
    fn misses_expire_and_can_retry() {
        let mut p = Policy::default();
        let now = Instant::now();
        let visible = [PathBuf::from("missing")];
        p.insert(&visible[0], 0, None, &[], now, 128);
        assert!(p.touch(&visible, now).is_empty());
        assert_eq!(p.touch(&visible, now + RETRY), visible);
    }

    #[test]
    fn a_viewport_of_failed_thumbnails_cannot_grow_the_cache_or_trigger_a_retry_loop() {
        let mut policy = Policy::default();
        let now = Instant::now();
        let visible = (0..96).map(|i| PathBuf::from(format!("miss-{i}"))).collect::<Vec<_>>();
        for i in 0..128 {
            policy.insert(Path::new(&format!("prior-{i}")), 4096, None, &[], now, 128);
        }
        for path in &visible {
            policy.insert(path, 0, None, &visible, now, 128);
            assert!(policy.entries.len() <= 128);
        }
        assert!(visible.iter().all(|p| policy.entries.contains_key(p)));
        assert!(policy.touch(&visible, now).is_empty());
        assert_eq!(policy.touch(&visible, now + RETRY).len(), 96);
        assert_eq!(policy.bytes, 32 * 4096);
    }

    #[test]
    fn scroll_five_hundred_covers_then_reverse_and_refresh() {
        let paths = (0..500).map(|i| PathBuf::from(format!("{i}.mka"))).collect::<Vec<_>>();
        let mut policy = Policy::default();
        let now = Instant::now();
        let revision = Some(SystemTime::UNIX_EPOCH);
        let bytes = 224 * 224 * 4;
        let (mut loads, mut hits, mut peak) = (0, 0, 0);
        for path in paths.iter().chain(paths.iter().rev()) {
            let visible = std::slice::from_ref(path);
            policy.touch(visible, now);
            if policy.entries.contains_key(path) {
                hits += 1;
            } else {
                loads += 1;
                policy.record_shell_fetch();
                policy.insert(path, bytes, revision, visible, now, 128);
            }
            peak = peak.max(policy.bytes);
            assert!(policy.entries.len() <= 128 && policy.bytes <= MAX_BYTES);
        }
        let capacity = MAX_BYTES / bytes;
        assert_eq!((loads, hits, peak), (1000 - capacity, capacity, capacity * bytes));
        assert_eq!(policy.hits, hits as u64);
        assert_eq!(policy.evictions, (loads - capacity) as u64);
        assert!(policy.refresh(paths.iter().map(|p| (p.as_path(), revision))).is_empty());
        assert_eq!(policy.entries.len(), capacity);
        let stats = policy.telemetry();
        assert_eq!(stats.active_gpu_textures, capacity);
        assert_eq!(stats.shell_fetches, loads as u64);
        println!("thumbnail policy {}", policy.trace());
    }
}

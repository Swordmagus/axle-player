//! Cost accounting independent of the GPUI image handles. Decoded BGRA bytes
//! exclude allocator, renderer and driver overhead.
#![forbid(unsafe_code)]

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant, SystemTime};

const MAX_BYTES: usize = 24 * 1024 * 1024;
// Preserve the whole viewport, plus about twenty full-size covers for
// scrolling back. The hard budget also applies while a frame is being built.
const MAX_OFFSCREEN_BYTES: usize = 4 * 1024 * 1024;
const MAX_NEGATIVE: usize = 32;
const RETRY: Duration = Duration::from_secs(20);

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
    hits: u64,
    evictions: u64,
}

impl Policy {
    pub fn trace(&self) -> String {
        format!("resident={} bgra={} positive_touches={} evictions={}",
            self.entries.len(), self.bytes, self.hits, self.evictions)
    }

    fn discard(&mut self, path: &Path) -> PathBuf {
        let (key, entry) = self.entries.remove_entry(path).expect("known thumbnail");
        self.bytes -= entry.cost;
        key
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
            bytes -= e.cost;
            if bytes <= MAX_OFFSCREEN_BYTES {
                break;
            }
        }
        for path in &expired {
            self.discard(path);
        }
        self.evictions = self.evictions.saturating_add(expired.len() as u64);
        expired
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
        stale.into_iter().map(|path| self.discard(&path)).collect()
    }

    pub fn touch(&mut self, visible: &[PathBuf], now: Instant) -> Vec<PathBuf> {
        self.serial = self.serial.wrapping_add(1);
        let mut expired = Vec::new();
        for path in visible {
            if let Some(e) = self.entries.get_mut(path) {
                e.last = self.serial;
                if e.retry.is_some_and(|deadline| now >= deadline) {
                    expired.push(self.discard(path));
                } else if e.cost > 0 {
                    self.hits = self.hits.saturating_add(1);
                }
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
            self.bytes -= old.cost;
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
                negatives -= 1;
            }
            drop_list.push(self.discard(&old));
            self.evictions = self.evictions.saturating_add(1);
        }
        // The native thumbnail request is bounded to 224x224 with at most
        // 96 visible cards. That entire viewport fits even with no eviction.
        self.bytes += cost;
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
        let paths = (0..125).map(|n| PathBuf::from(format!("{n}.mka"))).collect::<Vec<_>>();
        for path in &paths {
            policy.touch(std::slice::from_ref(path), now);
            policy.insert(path, bytes, None, std::slice::from_ref(path), now, 128);
        }
        // The measurement pass can name a different row from prepaint.
        policy.touch(&paths[0..1], now);
        let visible = &paths[29..];
        policy.touch(visible, now);
        let retained = MAX_OFFSCREEN_BYTES / bytes;
        let evicted = policy.trim_offscreen(true);
        assert_eq!(evicted.len(), 29 - retained);
        assert!(visible.iter().all(|path| policy.entries.contains_key(path)));
        assert!(policy.entries.contains_key(&paths[28]));
        assert_eq!(policy.bytes, (retained + 96) * bytes);
        assert!(policy.trim_offscreen(true).is_empty());
        assert_eq!(policy.trim_offscreen(false).len(), 96);
        assert_eq!(policy.bytes, retained * bytes);
        assert!(!policy.may_need_trim());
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
        println!("thumbnail policy loads={loads} hits={hits} peak_bgra={peak}");
    }
}

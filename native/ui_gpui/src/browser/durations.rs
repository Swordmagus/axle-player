//! The native probe returns either a positive duration or no result. It
//! cannot distinguish a transient reader error from durationless media, so
//! retry the latter at most once per scan, only if the item is still visible.
use std::{
    collections::HashMap,
    path::{Path, PathBuf},
    sync::{Arc, atomic::{AtomicBool, Ordering}},
    time::{Duration, Instant, SystemTime},
};

pub(super) const MAX_VISIBLE: usize = 96;
const MAX_RUNNING: usize = 2;
const BACKOFF: Duration = Duration::from_secs(2);
const SETTLE: Duration = Duration::from_millis(40);

#[derive(Clone, Copy, Debug)]
enum State {
    Queued,
    Running { epoch: u64, retry: bool },
    Ready { millis: u64, modified: Option<SystemTime>, verified: bool },
    Failed { reason: Failure, retry_at: Option<Instant> },
}

#[derive(Clone, Copy, Debug)]
enum Failure {
    DurationUnavailable,
}

#[derive(Default)]
pub(super) struct Durations {
    entries: HashMap<PathBuf, State>,
    visible: Vec<(PathBuf, Option<SystemTime>)>,
    active: HashMap<PathBuf, Arc<AtomicBool>>,
    settle_at: Option<Instant>,
    epoch: u64,
}

impl Durations {
    pub fn duration(&self, path: &Path) -> Option<u64> {
        match self.entries.get(path)? {
            State::Ready { millis, .. } => Some(*millis),
            _ => None,
        }
    }

    pub fn refresh<'a>(&mut self, files: impl Iterator<Item = (&'a Path, Option<SystemTime>)>) {
        self.viewport(Vec::new());
        self.epoch = self.epoch.wrapping_add(1);
        if self.entries.is_empty() {
            return;
        }
        // Running native calls still occupy both their path and a worker.
        // Verify in place. A fully warm library needs no second hash table,
        // key moves or rehash of every cached path at each refresh.
        let mut remaining = self.entries.len();
        for (path, modified) in files {
            if let Some(State::Ready { modified: Some(old_time), verified, .. }) = self.entries.get_mut(path)
                && !*verified
                && modified == Some(*old_time)
            {
                *verified = true;
                remaining -= 1;
                if remaining == 0 {
                    break;
                }
            }
        }
        self.entries.retain(|_, state| match state {
            State::Ready { verified, .. } => std::mem::take(verified),
            State::Running { .. } => true,
            _ => false,
        });
        if self.entries.capacity() > 4 * self.entries.len().max(MAX_VISIBLE) {
            self.entries.shrink_to_fit();
        }
    }

    // Coalesce fast scrolling before calling the synchronous native reader.
    // A completed row causes a repaint, which must not restart this deadline.
    pub fn publish(&mut self, items: Vec<(PathBuf, Option<SystemTime>)>, now: Instant) {
        if self.visible != items {
            self.viewport(items);
            if self.visible.iter().any(|(path, _)| matches!(self.entries.get(path), Some(State::Queued))) {
                self.settle_at = Some(now + SETTLE);
            }
        }
    }

    pub fn viewport(&mut self, mut items: Vec<(PathBuf, Option<SystemTime>)>) {
        items.truncate(MAX_VISIBLE);
        if self.visible == items {
            return;
        }
        self.settle_at = None;
        for (path, modified) in self.visible.drain(..) {
            if matches!(self.entries.get(&path), Some(State::Queued)) {
                self.entries.remove(&path);
            } else if let Some(cancelled) = self.active.get(&path)
                && !items.iter().any(|(p, m)| p == &path && m == &modified)
            {
                // Calls inside native code cannot be interrupted. Keep their
                // worker and path reserved until they actually return.
                cancelled.store(true, Ordering::Relaxed);
            }
        }
        for (path, stamp) in &items {
            match self.entries.get_mut(path) {
                Some(state) => {
                    if matches!(state, State::Ready { modified, .. } if modified != stamp) {
                        *state = State::Queued;
                    }
                }
                None => {
                    self.entries.insert(path.clone(), State::Queued);
                }
            }
        }
        self.visible = items;
    }

    pub fn next(&mut self, now: Instant) -> Option<(PathBuf, Option<SystemTime>, Arc<AtomicBool>)> {
        if self.active.len() == MAX_RUNNING || self.settle_at.is_some_and(|at| now < at) {
            return None;
        }
        self.settle_at = None;
        for (path, modified) in &self.visible {
            let Some(state) = self.entries.get_mut(path) else { continue };
            let retry = match *state {
                State::Queued => false,
                State::Failed { reason: Failure::DurationUnavailable, retry_at: Some(at) }
                    if at <= now => true,
                _ => continue,
            };
            *state = State::Running { epoch: self.epoch, retry };
            let cancelled = Arc::new(AtomicBool::new(false));
            self.active.insert(path.clone(), cancelled.clone());
            return Some((path.clone(), *modified, cancelled));
        }
        None
    }

    pub fn retry_deadline(&self) -> Option<Instant> {
        if self.active.len() == MAX_RUNNING {
            // A completion already guarantees a scheduling pass.
            return None;
        }
        if self.settle_at.is_some() { return self.settle_at; }
        self.visible.iter().filter_map(|(path, _)| match self.entries.get(path)? {
            State::Failed { retry_at, .. } => *retry_at,
            _ => None,
        }).min()
    }

    pub fn finish(&mut self, path: PathBuf, modified: Option<SystemTime>, duration: Option<u64>, now: Instant) -> bool {
        let Some(State::Running { epoch, retry }) = self.entries.get(&path).copied() else {
            return false;
        };
        let Some(cancelled) = self.active.remove(&path) else { return false };
        let visible = self.visible.iter().any(|(item, _)| item == &path);
        if self.epoch != epoch || cancelled.load(Ordering::Relaxed) {
            if visible {
                self.entries.insert(path, State::Queued);
            } else {
                self.entries.remove(&path);
            }
            return false;
        }
        let duration = duration.filter(|&ms| ms > 0);
        let state = match duration {
            Some(millis) => State::Ready { millis, modified, verified: false },
            None => State::Failed {
                reason: Failure::DurationUnavailable,
                retry_at: (!retry).then_some(now + BACKOFF),
            },
        };
        self.entries.insert(path, state);
        visible && duration.is_some()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn visible(names: &[&str]) -> Vec<(PathBuf, Option<SystemTime>)> {
        names.iter().map(|name| ((*name).into(), Some(SystemTime::UNIX_EPOCH))).collect()
    }

    #[test]
    fn warm_refresh_rechecks_each_revision_and_releases_removed_library() {
        let mut cache = Durations::default();
        let stamp = Some(SystemTime::UNIX_EPOCH);
        let files = (0..5_000).map(|n| PathBuf::from(format!("{n}.mka"))).collect::<Vec<_>>();
        let now = Instant::now();
        for group in files.chunks(MAX_VISIBLE) {
            cache.viewport(group.iter().map(|path| (path.clone(), stamp)).collect());
            while let Some((path, modified, _)) = cache.next(now) {
                assert!(cache.finish(path, modified, Some(321), now));
            }
        }
        let capacity = cache.entries.capacity();
        for _ in 0..2 {
            cache.refresh(files.iter().flat_map(|path| [(path.as_path(), stamp); 2]));
            assert_eq!(cache.entries.capacity(), capacity);
            assert!(files.iter().all(|path| cache.duration(path) == Some(321)));
        }
        cache.refresh([(files[0].as_path(), None), (files[1].as_path(), stamp)].into_iter());
        assert_eq!(cache.entries.len(), 1);
        assert_eq!(cache.duration(&files[1]), Some(321));
        assert!(cache.entries.capacity() < capacity);
        cache.refresh(std::iter::empty());
        assert!(cache.entries.is_empty());
    }

    #[test]
    fn cold_refresh_does_not_walk_or_allocate_per_media_file() {
        let mut cache = Durations::default();
        cache.refresh(std::iter::from_fn(|| panic!("no duration to refresh")));
        assert!(cache.entries.is_empty());
    }

    #[test]
    fn fail_once_then_retry_only_when_visible() {
        let mut cache = Durations::default();
        let now = Instant::now();
        cache.viewport(visible(&["A", "A"]));
        let (path, stamp, _) = cache.next(now).unwrap();
        assert!(cache.next(now).is_none());
        assert!(!cache.finish(path.clone(), stamp, None, now));
        assert_eq!(cache.retry_deadline(), Some(now + BACKOFF));
        assert!(cache.next(now).is_none());
        cache.viewport(vec![]);
        assert!(cache.retry_deadline().is_none());
        assert!(cache.next(now + BACKOFF).is_none());
        cache.viewport(visible(&["A"]));
        assert_eq!(cache.next(now + BACKOFF).unwrap().0, path);
        assert!(cache.next(now + BACKOFF).is_none());
        assert!(cache.finish(path.clone(), stamp, Some(1200), now + BACKOFF));
        assert_eq!(cache.duration(&path), Some(1200));
        assert!(cache.retry_deadline().is_none());
        cache.refresh(std::iter::once((path.as_path(), stamp)));
        assert_eq!(cache.duration(&path), Some(1200));
        cache.refresh(std::iter::once((path.as_path(), Some(SystemTime::UNIX_EPOCH + BACKOFF))));
        assert_eq!(cache.duration(&path), None);
    }

    #[test]
    fn permanent_failure_stops_and_rapid_scroll_discards_the_old_queue() {
        let mut cache = Durations::default();
        let now = Instant::now();
        cache.viewport(visible(&["A", "B", "C"]));
        let (a, stamp, _) = cache.next(now).unwrap();
        let (b, _, _) = cache.next(now).unwrap();
        assert!(cache.next(now).is_none());
        cache.viewport(visible(&["D"]));
        assert!(cache.next(now).is_none());
        assert!(!cache.finish(a, stamp, Some(1), now));
        let (d, _, _) = cache.next(now).unwrap();
        assert_eq!(d, Path::new("D"));
        cache.finish(b, stamp, None, now);
        cache.finish(d.clone(), stamp, None, now);
        assert_eq!(cache.next(now + BACKOFF).unwrap().0, d);
        cache.finish(d, stamp, None, now + BACKOFF);
        cache.viewport(vec![]);
        cache.viewport(visible(&["D"]));
        assert!(cache.next(now + BACKOFF * 5).is_none());
        assert!(cache.retry_deadline().is_none());
    }

    #[test]
    fn refresh_does_not_run_two_probes_for_the_same_path() {
        let now = Instant::now();
        let mut cache = Durations::default();
        cache.viewport(visible(&["A"]));
        let (path, stamp, _) = cache.next(now).unwrap();
        cache.refresh(std::iter::empty());
        cache.viewport(visible(&["A"]));
        assert!(cache.next(now).is_none());
        assert!(!cache.finish(path.clone(), stamp, Some(123), now));
        assert_eq!(cache.duration(&path), None);
        assert_eq!(cache.next(now).unwrap().0, path);
    }

    #[test]
    fn rapid_scroll_settles_once_and_a_delayed_result_cannot_replace_a_new_revision() {
        let mut cache = Durations::default();
        let start = Instant::now();
        let stamp = Some(SystemTime::UNIX_EPOCH);
        let mut last = start;
        for i in 0..5_000 {
            last = start + Duration::from_millis(i);
            cache.publish(vec![(PathBuf::from(i.to_string()), stamp)], last);
            assert!(cache.next(last).is_none());
            assert_eq!(cache.entries.len(), 1);
        }
        let due = last + SETTLE;
        let path = PathBuf::from("4999");
        cache.publish(vec![(path.clone(), stamp)], last + Duration::from_millis(20));
        assert_eq!(cache.retry_deadline(), Some(due));
        let (_, old, token) = cache.next(due).unwrap();
        let new = Some(SystemTime::UNIX_EPOCH + BACKOFF);
        cache.publish(vec![(path.clone(), new)], due);
        assert!(token.load(Ordering::Relaxed));
        assert!(cache.next(due + BACKOFF).is_none());
        assert!(!cache.finish(path.clone(), old, Some(7), due + BACKOFF));
        assert_eq!(cache.duration(&path), None);
        assert_eq!(cache.next(due + BACKOFF).unwrap().1, new);
        assert!(cache.finish(path.clone(), new, Some(9), due + BACKOFF));
        assert_eq!(cache.duration(&path), Some(9));
    }
}


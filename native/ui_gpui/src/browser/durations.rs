//! The native probe returns either a positive duration or no result. It
//! cannot distinguish a transient reader error from durationless media, so
//! retry the latter at most once per scan, only if the item is still visible.
use std::{
    collections::HashMap,
    path::{Path, PathBuf},
    time::{Duration, Instant, SystemTime},
};

pub(super) const MAX_VISIBLE: usize = 96;
const MAX_RUNNING: usize = 2;
const BACKOFF: Duration = Duration::from_secs(2);

#[derive(Clone, Copy, Debug)]
enum State {
    Queued,
    Running { epoch: u64, retry: bool },
    Ready { millis: u64, modified: Option<SystemTime> },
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
    active: usize,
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
        self.visible.clear();
        self.epoch = self.epoch.wrapping_add(1);
        if self.entries.is_empty() {
            return;
        }
        // Running native calls still occupy both their path and a worker.
        // Keep successful results only for paths with matching timestamps.
        let mut old = std::mem::take(&mut self.entries);
        for (path, modified) in files {
            if let Some(State::Ready { modified: Some(old_time), .. }) = old.get(path)
                && modified == Some(*old_time)
                && let Some((path, entry)) = old.remove_entry(path)
            {
                self.entries.insert(path, entry);
                if old.is_empty() {
                    break;
                }
            }
        }
        self.entries.extend(old.into_iter().filter(|(_, state)| matches!(state, State::Running { .. })));
    }

    pub fn viewport(&mut self, mut items: Vec<(PathBuf, Option<SystemTime>)>) {
        items.truncate(MAX_VISIBLE);
        if self.visible == items {
            return;
        }
        for (path, _) in self.visible.drain(..) {
            if matches!(self.entries.get(&path), Some(State::Queued)) {
                self.entries.remove(&path);
            }
        }
        for (path, _) in &items {
            self.entries.entry(path.clone()).or_insert(State::Queued);
        }
        self.visible = items;
    }

    pub fn next(&mut self, now: Instant) -> Option<(PathBuf, Option<SystemTime>)> {
        if self.active == MAX_RUNNING {
            return None;
        }
        for (path, modified) in &self.visible {
            let Some(state) = self.entries.get_mut(path) else { continue };
            let retry = match *state {
                State::Queued => false,
                State::Failed { reason: Failure::DurationUnavailable, retry_at: Some(at) }
                    if at <= now => true,
                _ => continue,
            };
            *state = State::Running { epoch: self.epoch, retry };
            self.active += 1;
            return Some((path.clone(), *modified));
        }
        None
    }

    pub fn retry_deadline(&self) -> Option<Instant> {
        if self.active == MAX_RUNNING {
            // A completion already guarantees a scheduling pass.
            return None;
        }
        self.visible.iter().filter_map(|(path, _)| match self.entries.get(path)? {
            State::Failed { retry_at, .. } => *retry_at,
            _ => None,
        }).min()
    }

    pub fn finish(&mut self, path: PathBuf, modified: Option<SystemTime>, duration: Option<u64>, now: Instant) -> bool {
        let Some(State::Running { epoch, retry }) = self.entries.get(&path).copied() else {
            return false;
        };
        self.active -= 1;
        let visible = self.visible.iter().any(|(item, _)| item == &path);
        if self.epoch != epoch {
            if visible {
                self.entries.insert(path, State::Queued);
            } else {
                self.entries.remove(&path);
            }
            return false;
        }
        let state = match duration {
            Some(millis) => State::Ready { millis, modified },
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
        let (path, stamp) = cache.next(now).unwrap();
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
        let (a, stamp) = cache.next(now).unwrap();
        let (b, _) = cache.next(now).unwrap();
        assert!(cache.next(now).is_none());
        cache.viewport(visible(&["D"]));
        assert!(cache.next(now).is_none());
        assert!(!cache.finish(a, stamp, Some(1), now));
        let (d, _) = cache.next(now).unwrap();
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
        let (path, stamp) = cache.next(now).unwrap();
        cache.refresh(std::iter::empty());
        cache.viewport(visible(&["A"]));
        assert!(cache.next(now).is_none());
        assert!(!cache.finish(path.clone(), stamp, Some(123), now));
        assert_eq!(cache.duration(&path), None);
        assert_eq!(cache.next(now).unwrap().0, path);
    }
}


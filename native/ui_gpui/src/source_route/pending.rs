#![forbid(unsafe_code)]
use std::time::Duration;

pub(super) const BUDGET: Duration = Duration::from_millis(100);

/// A newer intent replaces the pending decision. The old worker keeps its slot
/// until Windows returns from its file read, even when its deadline has passed.
pub(super) struct Pending<T> {
    id: u64,
    request: Option<T>,
    worker: Option<u64>,
}

impl<T> Default for Pending<T> {
    fn default() -> Self {
        Self {
            id: 0,
            request: None,
            worker: None,
        }
    }
}

impl<T> Pending<T> {
    pub(super) fn replace(&mut self, request: T) -> u64 {
        self.id = self.id.wrapping_add(1);
        self.request = Some(request);
        self.id
    }

    pub(super) fn get(&self) -> Option<(u64, &T)> {
        self.request.as_ref().map(|request| (self.id, request))
    }

    pub(super) fn take(&mut self) -> Option<T> {
        self.request.take()
    }

    pub(super) fn finish(&mut self, id: u64) -> Option<T> {
        if self.id != id {
            return None;
        }
        self.take()
    }

    pub(super) fn claim_worker(&mut self, id: u64) -> bool {
        if self.id != id || self.request.is_none() || self.worker.is_some() {
            return false;
        }
        self.worker = Some(id);
        true
    }

    pub(super) fn release_worker(&mut self, id: u64) {
        if self.worker == Some(id) {
            self.worker = None;
        }
    }
}

pub(super) fn observation_in_time(elapsed: Duration) -> bool {
    elapsed < BUDGET
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn delayed_a_is_never_published_and_only_latest_c_uses_the_released_slot() {
        let mut p = Pending::default();
        let a = p.replace("A");
        assert!(p.claim_worker(a));
        let b = p.replace("B");
        let c = p.replace("C");
        assert!(!p.claim_worker(b));
        assert!(!p.claim_worker(c));
        assert_eq!(p.finish(a), None);
        assert_eq!(p.finish(b), None);
        p.release_worker(a);
        assert!(p.claim_worker(c));
        p.release_worker(a); // stale completion cannot free C's slot
        assert!(!p.claim_worker(c));
        assert_eq!(p.finish(c), Some("C"));
        assert_eq!(p.finish(c), None);
    }

    #[test]
    fn newer_duplicate_slot_and_new_pin_supersede_worker_and_timer() {
        let mut p = Pending::default();
        let old = p.replace(("same.mkv", 2, None));
        assert!(p.claim_worker(old));
        let superseded = p.replace(("same.mkv", 6, None));
        let pinned = p.replace(("same.mkv", 6, Some("vlc")));
        assert!(!p.claim_worker(superseded));
        assert_eq!(p.finish(old), None);
        assert_eq!(p.finish(superseded), None);
        assert_eq!(p.finish(pinned), Some(("same.mkv", 6, Some("vlc"))));
        p.release_worker(old);
        assert_eq!(p.finish(pinned), None);
    }

    #[test]
    fn stop_and_timeout_leave_one_blocked_reader_and_only_the_latest_waiter() {
        let mut p = Pending::default();
        let first = p.replace(1);
        assert!(p.claim_worker(first));
        assert_eq!(p.finish(first), Some(1));
        for n in 2..500 {
            let waiting = p.replace(n);
            assert!(!p.claim_worker(waiting));
        }
        let current = p.replace(500);
        assert!(!p.claim_worker(current));
        p.release_worker(first);
        assert!(p.claim_worker(current));
        p.take(); // Stop or close before either callback runs.
        assert_eq!(p.finish(current), None);
        p.release_worker(current);
        let next = p.replace(501);
        assert!(p.claim_worker(next));
    }

    #[test]
    fn observations_at_or_after_the_absolute_deadline_are_discarded() {
        assert!(observation_in_time(Duration::from_micros(99_999)));
        assert!(!observation_in_time(BUDGET));
        assert!(!observation_in_time(Duration::from_millis(150)));
    }
}

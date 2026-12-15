//! Queue slots are distinct even when their paths are identical. The playback
//! order is a permutation of the displayed (and persisted) queue.

use std::{
    collections::HashMap,
    hash::{BuildHasher, RandomState},
    ops::Deref,
    path::PathBuf,
};

// mp_write_queue and the playlist reader both enforce this limit.
pub const MAX_ENTRIES: usize = 10_000;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum Repeat {
    #[default]
    Off,
    All,
    One,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Step {
    Previous,
    Next,
    End,
}

#[derive(Clone, Default)]
pub struct PlayQueue {
    entries: Vec<PathBuf>,
    order: Vec<usize>,
    position: Option<usize>, // offset into order
    shuffled: bool,
    priority: usize, // consecutive pending Play next entries after position
}

impl Deref for PlayQueue {
    type Target = [PathBuf];

    fn deref(&self) -> &Self::Target {
        &self.entries
    }
}

// Fisher-Yates with a fresh, randomly keyed hash of the step number.
fn shuffle(slots: &mut [usize]) {
    let random = RandomState::new();
    for i in (1..slots.len()).rev() {
        slots.swap(i, (random.hash_one(i) % (i as u64 + 1)) as usize);
    }
}

impl PlayQueue {
    pub fn check_size(count: usize) -> Result<(), &'static str> {
        if count > MAX_ENTRIES {
            Err("The play queue can contain up to 10,000 items.")
        } else {
            Ok(())
        }
    }

    /// A restored queue has no playing item yet.
    pub fn new(entries: Vec<PathBuf>) -> Self {
        Self {
            order: (0..entries.len()).collect(),
            entries,
            ..Self::default()
        }
    }

    /// Commit a replacement only after the controller accepts its first item.
    pub fn replace(&mut self, entries: Vec<PathBuf>) {
        let shuffled = self.shuffled;
        *self = Self::new(entries);
        if !self.is_empty() {
            self.position = Some(0);
        }
        if shuffled {
            self.toggle_shuffle();
        }
    }

    pub fn clear(&mut self) {
        self.replace(Vec::new());
    }

    pub fn selected(&self) -> Option<usize> {
        self.position.map(|i| self.order[i])
    }

    fn next_offset(&self) -> usize {
        self.position.map_or(0, |i| i + 1)
    }

    pub fn shuffled(&self) -> bool {
        self.shuffled
    }

    pub fn toggle_shuffle(&mut self) {
        self.shuffled = !self.shuffled;
        if self.shuffled {
            if let Some(i) = self.position {
                self.order.rotate_left(i);
                self.position = Some(0);
            }
            let start = self.next_offset() + self.priority;
            shuffle(&mut self.order[start..]);
        } else {
            self.position = self.selected();
            self.order.clear();
            self.order.extend(0..self.entries.len());
        }
    }

    /// Propose a slot without consuming it. A rejected open leaves the cursor
    /// and any Play next requests intact.
    pub fn target(&self, step: Step, repeat: Repeat) -> Option<usize> {
        let Some(i) = self.position else {
            return self.order.first().copied();
        };
        let next = match step {
            Step::End if repeat == Repeat::One => i,
            Step::Previous if i == 0 && repeat == Repeat::All => self.len() - 1,
            Step::Previous => i.saturating_sub(1),
            _ if i + 1 == self.len() && repeat == Repeat::All => 0,
            _ => i + 1,
        };
        self.order.get(next).copied()
    }

    /// Record the exact accepted slot, including direct selection of a duplicate.
    pub fn select(&mut self, slot: usize) {
        let Some(i) = self.order.iter().position(|&value| value == slot) else {
            return;
        };
        if i == self.next_offset() {
            self.priority = self.priority.saturating_sub(1);
        } else if Some(i) != self.position {
            self.priority = 0;
        }
        if self.shuffled && self.position.is_none() {
            // Clicking a row in an idle shuffled queue starts a full pass.
            self.order.rotate_left(i);
            self.position = Some(0);
        } else {
            self.position = Some(i);
        }
    }

    pub fn enqueue(&mut self, items: Vec<PathBuf>, next: bool) -> Result<(), &'static str> {
        if items.is_empty() {
            return Ok(());
        }
        Self::check_size(items.len())?;
        if !next {
            let start = self.entries.len();
            Self::check_size(start + items.len())?;
            self.entries.extend(items);
            self.order.extend(start..self.entries.len());
            if self.shuffled {
                shuffle(&mut self.order[start..]);
            }
            return Ok(());
        }

        // Promote one pending slot per occurrence requested. Leave the playing
        // slot, history and any additional copies of that path in place.
        let mut wanted = HashMap::new();
        for path in &items {
            *wanted.entry(path).or_insert(0usize) += 1;
        }
        let next = self.next_offset();
        let pinned_end = next + self.priority;
        let mut priority = self.priority;
        let mut remap = vec![Some(0); self.len()];
        for i in next..self.order.len() {
            let slot = self.order[i];
            if let Some(n) = wanted.get_mut(&self.entries[slot])
                && *n > 0
            {
                *n -= 1;
                remap[slot] = None;
                if i < pinned_end {
                    priority -= 1;
                }
            }
        }

        // Insert immediately after the selected row in both orders. Pending
        // shuffled slots can precede that row in the displayed queue.
        let at = self
            .selected()
            .map_or(0, |slot| remap[..=slot].iter().flatten().count());
        let count = items.len();
        Self::check_size(remap.iter().flatten().count() + count)?;
        for (index, slot) in remap.iter_mut().flatten().enumerate() {
            *slot = if index < at { index } else { index + count };
        }
        let mut slots = remap.iter();
        self.entries
            .retain(|_| slots.next().is_some_and(Option::is_some));
        self.entries.splice(at..at, items);
        self.order.retain_mut(|slot| match remap[*slot] {
            Some(updated) => {
                *slot = updated;
                true
            }
            None => false,
        });
        self.order.splice(next..next, at..at + count);
        self.priority = priority + count;
        Ok(())
    }
}

#[derive(Default, PartialEq, Eq)]
enum Phase {
    #[default]
    Inactive,
    AwaitingPlayback,
    Armed,
}

/// Consume end-of-file once per open or replay. A short item may already be at
/// EOF on the first poll. Switching engines at EOF, however, preserves the
/// ended state until the user actually plays the item again.
#[derive(Default)]
pub struct EndOfItem {
    generation: u64,
    phase: Phase,
}

impl EndOfItem {
    pub fn opened(&mut self, generation: u64) {
        self.generation = generation;
        self.phase = Phase::Armed;
    }

    pub fn stop(&mut self) {
        self.phase = Phase::Inactive;
    }

    pub fn play(&mut self, replaying: bool) {
        if replaying || self.phase == Phase::Inactive {
            self.phase = Phase::AwaitingPlayback;
        }
    }

    pub fn observe(&mut self, generation: u64, ready: bool, ended: bool, held: bool) -> bool {
        if generation < self.generation {
            return false;
        }
        if generation != self.generation {
            self.generation = generation;
            if self.phase == Phase::Armed {
                self.phase = Phase::AwaitingPlayback;
            }
        }
        if self.phase == Phase::Inactive {
            return false;
        }
        if ready {
            self.phase = Phase::Armed;
        }
        if self.phase != Phase::Armed || !ended || held {
            return false;
        }
        self.phase = Phase::Inactive;
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use Repeat::{All, Off, One};
    use Step::{End, Next, Previous};

    fn paths(values: &[&str]) -> Vec<PathBuf> {
        values.iter().map(PathBuf::from).collect()
    }

    #[test]
    fn duplicate_slots_at_eof_advance_once_per_accepted_open() {
        let mut queue = PlayQueue::default();
        queue.replace(paths(&["A", "A", "B", "A"]));
        let mut eof = EndOfItem::default();
        for slot in 0..4 {
            assert_eq!(queue.selected(), Some(slot));
            let generation = 9 + slot as u64;
            eof.opened(generation);
            assert!(!eof.observe(generation - 1, false, true, false));
            // Short tracks may reach EOF before a playing poll.
            assert!(eof.observe(generation, false, true, false));
            assert!(!eof.observe(generation, false, true, false));
            if slot == 3 {
                assert_eq!(queue.target(End, Off), None);
            } else {
                let next = queue.target(End, Off).unwrap();
                assert_eq!(next, slot + 1);
                queue.select(next);
            }
        }
        queue.select(1);
        assert_eq!(queue.target(End, One), Some(1));
        assert_eq!(queue.target(Next, One), Some(2));
    }

    #[test]
    fn only_repeat_all_wraps_and_an_idle_queue_starts_at_the_first_slot() {
        let mut queue = PlayQueue::new(paths(&["A", "B"]));
        assert_eq!(queue.selected(), None);
        assert_eq!(queue.target(Next, Off), Some(0));
        queue.select(0);
        assert_eq!(queue.target(Previous, Off), Some(0));
        assert_eq!(queue.target(Previous, All), Some(1));
        queue.select(1);
        assert_eq!(queue.target(Previous, Off), Some(0));
        assert_eq!(queue.target(Next, Off), None);
        assert_eq!(queue.target(Next, One), None);
        assert_eq!(queue.target(Next, All), Some(0));
        assert_eq!(queue.target(End, All), Some(0));
        queue.clear();
        assert_eq!(queue.selected(), None);
        assert_eq!(queue.target(End, One), None);
        queue.enqueue(paths(&["C", "D"]), true).unwrap();
        assert_eq!(queue.target(End, Off), Some(0));
    }

    #[test]
    fn shuffled_pass_visits_every_slot_once_and_previous_retraces_it() {
        for len in [1, 2, 3, 32] {
            let mut queue = PlayQueue::new(vec!["same".into(); len]);
            let initial = len / 2;
            queue.select(initial);
            queue.toggle_shuffle();
            let mut pass = vec![initial];
            for _ in 1..len {
                let next = queue.target(End, Off).unwrap();
                assert!(!pass.contains(&next));
                pass.push(next);
                queue.select(next);
            }
            assert_eq!(queue.target(End, Off), None);
            assert_eq!(queue.target(Next, Off), None);
            assert_eq!(queue.target(End, One), queue.selected());
            assert_eq!(queue.target(End, All), Some(initial));
            for &slot in pass.iter().rev().skip(1) {
                assert_eq!(queue.target(Previous, Off), Some(slot));
                queue.select(slot);
            }
            assert_eq!(queue.target(Previous, All), pass.last().copied());
            queue.replace(paths(&["New", "Queue"]));
            assert!(queue.shuffled());
            assert_eq!(queue.selected(), Some(0));
            assert_eq!(queue.target(End, Off), Some(1));
        }
    }

    #[test]
    fn idle_shuffled_queue_starts_from_the_clicked_row() {
        let mut queue = PlayQueue::new(paths(&["A", "B", "C"]));
        queue.toggle_shuffle();
        let last = *queue.order.last().unwrap();
        queue.select(last);
        assert_eq!(queue.selected(), Some(last));
        for _ in 1..3 {
            let slot = queue.target(End, Off).unwrap();
            assert_ne!(slot, last);
            queue.select(slot);
        }
        assert_eq!(queue.target(End, Off), None);
    }

    #[test]
    fn play_next_preserves_history_and_unrequested_duplicates() {
        let mut queue = PlayQueue::new(paths(&["A", "A", "B", "C", "C"]));
        queue.select(1);
        queue.enqueue(paths(&["C", "A"]), true).unwrap();
        assert_eq!(queue.to_vec(), paths(&["A", "A", "C", "A", "B", "C"]));
        assert_eq!(queue.selected(), Some(1));
        queue.enqueue(paths(&["B", "B"]), false).unwrap();
        assert_eq!(&queue[6..], &paths(&["B", "B"]));
        queue.toggle_shuffle();
        // Rejecting an open must leave both cursor and priority unchanged.
        assert_eq!(queue.target(Next, Off), Some(2));
        assert_eq!(queue.selected(), Some(1));
        assert_eq!(queue.target(End, Off), Some(2));
        queue.select(2);
        assert_eq!(queue.target(End, Off), Some(3));
        queue.toggle_shuffle();
        assert_eq!(queue.selected(), Some(2));
        assert_eq!(queue.target(Next, Off), Some(3));
    }

    #[test]
    fn play_next_can_promote_an_earlier_displayed_slot_during_shuffle() {
        let mut queue = PlayQueue::new(paths(&["A", "B", "C"]));
        queue.select(2);
        queue.toggle_shuffle();
        queue.enqueue(paths(&["B", "A"]), true).unwrap();
        queue.enqueue(paths(&["A", "X"]), true).unwrap();
        assert_eq!(queue.to_vec(), paths(&["C", "A", "X", "B"]));
        assert_eq!(queue.selected(), Some(0));
        for expected in 1..4 {
            assert_eq!(queue.target(End, Off), Some(expected));
            queue.select(expected);
        }
        assert_eq!(queue.target(End, Off), None);
    }

    #[test]
    fn full_queue_allows_promotion_without_accepting_oversized_edits() {
        let mut queue = PlayQueue::new(vec!["A".into(); MAX_ENTRIES]);
        queue.select(0);
        queue.enqueue(paths(&["A"]), true).unwrap();
        assert!(queue.enqueue(paths(&["B"]), false).is_err());
        assert!(queue.enqueue(paths(&["A", "B"]), true).is_err());
        assert_eq!(queue.len(), MAX_ENTRIES);
        assert_eq!(queue.selected(), Some(0));
        queue.toggle_shuffle();
        assert_eq!(queue.target(Next, Off), Some(1));
    }

    #[test]
    fn ab_restart_holds_eof_and_a_failed_restart_releases_it_once() {
        let mut eof = EndOfItem::default();
        eof.opened(5);
        assert!(!eof.observe(5, false, true, true));
        assert!(!eof.observe(5, true, false, true)); // successful A-B restart
        assert!(!eof.observe(5, false, true, true));
        assert!(eof.observe(5, false, true, false)); // restart expired at EOF
        assert!(!eof.observe(5, false, true, false));
        eof.play(true);
        assert!(!eof.observe(5, false, true, false)); // replay not yet observed
        assert!(!eof.observe(5, true, false, false));
        assert!(eof.observe(5, false, true, false));
    }

    #[test]
    fn stop_replacement_and_engine_switch_reject_stale_end_events() {
        let mut eof = EndOfItem::default();
        eof.opened(7);
        eof.stop();
        assert!(!eof.observe(7, false, true, false));
        assert!(!eof.observe(8, true, false, false));
        assert!(!eof.observe(8, false, true, false));
        eof.play(false);
        assert!(!eof.observe(7, true, false, false));
        assert!(!eof.observe(7, false, true, false));
        assert!(!eof.observe(8, true, false, false));
        assert!(eof.observe(8, false, true, false));
        eof.opened(9);
        assert!(!eof.observe(8, false, true, false));
        assert!(!eof.observe(10, false, true, false)); // switching at EOF
        assert!(!eof.observe(10, true, false, false));
        assert!(!eof.observe(9, false, true, false));
        assert!(eof.observe(10, false, true, false));
    }
}

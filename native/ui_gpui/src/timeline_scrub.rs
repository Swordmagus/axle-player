use std::time::{Duration, Instant};

/// The gesture owns a single unsent target. A decoder runs at the preview rate
/// used by the native player even if the pointer reports hundreds of moves.
pub(super) struct Scrub {
    pub generation: u64,
    pub target: f64,
    pub grab_offset: f32,
    pub duration: f64,
    pub end: Option<End>,
    pub resume: bool,
    pub held: bool,
    pub last_accepted: Option<f64>,
    last_attempt: Option<Instant>,
    settle_at: Option<Instant>,
}

#[derive(Clone, Copy)]
pub(super) enum End { Commit, ResumeOnly }

impl Scrub {
    pub fn start(generation: u64, target: f64, duration: f64, grab_offset: f32, resume: bool) -> Self {
        Self { generation, target, duration, grab_offset, end: None, resume, held: true,
            last_accepted: None, last_attempt: None, settle_at: None }
    }

    /// The final target and the resume can need separate queue slots. Retain
    /// only the still-unsubmitted part, and retry while this media is current.
    pub fn release(&mut self, target: Option<f64>) {
        if !self.held { return; }
        self.held = false;
        self.last_attempt = None;
        self.settle_at = None;
        self.end = Some(if let Some(value) = target.or(self.last_accepted) {
            self.target = value;
            End::Commit
        } else {
            End::ResumeOnly
        });
    }

    pub fn submit_end(&mut self, now: Instant, mut commit: impl FnMut(f64) -> bool, mut play: impl FnMut() -> bool) -> bool {
        if self.held || self.end.is_none() || self.last_attempt.is_some_and(|t| now.duration_since(t) < Duration::from_millis(60)) {
            return false;
        }
        self.last_attempt = Some(now);
        if matches!(self.end, Some(End::Commit)) {
            if !commit(self.target) { return false; }
            self.end = Some(End::ResumeOnly);
        }
        if self.resume && !play() { return false; }
        self.end = None;
        true
    }

    pub fn preview(&mut self, now: Instant, submit: impl FnOnce(f64, bool) -> bool) {
        if !self.held || self.last_attempt.is_some_and(|sent| now.duration_since(sent) < Duration::from_millis(60)) {
            return;
        }
        let settled = self.last_accepted == Some(self.target);
        if settled && self.settle_at.is_none_or(|due| now < due) { return; }
        self.last_attempt = Some(now);
        if submit(self.target, settled) {
            if settled {
                self.settle_at = None;
            } else {
                self.last_accepted = Some(self.target);
                self.settle_at = Some(now + Duration::from_millis(100));
            }
        } else if settled {
            self.settle_at = Some(now + Duration::from_millis(60));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stalled_worker_accepts_one_final_then_one_resume() {
        let now = Instant::now();
        let mut scrub = Scrub::start(2, 20.0, 100.0, 0.0, true);
        scrub.preview(now, |_, _| true);
        scrub.release(Some(7.25));
        let mut commits = Vec::new();
        let mut play_attempts = 0;
        let mut play = || { play_attempts += 1; play_attempts == 3 };
        for tick in 0..9 {
            let submitted = scrub.submit_end(now + Duration::from_millis(tick * 30), |target| {
                commits.push(target);
                commits.len() == 2
            }, &mut play);
            assert_eq!(submitted, tick == 6);
        }
        assert_eq!(commits, [7.25, 7.25]);
        assert_eq!(play_attempts, 3);
        scrub.release(Some(99.0));
        assert!(scrub.end.is_none());
        scrub.preview(now + Duration::from_secs(2), |_, _| panic!("late preview"));
    }

    #[test]
    fn paused_capture_loss_commits_only_last_admitted_picture() {
        let now = Instant::now();
        let mut scrub = Scrub::start(15, 21.0, 100.0, 0.0, false);
        scrub.preview(now, |_, _| true);
        scrub.target = 63.0;
        scrub.preview(now + Duration::from_millis(100), |_, _| false);
        scrub.release(None);
        assert!(scrub.submit_end(now + Duration::from_millis(110), |t| t == 21.0, || panic!("paused item resumed")));
        assert!(scrub.end.is_none());
    }

    #[test]
    fn refining_uses_only_the_latest_still_held_target() {
        let now = Instant::now();
        let mut scrub = Scrub::start(8, 50.0, 120.0, 0.0, false);
        let mut sent = Vec::new();
        for (ms, position) in [(0, 50.0), (61, 62.0), (122, 48.0), (160, 48.0), (222, 48.0), (360, 48.0)] {
            scrub.target = position;
            scrub.preview(now + Duration::from_millis(ms), |time, exact| { sent.push((time, exact)); true });
        }
        assert_eq!(sent, [(50.0, false), (62.0, false), (48.0, false), (48.0, true)]);
        scrub.target = 30.0;
        scrub.preview(now + Duration::from_millis(400), |_, exact| !exact);
        scrub.release(Some(28.0));
        scrub.preview(now + Duration::from_millis(600), |_, _| panic!("refinement after release"));
        assert!(scrub.submit_end(now + Duration::from_millis(610), |t| t == 28.0, || false));
    }

    #[test]
    fn rejected_motion_preserves_refinement_when_the_pointer_returns() {
        let now = Instant::now();
        let mut scrub = Scrub::start(2, 10.0, 120.0, 0.0, false);
        scrub.preview(now, |t, exact| t == 10.0 && !exact);
        scrub.target = 15.4;
        scrub.preview(now + Duration::from_millis(65), |t, exact| t == 15.4 && !exact);
        scrub.target = 32.0;
        scrub.preview(now + Duration::from_millis(130), |_, _| false);
        scrub.target = 15.4;
        let mut refined = false;
        scrub.preview(now + Duration::from_millis(195), |t, exact| {
            refined = t == 15.4 && exact;
            true
        });
        assert!(refined);
    }
}

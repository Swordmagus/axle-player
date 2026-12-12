use std::time::{Duration, Instant};

/// The gesture owns a single unsent target. A decoder runs at the preview rate
/// used by the native player even if the pointer reports hundreds of moves.
pub(super) struct Scrub {
    pub generation: u64,
    pub target: f64,
    pub grab_offset: f32,
    pub duration: f64,
    pub origin: f64,
    pub failure: Option<&'static str>,
    deadline: Option<Instant>,
    pub end: Option<End>,
    pub resume: bool,
    pub held: bool,
    pub last_accepted: Option<f64>,
    last_attempt: Option<Instant>,
    settle_at: Option<Instant>,
}

#[derive(Clone, Copy)]
pub(super) enum End {
    Commit,
    ResumeOnly,
}

impl Scrub {
    pub fn start(
        generation: u64,
        target: f64,
        duration: f64,
        grab_offset: f32,
        resume: bool,
    ) -> Self {
        Self {
            generation,
            target,
            duration,
            grab_offset,
            end: None,
            resume,
            held: true,
            origin: target,
            failure: None,
            deadline: None,
            last_accepted: None,
            last_attempt: None,
            settle_at: None,
        }
    }

    /// A normal release accepts the pointer. Losing capture, app activation or
    /// Escape rolls back only if we actually moved the backend.
    pub fn release(&mut self, target: Option<f64>) {
        if !self.held {
            return;
        }
        self.held = false;
        self.last_attempt = None;
        self.settle_at = None;
        self.target = target.unwrap_or(self.origin);
        self.end = Some(if target.is_some() || self.last_accepted.is_some() {
            End::Commit
        } else {
            End::ResumeOnly
        });
    }

    fn reject(&mut self, message: &'static str) -> bool {
        self.end = None;
        self.failure = Some(message);
        true
    }

    pub fn submit_end(
        &mut self,
        now: Instant,
        mut commit: impl FnMut(f64) -> Result<bool, &'static str>,
        mut play: impl FnMut() -> Result<bool, &'static str>,
    ) -> bool {
        if self.held || self.end.is_none() {
            return false;
        }
        let deadline = *self
            .deadline
            .get_or_insert(now + Duration::from_millis(900));
        let expired = now >= deadline;
        if !expired
            && self
                .last_attempt
                .is_some_and(|t| now.duration_since(t) < Duration::from_millis(60))
        {
            return false;
        }
        self.last_attempt = Some(now);
        if matches!(self.end, Some(End::Commit)) {
            match if expired {
                Err("timeout")
            } else {
                commit(self.target)
            } {
                Ok(false) => return false,
                Err(_) => {
                    // Resume the original play state once even when seeking failed.
                    if self.resume {
                        let _ = play();
                    }
                    return self.reject("The player could not finish the seek. The timeline shows the current position.");
                }
                Ok(true) => self.end = Some(End::ResumeOnly),
            }
        }
        if self.resume {
            match if expired { Err("timeout") } else { play() } {
                Ok(false) => return false,
                Err(_) => return self.reject("Playback did not resume. Press Play to try again."),
                Ok(true) => {}
            }
        }
        self.end = None;
        true
    }

    pub fn preview(&mut self, now: Instant, submit: impl FnOnce(f64, bool) -> bool) {
        if !self.held
            || self
                .last_attempt
                .is_some_and(|sent| now.duration_since(sent) < Duration::from_millis(60))
        {
            return;
        }
        let settled = self.last_accepted == Some(self.target);
        if settled && self.settle_at.is_none_or(|due| now < due) {
            return;
        }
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
        let mut play = || {
            play_attempts += 1;
            Ok(play_attempts == 3)
        };
        for tick in 0..9 {
            let submitted = scrub.submit_end(
                now + Duration::from_millis(tick * 30),
                |target| {
                    commits.push(target);
                    Ok(commits.len() == 2)
                },
                &mut play,
            );
            assert_eq!(submitted, tick == 6);
        }
        assert_eq!(commits, [7.25, 7.25]);
        assert_eq!(play_attempts, 3);
        scrub.release(Some(99.0));
        assert!(scrub.end.is_none());
        scrub.preview(now + Duration::from_secs(2), |_, _| panic!("late preview"));
    }

    #[test]
    fn paused_capture_loss_rolls_back_to_start() {
        let now = Instant::now();
        let mut scrub = Scrub::start(15, 21.0, 100.0, 0.0, false);
        scrub.origin = 5.0;
        scrub.preview(now, |_, _| true);
        scrub.target = 63.0;
        scrub.preview(now + Duration::from_millis(100), |_, _| false);
        scrub.release(None);
        assert!(scrub.submit_end(
            now + Duration::from_millis(110),
            |t| Ok(t == 5.0),
            || panic!("paused item resumed")
        ));
        assert!(scrub.end.is_none());
    }

    #[test]
    fn busy_and_refused_finishes_are_bounded() {
        for rejected in [false, true] {
            let now = Instant::now();
            let mut scrub = Scrub::start(1, 4.0, 30.0, 0.0, false);
            scrub.release(Some(11.0));
            let mut attempts = 0;
            for step in 0..50 {
                scrub.submit_end(
                    now + Duration::from_millis(step * 60),
                    |_| {
                        attempts += 1;
                        if rejected { Err("no") } else { Ok(false) }
                    },
                    || panic!(),
                );
            }
            assert_eq!(attempts, if rejected { 1 } else { 15 });
            assert!(scrub.failure.is_some() && scrub.end.is_none());
        }
    }

    #[test]
    fn accepted_seek_never_repeats_on_resume_timeout() {
        let now = Instant::now();
        let mut scrub = Scrub::start(2, 4.0, 30.0, 0.0, true);
        scrub.release(Some(9.0));
        let mut seeks = 0;
        for step in 0..20 {
            scrub.submit_end(
                now + Duration::from_millis(step * 60),
                |_| {
                    seeks += 1;
                    Ok(true)
                },
                || Ok(false),
            );
        }
        assert_eq!(seeks, 1);
        assert!(scrub.failure.is_some() && scrub.end.is_none());
    }

    #[test]
    fn refining_uses_only_the_latest_still_held_target() {
        let now = Instant::now();
        let mut scrub = Scrub::start(8, 50.0, 120.0, 0.0, false);
        let mut sent = Vec::new();
        for (ms, position) in [
            (0, 50.0),
            (61, 62.0),
            (122, 48.0),
            (160, 48.0),
            (222, 48.0),
            (360, 48.0),
        ] {
            scrub.target = position;
            scrub.preview(now + Duration::from_millis(ms), |time, exact| {
                sent.push((time, exact));
                true
            });
        }
        assert_eq!(
            sent,
            [(50.0, false), (62.0, false), (48.0, false), (48.0, true)]
        );
        scrub.target = 30.0;
        scrub.preview(now + Duration::from_millis(400), |_, exact| !exact);
        scrub.release(Some(28.0));
        scrub.preview(now + Duration::from_millis(600), |_, _| {
            panic!("refinement after release")
        });
        assert!(scrub.submit_end(
            now + Duration::from_millis(610),
            |t| Ok(t == 28.0),
            || Ok(false)
        ));
    }

    #[test]
    fn rejected_motion_preserves_refinement_when_the_pointer_returns() {
        let now = Instant::now();
        let mut scrub = Scrub::start(2, 10.0, 120.0, 0.0, false);
        scrub.preview(now, |t, exact| t == 10.0 && !exact);
        scrub.target = 15.4;
        scrub.preview(now + Duration::from_millis(65), |t, exact| {
            t == 15.4 && !exact
        });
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

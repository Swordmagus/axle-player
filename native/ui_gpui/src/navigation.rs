use std::time::Instant;

use crate::Page;

pub(super) const ROWS: usize = Page::Settings as usize + 1;
const RESPONSE: f32 = 16.0;
const END_SECONDS: f32 = 0.82;

// Weights resolve against this frame's actual button centers. The Settings
// row can be pinned, the drawer can scroll, and either rail can change DPI.
#[derive(Clone, Copy)]
pub(super) struct Pose {
    position: [f32; ROWS],
    velocity: [f32; ROWS],
}

impl Pose {
    fn at(page: Page) -> Self {
        let mut position = [0.0; ROWS];
        position[page as usize] = 1.0;
        Self { position, velocity: [0.0; ROWS] }
    }

    pub(super) fn geometry(self, centers: [f32; ROWS], selected: Page) -> (f32, f32) {
        let origin = centers[selected as usize];
        let mut center = origin;
        let mut speed = 0.0;
        for (i, y) in centers.into_iter().enumerate() {
            center += self.position[i] * (y - origin);
            speed += self.velocity[i] * (y - origin);
        }
        // The recorded 16-DIP marker stretches by about 10 DIPs. Extend the
        // leading end as it travels; even a long hop keeps a single short mark.
        let stretch = (speed * 0.042).clamp(-10.0, 10.0);
        (center - 8.0 + stretch.min(0.0), 16.0 + stretch.abs())
    }
}

pub(super) struct Motion {
    origin: Pose,
    began: Instant,
}

impl Motion {
    pub(super) fn retarget(current: Option<&Self>, old: Page, now: Instant, reduce: bool) -> Option<Self> {
        if reduce {
            return None;
        }
        let (origin, _) = Self::sample(current, old, now, false);
        Some(Self { origin, began: now })
    }

    pub(super) fn sample(current: Option<&Self>, target: Page, now: Instant, reduce: bool) -> (Pose, bool) {
        let mut pose = Pose::at(target);
        let Some(motion) = current.filter(|_| !reduce) else { return (pose, false) };
        let t = now.saturating_duration_since(motion.began).as_secs_f32();
        if t >= END_SECONDS {
            return (pose, false);
        }
        // Closed-form critically damped response. Keep position and velocity
        // from the interrupted move; the path does not depend on repaint rate.
        let decay = (-RESPONSE * t).exp();
        for i in 0..ROWS {
            let delta = motion.origin.position[i] - pose.position[i];
            let initial_velocity = motion.origin.velocity[i];
            let coefficient = initial_velocity + RESPONSE * delta;
            pose.position[i] += (delta + coefficient * t) * decay;
            pose.velocity[i] = (initial_velocity - RESPONSE * coefficient * t) * decay;
        }
        (pose, true)
    }
}

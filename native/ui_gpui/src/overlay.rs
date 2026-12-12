//! Independent lifetimes for playback alerts, fullscreen headings and the pointer.
//! Never change the process-wide ShowCursor counter or a system preference.
use gpui::SharedString;
use std::time::{Duration, Instant};

const ALERT: Duration = Duration::from_secs(10);
const IDLE: Duration = Duration::from_secs(5);
const SLIDE: f32 = 0.125;

#[derive(Default)]
pub(super) struct Overlay {
    message: Option<(SharedString, Instant)>,
    last_pointer: Option<(i32, i32, Instant)>,
    cursor_hidden: bool,
    title_changed: Option<(Instant, f32, bool)>,
    pub title: f32,
}

impl Overlay {
    pub fn expire(&mut self, value: &mut Option<SharedString>, now: Instant) -> bool {
        let Some(text) = value else {
            self.message = None;
            return false;
        };
        if let Some((previous, start)) = &self.message
            && previous == text
        {
            if now.duration_since(*start) >= ALERT {
                *value = None;
                self.message = None;
                return true;
            }
        } else {
            self.message = Some((text.clone(), now));
        }
        false
    }

    pub fn reveal_title(
        &mut self,
        full: bool,
        show: bool,
        reduce_motion: bool,
        now: Instant,
    ) -> bool {
        let before = self.title;
        if !full {
            self.title_changed = None;
            self.title = 0.0;
        } else {
            if self.title_changed.is_none_or(|(_, _, old)| old != show) {
                self.title_changed = Some((now, before, show));
            }
            let (start, from, _) = self.title_changed.unwrap();
            let t = if reduce_motion {
                1.0
            } else {
                (now.duration_since(start).as_secs_f32() / SLIDE).min(1.0)
            };
            let to = if show { 1.0 } else { 0.0 };
            self.title = if t >= 1.0 {
                to
            } else {
                from + (to - from) * (1.0 - (1.0 - t).powi(3))
            };
        }
        self.title != before
    }

    pub fn animating(&self) -> bool {
        self.title_changed
            .is_some_and(|(_, _, show)| self.title != if show { 1.0 } else { 0.0 })
    }

    fn resting(&mut self, inside: Option<(i32, i32)>, now: Instant) -> bool {
        let Some((x, y)) = inside else {
            self.last_pointer = None;
            return false;
        };
        if let Some((a, b, last)) = self.last_pointer
            && (x, y) == (a, b)
        {
            return now.duration_since(last) >= IDLE;
        }
        self.last_pointer = Some((x, y, now));
        false
    }

    pub fn cursor(&mut self, hwnd: usize, enabled: bool, now: Instant) {
        if !enabled && self.last_pointer.is_none() && !self.cursor_hidden {
            return;
        }
        let mut point = Point { x: 0, y: 0 };
        // Check native ownership even while GPUI retains a stale hover flag.
        let ours = unsafe {
            GetForegroundWindow() as usize == hwnd
                && GetCursorPos(&mut point) != 0
                && WindowFromPoint(point) == hwnd
        };
        let hide = self.resting((enabled && ours).then_some((point.x, point.y)), now);
        unsafe {
            if ours && hide && (!self.cursor_hidden || GetCursor() != 0) {
                SetCursor(0);
            } else if ours && self.cursor_hidden && !hide && GetCursor() == 0 {
                SetCursor(LoadCursorW(0, 32512));
            }
        }
        self.cursor_hidden = hide;
    }
}

#[repr(C)]
#[derive(Clone, Copy)]
struct Point {
    x: i32,
    y: i32,
}
#[link(name = "user32")]
unsafe extern "system" {
    fn GetCursorPos(point: *mut Point) -> i32;
    fn WindowFromPoint(point: Point) -> usize;
    fn GetForegroundWindow() -> isize;
    fn GetCursor() -> usize;
    fn SetCursor(cursor: usize) -> usize;
    fn LoadCursorW(instance: usize, name: usize) -> usize;
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn a_new_error_has_its_own_deadline() {
        let mut state = Overlay::default();
        let mut text = Some("first".into());
        let now = Instant::now();
        assert!(!state.expire(&mut text, now));
        text = Some("second".into());
        assert!(!state.expire(&mut text, now + ALERT));
        assert!(!state.expire(&mut text, now + ALERT + Duration::from_millis(9999)));
        assert!(state.expire(&mut text, now + ALERT + ALERT));
        assert!(text.is_none());
    }
    #[test]
    fn exact_idle_deadline_restarts_on_motion_or_focus_loss() {
        let mut state = Overlay::default();
        let now = Instant::now();
        let start = Some((50, 14));
        assert!(!state.resting(start, now));
        assert!(!state.resting(start, now + Duration::from_millis(4999)));
        assert!(state.resting(start, now + IDLE));
        assert!(!state.resting(Some((51, 14)), now + IDLE));
        assert!(!state.resting(None, now + IDLE));
        assert!(!state.resting(start, now + IDLE + IDLE));
    }
    #[test]
    fn title_motion_can_reverse_and_respects_reduced_motion() {
        let mut state = Overlay::default();
        let now = Instant::now();
        state.reveal_title(true, true, false, now);
        let mid = now + Duration::from_millis(45);
        state.reveal_title(true, true, false, mid);
        let height = state.title;
        assert!(height > 0. && height < 1.);
        state.reveal_title(true, false, false, mid);
        assert_eq!(state.title, height);
        state.reveal_title(true, false, true, mid);
        assert_eq!(state.title, 0.);
        state.reveal_title(true, true, true, mid);
        assert_eq!(state.title, 1.);
        state.reveal_title(false, true, false, mid);
        assert_eq!(state.title, 0.);
    }
}

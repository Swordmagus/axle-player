//! Event-driven UI wakeup scheduler and playback tick loop (BUG-016 / R07).
//!
//! Suspends UI polling to 0 Hz (`PollPlan::WaitIndefinitely`) whenever the player
//! is idle, paused in foreground or background, retired, or playing with hidden
//! controls (when backend dirty wake is connected), while guaranteeing zero EOF
//! starvation and instantaneous wake on user input, window events, or state changes.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::{
    fs,
    future::Future,
    pin::pin,
    sync::{Arc, Mutex},
    task::Poll,
    time::{Duration, Instant},
};

use gpui::{Context, Window};
use media_player_client::queue::Step;
use media_player_client::routing::SourceKind;

use crate::{
    Command, MediaApp, Menu, controls,
    playback::{Capability, Engine, LoopAction, LoopMarkers, Navigation},
    transport_flyout,
};

#[derive(Default)]
struct WakeInner {
    pending: bool,
    closed: bool,
    waiter: Option<futures_channel::oneshot::Sender<()>>,
}

/// Coalescing, allocation-minimal wake signal shared across UI callbacks,
/// window observers, and optional backend dirty listeners.
#[derive(Clone)]
pub(crate) struct WakeHandle {
    inner: Arc<Mutex<WakeInner>>,
}

impl WakeHandle {
    pub(crate) fn notify(&self) {
        let waiter = if let Ok(mut guard) = self.inner.lock() {
            if let Some(tx) = guard.waiter.take() {
                Some(tx)
            } else {
                guard.pending = true;
                None
            }
        } else {
            None
        };
        if let Some(tx) = waiter {
            let _ = tx.send(());
        }
    }

    pub(crate) fn close(&self) {
        let waiter = if let Ok(mut guard) = self.inner.lock() {
            guard.closed = true;
            guard.waiter.take()
        } else {
            None
        };
        if let Some(tx) = waiter {
            let _ = tx.send(());
        }
    }
}

pub(crate) struct WakeReceiver {
    inner: Arc<Mutex<WakeInner>>,
}

impl WakeReceiver {
    fn prepare_wait(&self) -> Result<Option<futures_channel::oneshot::Receiver<()>>, ()> {
        let Ok(mut guard) = self.inner.lock() else {
            return Err(());
        };
        if guard.closed {
            return Err(());
        }
        if guard.pending {
            guard.pending = false;
            return Ok(None);
        }
        let (tx, rx) = futures_channel::oneshot::channel();
        guard.waiter = Some(tx);
        Ok(Some(rx))
    }

    fn clear_waiter(&self) {
        if let Ok(mut guard) = self.inner.lock() {
            guard.waiter = None;
        }
    }

    fn is_closed(&self) -> bool {
        self.inner.lock().map_or(true, |guard| guard.closed)
    }

    /// Sleep indefinitely at 0 Hz until `WakeHandle::notify()` or `close()`.
    pub(crate) async fn wait(&self) -> bool {
        match self.prepare_wait() {
            Err(()) => false,
            Ok(None) => true,
            Ok(Some(rx)) => {
                let _ = rx.await;
                !self.is_closed()
            }
        }
    }

    /// Sleep until either `WakeHandle::notify()` fires or `timer` completes.
    pub(crate) async fn wait_or<F>(&self, timer: F) -> bool
    where
        F: Future<Output = ()>,
    {
        let rx = match self.prepare_wait() {
            Err(()) => return false,
            Ok(None) => return true,
            Ok(Some(rx)) => rx,
        };
        let mut rx = pin!(rx);
        let mut timer = pin!(timer);
        std::future::poll_fn(|cx| {
            if rx.as_mut().poll(cx).is_ready() {
                return Poll::Ready(());
            }
            if timer.as_mut().poll(cx).is_ready() {
                return Poll::Ready(());
            }
            Poll::Pending
        })
        .await;
        self.clear_waiter();
        !self.is_closed()
    }
}

pub(crate) fn wake_channel() -> (WakeHandle, WakeReceiver) {
    let inner = Arc::new(Mutex::new(WakeInner::default()));
    (
        WakeHandle {
            inner: Arc::clone(&inner),
        },
        WakeReceiver { inner },
    )
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum PollPlan {
    /// True 0 Hz idle wakeup: no periodic timer is armed until an event arrives.
    WaitIndefinitely,
    /// Wake after at most this bounded delay (or immediately on `WakeHandle::notify()`).
    WaitUntil(Duration),
}

/// Pure, testable inputs to the event-driven UI wakeup planner.
#[derive(Clone, Copy, Debug, Default)]
pub(crate) struct PollInput {
    pub(crate) has_player: bool,
    pub(crate) closing: bool,
    pub(crate) chrome_animating: bool,
    pub(crate) overlay_animating: bool,
    pub(crate) opening_route: bool,
    pub(crate) state_opening: bool,
    pub(crate) scrubbing: bool,
    pub(crate) volume_dragging: bool,
    pub(crate) has_media: bool,
    pub(crate) playing: bool,
    pub(crate) ready: bool,
    pub(crate) retired: bool,
    pub(crate) controls_visible: bool,
    pub(crate) position_secs: f64,
    pub(crate) duration_secs: f64,
    pub(crate) mpc_native_captions: bool,
    pub(crate) ab_loop_active: bool,
    pub(crate) disc_nav_active: bool,
    pub(crate) backend_dirty_wired: bool,
    pub(crate) transient_deadline: Option<Duration>,
}

const ANIMATION_INTERVAL: Duration = Duration::from_millis(12);
const INTERACTIVE_INTERVAL: Duration = Duration::from_millis(16);
const CLOSING_OR_DRAG_INTERVAL: Duration = Duration::from_millis(33);
const VISIBLE_CLOCK_INTERVAL: Duration = Duration::from_millis(100);
const CAPTION_OR_LOOP_INTERVAL: Duration = Duration::from_millis(100);
const EOF_GUARD_TIGHT: Duration = Duration::from_millis(250);
const EOF_GUARD_MIN: Duration = Duration::from_millis(500);
const EOF_GUARD_MAX: Duration = Duration::from_millis(2000);
const LIVE_PLAYBACK_GUARD: Duration = Duration::from_millis(1000);

fn clamp_deadline(base: Option<Duration>, limit: Option<Duration>) -> Option<Duration> {
    match (base, limit) {
        (Some(a), Some(b)) => Some(a.min(b)),
        (Some(a), None) | (None, Some(a)) => Some(a),
        (None, None) => None,
    }
}

/// Compute the next wakeup interval from pure UI and playback state.
///
/// Guarantees:
/// - Idle, paused (foreground or background), and retired states with no active
///   transient deadline suspend completely to `WaitIndefinitely` (0 Hz).
/// - Playing with hidden controls suspends to 0 Hz when backend dirty notifications
///   are active, or uses an EOF-bounded low-frequency safety wake (tightening near
///   EOF so queue/repeat transitions never starve).
/// - Active playback with visible controls ticks at 100 ms for clock/scrubber
///   progress and auto-hide transitions.
pub(crate) fn compute_poll_plan(input: &PollInput) -> PollPlan {
    if input.chrome_animating || input.overlay_animating {
        return PollPlan::WaitUntil(ANIMATION_INTERVAL);
    }
    if input.opening_route || input.state_opening || input.scrubbing {
        return PollPlan::WaitUntil(INTERACTIVE_INTERVAL);
    }
    if input.closing || input.volume_dragging {
        return PollPlan::WaitUntil(CLOSING_OR_DRAG_INTERVAL);
    }

    let mut next = input.transient_deadline;

    if input.has_player && input.has_media && !input.retired {
        if input.playing {
            let playback_interval = if input.controls_visible {
                Some(VISIBLE_CLOCK_INTERVAL)
            } else if input.mpc_native_captions || input.ab_loop_active || input.disc_nav_active {
                Some(CAPTION_OR_LOOP_INTERVAL)
            } else if input.backend_dirty_wired {
                None
            } else if input.duration_secs.is_finite() && input.duration_secs > 0.0 {
                let remaining = (input.duration_secs - input.position_secs).max(0.0);
                if remaining <= 3.0 {
                    Some(EOF_GUARD_TIGHT)
                } else {
                    let half = Duration::from_secs_f64(
                        (remaining * 0.5)
                            .clamp(EOF_GUARD_MIN.as_secs_f64(), EOF_GUARD_MAX.as_secs_f64()),
                    );
                    Some(half)
                }
            } else {
                Some(LIVE_PLAYBACK_GUARD)
            };
            next = clamp_deadline(next, playback_interval);
        } else if input.disc_nav_active && input.ready && input.controls_visible {
            // Interactive disc menu with visible chrome can auto-hide after idle.
            next = clamp_deadline(next, Some(EOF_GUARD_TIGHT));
        }
    }

    match next {
        Some(delay) => PollPlan::WaitUntil(delay.max(Duration::from_millis(1))),
        None => PollPlan::WaitIndefinitely,
    }
}

impl MediaApp {
    fn next_transient_deadline(&self, now: Instant) -> Option<Duration> {
        let mut earliest: Option<Duration> = None;
        let clamp_instant = |acc: Option<Duration>, target: Instant| {
            clamp_deadline(acc, Some(target.saturating_duration_since(now)))
        };
        if let Some(deadline) = self.overlay.alert_deadline() {
            earliest = clamp_instant(earliest, deadline);
        }
        if let Some(deadline) = self.overlay.cursor_deadline() {
            earliest = clamp_instant(earliest, deadline);
        }
        if let Some(request) = &self.volume_request {
            earliest = clamp_instant(earliest, request.deadline);
        }
        if self.profile_pending() != 0 {
            earliest = clamp_deadline(earliest, Some(Duration::from_millis(50)));
        }
        if self.equalizer.as_ref().is_some_and(|e| e.pending) {
            earliest = clamp_deadline(earliest, Some(Duration::from_millis(33)));
        }
        if !self.transport_windows.is_empty() {
            earliest = clamp_deadline(earliest, Some(Duration::from_millis(100)));
        }
        if self.reports_open() {
            earliest = clamp_deadline(earliest, Some(Duration::from_millis(250)));
        }
        for change in self.pending_tracks.iter().flatten() {
            earliest = clamp_instant(earliest, change.next);
        }
        if let Some(probe) = &self.fullscreen_probe {
            match probe.next {
                Some(deadline) => earliest = clamp_instant(earliest, deadline),
                None => earliest = clamp_deadline(earliest, Some(Duration::from_millis(33))),
            }
        }
        if self.options.trace.is_some()
            && self.state.ready()
            && !self.closing
            && let Some((_, next, reads)) = self.format_trace
            && reads < 2
        {
            earliest = clamp_instant(earliest, next);
        }
        earliest
    }

    pub(super) fn tick(&mut self, window: &mut Window, cx: &mut Context<Self>) -> PollPlan {
        self.reports.journal.set_ui_idle(false);
        self.check_reports(window, cx);
        let now = Instant::now();
        if self.overlay.expire(&mut self.error, now) {
            cx.notify();
        }
        if self.volume_grab_offset.is_none()
            && self
                .volume_request
                .as_ref()
                .is_some_and(|r| now >= r.deadline)
        {
            self.volume_request = None;
            cx.notify();
        }
        let pending = self.profile_pending();
        if pending != 0 {
            self.drain_profile(false);
            if self.profile_pending() != pending {
                cx.notify();
            }
        }
        if self.scrub.as_ref().is_some_and(|scrub| scrub.held)
            && !controls::owns_mouse_capture(self.hwnd)
        {
            self.cancel_scrub(cx);
        }
        if self.volume_grab_offset.is_some() && !controls::owns_mouse_capture(self.hwnd) {
            self.finish_volume_drag(cx);
        }
        if !self.transport_windows.is_empty()
            && self.transport_windows.lost_activation(self.hwnd as isize)
        {
            self.dismiss_menu();
            self.transport_windows.close(cx);
            self.sync_menu_focus(window, cx);
            cx.notify();
        }
        let polled = self.player.as_ref().and_then(|p| p.poll());
        if let Some(state) = polled {
            if self.options.trace.is_some() {
                if [
                    Capability::RtxAvailable,
                    Capability::RtxRequested,
                    Capability::RtxConfigured,
                ]
                .iter()
                .any(|&flag| self.state.supports(flag) != state.supports(flag))
                {
                    self.options.record(&format!(
                        "renderer generation={} available={} requested={} configured={}",
                        state.generation,
                        state.supports(Capability::RtxAvailable),
                        state.supports(Capability::RtxRequested),
                        state.supports(Capability::RtxConfigured)
                    ));
                }
                self.poll_counts.1 += 1;
                self.poll_counts.2 += u32::from(self.state != state);
                if self.poll_counts.0.elapsed() >= Duration::from_secs(10) {
                    self.options.record(&format!(
                        "poll count={} changed={} playing={} active={}",
                        self.poll_counts.1,
                        self.poll_counts.2,
                        state.playing(),
                        window.is_window_active()
                    ));
                    self.poll_counts = (Instant::now(), 0, 0);
                }
            }
            let opening_failure = self
                .opening_route
                .is_some_and(|(generation, _)| generation == state.generation)
                && (state.failed()
                    || (state.ended() && Self::empty_opening_end(&state, self.current_source())));
            if self.observe_opening_route(&state, cx) {
                return PollPlan::WaitUntil(INTERACTIVE_INTERVAL);
            }
            if self.volume_request.as_ref().is_some_and(|request| {
                request.generation != state.generation
                    || (self.volume_grab_offset.is_none() && request.percent == state.volume)
            }) {
                self.volume_request = None;
                cx.notify();
            }
            if self.closing && state.retired() {
                window.remove_window();
                return PollPlan::WaitIndefinitely;
            }
            if self.state != state {
                if state.retired() && !self.state.retired() && !self.closing {
                    self.options.record("playback graph retired");
                }
                let show_progress = !self.now_playing
                    || self.chrome.opacity > 0.0
                    || self.state.playing() != state.playing()
                    || self.state.extent != state.extent
                    || self.state.surface_generation != state.surface_generation
                    || state.error().is_some();
                if self.state.generation != state.generation {
                    self.navigation = None;
                    self.audio_delay = None;
                    self.subtitle_delay = None;
                    self.next_navigation = Instant::now();
                }
                if self.state.extent == 0 && state.extent != 0 {
                    self.options.record(&format!(
                        "video-ready {} {}",
                        self.engine.id(),
                        state.extent
                    ));
                }
                if !opening_failure
                    && self.opening_route.is_none()
                    && let Some(error) = state.error()
                    && (self.state.generation != state.generation
                        || self.state.error().as_ref() != Some(&error))
                {
                    self.error = Some(self.reports.ui_error(
                        "playback",
                        "MediaApp::tick",
                        "The active engine reported a playback error.",
                        error.into(),
                    ));
                }
                self.state = state;
                if show_progress {
                    cx.notify();
                }
            }
            if let Some(player) = self.player.as_ref() {
                if (self.disc || self.menu.is_some_and(Self::navigation_menu))
                    && Instant::now() >= self.next_navigation
                {
                    self.next_navigation = Instant::now() + Duration::from_millis(250);
                    let navigation = player.navigation();
                    if navigation != self.navigation {
                        self.navigation = navigation;
                        cx.notify();
                    }
                }
                if self.engine == Engine::MpcNative {
                    if let Some(current) = player.subtitle_update(&mut self.subtitle_cursor) {
                        self.rendered_subtitle = current.into();
                        cx.notify();
                    }
                    let serial = self
                        .bitmap_subtitle
                        .as_ref()
                        .map_or(0, |picture| picture.serial);
                    if let Some(updated) = player.bitmap_subtitle(serial) {
                        self.bitmap_subtitle.set(updated, cx);
                        cx.notify();
                    }
                }
                if let Some(scrub) = self.scrub.as_mut() {
                    if scrub.generation != self.state.generation
                        || self.closing
                        || self.state.retired()
                        || (!self.state.opening() && !self.state.ready())
                    {
                        self.scrub = None;
                        cx.notify();
                    } else if !self.state.can_seek() || scrub.failure.is_some() {
                        let reason = scrub
                            .failure
                            .unwrap_or("This source no longer supports seeking.");
                        self.error =
                            Some(self.reports.issue("playback", "MediaApp::end_scrub", reason));
                        self.scrub = None;
                        cx.notify();
                    } else if scrub.held {
                        let generation = scrub.generation;
                        scrub.preview(Instant::now(), |target, settled| {
                            if settled {
                                player.refine_scrub(generation, target)
                            } else {
                                player.scrub(generation, target, false)
                            }
                        });
                    } else if scrub.end.is_some() {
                        if Self::submit_scrub_end(player, scrub) {
                            cx.notify();
                        }
                    } else if !player.seek_pending(scrub.generation) {
                        self.scrub = None;
                        cx.notify();
                    }
                }
                if self.loop_markers.has_start() && self.scrub.is_none() {
                    let old = self.loop_markers;
                    if !player.loop_action(LoopAction::Poll, &mut self.loop_markers) {
                        self.loop_markers = LoopMarkers::default();
                    }
                    if self.loop_markers != old {
                        cx.notify();
                    }
                }
                if let Some(editor) = self.equalizer.as_mut()
                    && editor.pending
                    && let Some(applied) = player.equalizer_result(editor.generation)
                {
                    if applied {
                        self.confirmed_equalizer = Some((editor.generation, editor.settings));
                        self.equalizer = None;
                        window.focus(&self.focus, cx);
                    } else {
                        editor.pending = false;
                        editor.error = true;
                    }
                    cx.notify();
                }
            }
            let held = self.loop_markers.active()
                || self.scrub.is_some()
                || self.route_work.waiting()
                || self.import_cancel.is_some()
                || self.picker_open
                || self.closing;
            if self.end_of_item.observe(
                self.state.generation,
                self.state.ready(),
                self.state.ended(),
                held,
            ) && !matches!(self.current_source(), SourceKind::Address | SourceKind::Capture)
            {
                self.record_slot("queue-eof");
                self.select_adjacent(Step::End, cx);
            }
        }
        if self.menu_session != self.state.generation
            && (self.menu_anchor().is_some_and(transport_flyout::is_root)
                || self.menu.is_some_and(|menu| {
                    matches!(
                        menu,
                        Menu::Languages
                            | Menu::SubtitleTracks
                            | Menu::AudioTracks
                            | Menu::SubtitleTiming
                            | Menu::AudioTiming
                            | Menu::SubtitleStyles
                    ) || Self::navigation_menu(menu)
                }))
        {
            self.dismiss_menu();
            self.menu_tracks.clear();
            self.sync_menu_focus(window, cx);
            cx.notify();
        }
        if self.options.trace.is_some() && self.state.ready() && !self.closing {
            self.trace_playback_formats();
        }
        self.refresh_track_acknowledgements(cx);
        self.advance_fullscreen_probe(window, cx);
        let layout = self.transport_layout(window);
        if self.update_chrome(window, &layout, cx) {
            cx.notify();
        }

        let controls_visible = !self.now_playing || self.chrome.opacity > 0.0;
        let disc_nav_active = self.disc
            && (self.navigation.as_ref().is_some_and(Navigation::interactive)
                || self.menu.is_some_and(Self::navigation_menu));
        let input = PollInput {
            has_player: self.player.is_some(),
            closing: self.closing,
            chrome_animating: self.chrome.animating(),
            overlay_animating: self.overlay.animating(),
            opening_route: self.opening_route.is_some(),
            state_opening: self.state.opening(),
            scrubbing: self.scrub.is_some(),
            volume_dragging: self.volume_grab_offset.is_some(),
            has_media: self.current.is_some(),
            playing: self.state.playing(),
            ready: self.state.ready(),
            retired: self.state.retired(),
            controls_visible,
            position_secs: self.state.position,
            duration_secs: self.state.duration,
            mpc_native_captions: self.engine == Engine::MpcNative && self.state.playing(),
            ab_loop_active: self.loop_markers.has_start(),
            disc_nav_active,
            // Connected to playback_client::StateNotifier when the wake listener thread started.
            backend_dirty_wired: self.backend_wake_active,
            transient_deadline: self.next_transient_deadline(Instant::now()),
        };
        let plan = compute_poll_plan(&input);
        if matches!(plan, PollPlan::WaitIndefinitely) {
            self.reports.journal.set_ui_idle(true);
        }
        plan
    }

    fn trace_playback_formats(&mut self) {
        let now = Instant::now();
        let id = self.state.generation;
        let (generation, next, reads) =
            self.format_trace
                .get_or_insert((id, now + Duration::from_millis(650), 0));
        if *generation != id {
            self.format_trace = None;
            return;
        }
        if *reads >= 2 || now < *next {
            return;
        }
        *reads += 1;
        *next = now + Duration::from_secs(2);
        if let Some(formats) = self.player.as_ref().and_then(|p| p.active_formats(id)) {
            self.options
                .record(&format!("active-formats generation={id} {formats:?}"));
        }
    }

    fn advance_fullscreen_probe(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(probe) = &mut self.fullscreen_probe else {
            return;
        };
        let now = Instant::now();
        if probe.next.is_none() {
            if self.state.extent != 0 && self.state.playing() {
                probe.original = Some(window.viewport_size());
                probe.next = Some(now + Duration::from_millis(500));
            }
            return;
        }
        if probe.next.is_some_and(|time| now < time) {
            return;
        }
        let mut passed = true;
        if probe.toggles != 0 {
            let viewport = window.viewport_size();
            let full = window.is_fullscreen();
            passed = full == (probe.toggles % 2 == 1)
                && if full {
                    viewport.width > probe.original.unwrap_or_default().width
                } else {
                    probe.original == Some(viewport)
                };
            probe.observations.push(format!(
                "{{\"fullscreen\":{full},\"width\":{},\"height\":{},\"passed\":{passed}}}",
                f32::from(viewport.width),
                f32::from(viewport.height),
            ));
        }
        if !passed || probe.toggles == 4 {
            if let Some(path) = &self.options.smoke_report {
                let report = format!(
                    "{{\"scripted\":true,\"passed\":{passed},\"transitions\":[{}]}}\n",
                    probe.observations.join(",")
                );
                let _ = fs::write(path, report);
            }
            self.fullscreen_probe = None;
            if self.request_close(cx) {
                window.remove_window();
            }
        } else {
            probe.toggles += 1;
            probe.next = Some(now + Duration::from_millis(650));
            if let Some(player) = &self.player {
                player.trace_f11();
            }
            self.command(Command::Fullscreen, window, cx);
        }
    }
}

#[cfg(test)]
mod polling_policy_tests {
    use super::*;

    fn idle_input() -> PollInput {
        PollInput {
            has_player: true,
            ..PollInput::default()
        }
    }

    #[test]
    fn idle_paused_and_retired_states_suspend_to_zero_hz() {
        // Home / Library / Settings with no media -> 0 Hz.
        assert_eq!(compute_poll_plan(&idle_input()), PollPlan::WaitIndefinitely);

        // Paused foreground or 1-hour background dwell with no transient timer -> 0 Hz.
        let paused = PollInput {
            has_media: true,
            ready: true,
            playing: false,
            controls_visible: true,
            duration_secs: 600.0,
            position_secs: 120.0,
            ..idle_input()
        };
        assert_eq!(compute_poll_plan(&paused), PollPlan::WaitIndefinitely);

        // Retired playback graph -> 0 Hz.
        let retired = PollInput {
            retired: true,
            ready: false,
            ..paused
        };
        assert_eq!(compute_poll_plan(&retired), PollPlan::WaitIndefinitely);
    }

    #[test]
    fn hidden_controls_playback_suspends_with_dirty_notify_and_guards_eof_without_it() {
        let hidden_playing_wired = PollInput {
            has_media: true,
            ready: true,
            playing: true,
            controls_visible: false,
            duration_secs: 120.0,
            position_secs: 10.0,
            backend_dirty_wired: true,
            ..idle_input()
        };
        assert_eq!(
            compute_poll_plan(&hidden_playing_wired),
            PollPlan::WaitIndefinitely
        );

        // Without backend dirty notification, safety wake stays low-frequency far from EOF
        // and tightens to 250ms in the final 3 seconds so EOF never starves.
        let far_from_eof = PollInput {
            backend_dirty_wired: false,
            ..hidden_playing_wired
        };
        assert_eq!(
            compute_poll_plan(&far_from_eof),
            PollPlan::WaitUntil(EOF_GUARD_MAX)
        );
        let near_eof = PollInput {
            position_secs: 118.5,
            ..far_from_eof
        };
        assert_eq!(
            compute_poll_plan(&near_eof),
            PollPlan::WaitUntil(EOF_GUARD_TIGHT)
        );

        // Visible controls during playback update the clock smoothly.
        let visible_playing = PollInput {
            controls_visible: true,
            ..far_from_eof
        };
        assert_eq!(
            compute_poll_plan(&visible_playing),
            PollPlan::WaitUntil(VISIBLE_CLOCK_INTERVAL)
        );
    }

    #[test]
    fn interactive_animations_scrubbing_and_transient_deadlines_take_priority() {
        let base = idle_input();
        assert_eq!(
            compute_poll_plan(&PollInput {
                chrome_animating: true,
                ..base
            }),
            PollPlan::WaitUntil(ANIMATION_INTERVAL)
        );
        assert_eq!(
            compute_poll_plan(&PollInput {
                overlay_animating: true,
                ..base
            }),
            PollPlan::WaitUntil(ANIMATION_INTERVAL)
        );
        assert_eq!(
            compute_poll_plan(&PollInput {
                opening_route: true,
                ..base
            }),
            PollPlan::WaitUntil(INTERACTIVE_INTERVAL)
        );
        assert_eq!(
            compute_poll_plan(&PollInput {
                state_opening: true,
                has_media: true,
                playing: false,
                ..base
            }),
            PollPlan::WaitUntil(INTERACTIVE_INTERVAL)
        );
        assert_eq!(
            compute_poll_plan(&PollInput {
                scrubbing: true,
                ..base
            }),
            PollPlan::WaitUntil(INTERACTIVE_INTERVAL)
        );
        assert_eq!(
            compute_poll_plan(&PollInput {
                closing: true,
                ..base
            }),
            PollPlan::WaitUntil(CLOSING_OR_DRAG_INTERVAL)
        );
        assert_eq!(
            compute_poll_plan(&PollInput {
                transient_deadline: Some(Duration::from_millis(450)),
                ..base
            }),
            PollPlan::WaitUntil(Duration::from_millis(450))
        );
    }

    #[test]
    fn wake_channel_coalesces_notifications_and_terminates_on_close() {
        let (handle, rx) = wake_channel();
        // Multiple notifications before wait coalesce cleanly into one immediate wake.
        handle.notify();
        handle.notify();
        assert!(matches!(rx.prepare_wait(), Ok(None)));
        // Subsequent prepare_wait arms a fresh waiter.
        let mut waiter = rx.prepare_wait().expect("channel still open").expect("armed");
        handle.notify();
        assert!(waiter.try_recv().ok().flatten().is_some());
        // Closing unblocks and signals termination.
        handle.close();
        assert!(rx.prepare_wait().is_err());
        assert!(rx.is_closed());
    }
}

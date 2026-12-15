use std::{panic::Location, rc::Rc, time::{Duration, Instant}};

use gpui::{Context, Div, FontWeight, Role, SharedString, Stateful, Window, div, prelude::*, px, rgb};
use gpui_windows::PresentationProbe;

use crate::{Action, Command, MediaApp, controls::ui_button, diagnostics::{ContextInfo, Journal, Observation, Severity, incidents}, dialogs};
use media_player_client::Player;
mod evidence;

struct PaintRequest {
    action: &'static str,
    site: &'static Location<'static>,
    start: Instant,
    submissions: u64,
    built: bool,
    reported: bool,
}

pub(super) struct Reporter {
    pub journal: Rc<Journal>,
    probe: PresentationProbe,
    waiting: Option<PaintRequest>,
    last_failures: u64,
    next_health: Instant,
    last_native: u64,
    dialog_revision: (Option<u64>, u64),
    expanded_incident: Option<String>,
}

impl Reporter {
    pub fn new(hwnd: usize, journal: Rc<Journal>) -> Self {
        Self { journal, probe: PresentationProbe::new(hwnd), waiting: None, last_failures: 0,
               next_health: Instant::now(), last_native: 0, dialog_revision: (None, 0), expanded_incident: None }
    }

    #[track_caller]
    pub fn expect_paint(&mut self, action: &'static str) {
        let submissions = self.probe.read().accepted;
        if self.waiting.as_ref().is_some_and(|w| !w.built || w.submissions == submissions) { return; }
        self.clear_wait();
        self.waiting = Some(PaintRequest {
            action, site: Location::caller(), start: Instant::now(), submissions, built: false, reported: false,
        });
    }

    pub fn view_built(&mut self) {
        if let Some(w) = &mut self.waiting { w.built = true; }
    }

    fn clear_wait(&mut self) {
        if self.waiting.take().is_some_and(|w| w.reported) {
            self.journal.clear("presentation", "input_without_paint");
        }
    }

    pub fn record_native(&mut self, player: &Player, context: ContextInfo) {
        for _ in 0..16 {
            let Some(n) = player.next_native_diagnostic(self.last_native) else { break };
            let stamp = crate::diagnostics::NativeStamp {
                sequence: n.sequence, age_ms: Some(n.age_ms), code_domain: n.code_domain,
                context: ContextInfo { engine: Some(n.engine.id()), generation: Some(n.generation),
                    route: if context.generation == Some(n.generation) { context.route } else { None }, window_mode: None },
            };
            if n.missed > 0 {
                let gap = crate::diagnostics::NativeStamp { age_ms: None, code_domain: None, context: ContextInfo::default(), ..stamp };
                if !self.journal.record(Observation::new(Severity::Warning, "native playback", "records_overwritten", "Reporter::record_native",
                    "The native ring overwrote earlier observations. Evidence counts missing records before the associated native sequence.",
                    None, Some(n.missed.min(i64::MAX as u64) as i64)), Some(gap)) { break; }
                // Commit the identified gap independently so a retry cannot count it twice.
                self.last_native = n.sequence - 1;
            }
            let severity = if n.severity == "warning" { Severity::Warning } else { Severity::Error };
            if !self.journal.record(Observation::new(severity, "native playback", n.cause, &n.function,
                "The native playback controller or engine reported this condition.", None,
                n.code.map(i64::from)).at(n.file, n.line), Some(stamp)) { break; }
            self.last_native = n.sequence;
        }
    }

    #[track_caller]
    pub fn issue(&self, category: &'static str, function: &'static str, message: &'static str) -> SharedString {
        self.ui_error(category, function, message, message.into())
    }

    #[track_caller]
    pub fn ui_error(&self, category: &'static str, function: &'static str, detail: &'static str, visible: SharedString) -> SharedString {
        self.journal.record(Self::error_observation(category, function, detail, &visible), None);
        visible
    }

    #[track_caller]
    pub fn opening_error(&mut self, player: Option<&Player>, generation: Option<u64>, function: &'static str,
                         detail: &'static str, visible: SharedString) -> SharedString {
        // Query the actual terminal origin. A generation alone cannot
        // distinguish separate errors, warnings or a replacement attempt.
        let native = player.and_then(Player::native_diagnostic)
            .filter(|n| Some(n.generation) == generation && n.severity == "error")
            .map(|n| (n.sequence, n.engine.id()));
        if let Some(player) = player {
            self.record_native(player, ContextInfo { generation, ..Default::default() });
        }
        let observation = Self::error_observation("routing", function, detail, &visible).opening(generation, native);
        self.journal.record(observation, None);
        visible
    }

    #[track_caller]
    fn error_observation(category: &'static str, function: &'static str, detail: &'static str, visible: &str) -> Observation {
        // Keep the normal in-app explanation. Journal only program-authored
        // descriptions and recognized codes, since error strings can contain URLs or file names.
        let description = visible;
        let cause = if description.contains("Access is denied") || description.contains("Permission denied") {
            Some("access denied")
        } else if description.contains("not found") || description.contains("is missing") {
            Some("a required input or component was reported missing")
        } else { None };
        Observation::new(Severity::Error, category, "operation_failed", function, detail, cause, None)
    }
}

pub(super) fn visual_action(command: Command) -> Option<&'static str> {
    Some(match command {
        Command::PlayPause => "play or pause",
        Command::Native(Action::Forward30 | Action::Back10, _) => "skip",
        Command::Page(_) | Command::TogglePlaying | Command::ShowPlaying => "page navigation",
        Command::ToggleMenu(_) | Command::Submenu(_) | Command::BackMenu => "open or close menu",
        Command::VolumeDelta(_) | Command::Native(Action::Mute, _) => "volume",
        Command::BugReports | Command::CloseProperties | Command::Media(_) => "dialog",
        Command::Rtx(..) => "RTX Video Super Resolution",
        _ => return None,
    })
}

impl MediaApp {
    pub(super) fn check_reports(&mut self, window: &Window, cx: &mut Context<Self>) {
        let now = Instant::now();
        if now < self.reports.next_health { return; }
        self.reports.next_health = now + Duration::from_millis(250);
        let mode = if window.is_fullscreen() { "fullscreen" } else if self.mini_player(false) { "mini" }
            else if window.is_maximized() { "maximized" } else { "floating" };
        let context = ContextInfo { engine: self.current.as_ref().map(|_| self.engine.id()),
            route: self.route_work.reason(), generation: self.current.as_ref().map(|_| self.state.generation), window_mode: Some(mode) };
        self.reports.journal.pulse(context);
        if let Some(player) = &self.player { self.reports.record_native(player, context); }
        let stats = self.reports.probe.read();
        if stats.failed != self.reports.last_failures {
            self.reports.last_failures = stats.failed;
            if let Some(site) = stats.last_site {
                self.reports.journal.record(Observation::new(Severity::Error, "renderer", "submission_failed",
                    "WindowsWindow::draw", "The Windows renderer rejected the UI frame.",
                    stats.last_code.map(|_| "HRESULT"), stats.last_code.map(|n| i64::from(n as u32))).at(site.file(), site.line()), None);
            }
        }
        if !window.is_window_active() || self.closing || self.reports.waiting.as_ref().is_some_and(|w| {
            w.built && stats.accepted != w.submissions
        }) {
            self.reports.clear_wait();
        } else if let Some(w) = &mut self.reports.waiting
            && !w.reported && w.start.elapsed() >= Duration::from_secs(10) {
                w.reported = true;
                let detail = if w.built { "The view rebuilt after input, but no subsequent renderer submission was observed." }
                    else { "An active control handled input, but its view did not rebuild." };
                self.reports.journal.record(Observation::new(Severity::Warning, "presentation", "input_without_paint",
                    w.action, detail, None, Some(w.start.elapsed().as_millis() as i64)).at(w.site.file(), w.site.line()), None);
        }
        if self.reports_open() {
            let status = self.reports.journal.status();
            let revision = (status.last_check_unix_ms, status.records);
            if revision != self.reports.dialog_revision {
                self.reports.dialog_revision = revision;
                cx.notify();
            }
        }
    }
}

pub(super) fn dialog(view: &MediaApp, height: f32, cx: &Context<MediaApp>) -> Stateful<Div> {
    let p = view.palette();
    let status = view.reports.journal.status();
    let heading = |text: &'static str| div().text_size(px(20.)).font_weight(FontWeight::SEMIBOLD).child(text);
    let status_text = if let Some(error) = &status.write_error { format!("Report storage is unavailable. {error}") }
        else if let Some(ms) = status.last_check_unix_ms {
            let seconds = ms / 1000;
            format!("Checks run every 10 seconds. Last checked {:02}:{:02}:{:02} UTC.", seconds/3600%24, seconds/60%60, seconds%60)
        } else { "Checks run every 10 seconds.".to_owned() };
    let status_text = format!("{status_text} Session {}", status.session);
    let cache = view.thumbnail_policy.telemetry();
    let cache_text = format!(
        "Thumbnail cache: {} items · {} KiB BGRA (~{} KiB atlas) · {} GPU textures · {} hits · {} evictions",
        cache.resident_entries,
        cache.resident_bgra_bytes / 1024,
        cache.estimated_atlas_bytes / 1024,
        cache.active_gpu_textures,
        cache.cache_hits,
        cache.evictions,
    );
    let items = incidents(&status.recent).into_iter().enumerate().map(|(index, group)| {
        let entry = group[0];
        let source = entry.source.as_deref().unwrap_or("Source unavailable");
        let position = entry.line.map_or_else(|| source.to_owned(), |n| format!("{source}:{n}"));
        let label = format!("{} · {} · {}", entry.utc, entry.severity.as_str(), entry.event.replace('_', " "));
        let mut explanation = entry.detail.clone();
        if let (Some(cause), Some(_)) = (&entry.cause, &entry.code_domain) {
            explanation.push_str(&format!(" ({cause})"));
        }
        let observed = evidence::format_evidence(entry.code_domain.as_deref().or(entry.cause.as_deref()), entry.evidence);
        if !observed.is_empty() { explanation.push_str(&format!(" ({observed})")); }
        let mut row = div().id(("bug-report-entry",index)).role(Role::Group).aria_label(label.clone())
            .flex().flex_col().gap(px(3.)).py(px(6.))
            .child(div().font_weight(FontWeight::SEMIBOLD).child(label))
            .child(div().child(explanation))
            .child(div().text_color(rgb(p.muted)).child(format!("{} · {} · {position}", entry.category, entry.function.as_deref().unwrap_or("Unknown function"))));
        if group.len() > 1 && let Some(id) = entry.incident_id.clone() {
            let expanded = view.reports.expanded_incident.as_ref() == Some(&id);
            let title = if expanded { "Hide related reports" } else { "Show related reports" };
            row = row.child(div().id(("report-details", index)).role(Role::Button).aria_label(title)
                .focusable().tab_stop(true).cursor_pointer().text_color(rgb(p.accent)).child(title)
                .on_click(cx.listener(move |app, _, _, cx| {
                    app.reports.expanded_incident = (!expanded).then(|| id.clone());
                    cx.notify();
                })));
            if expanded {
                for item in group.iter().skip(1) {
                    let code = evidence::format_evidence(item.code_domain.as_deref().or(item.cause.as_deref()), item.evidence);
                    row = row.child(div().pl(px(12.)).child(format!("{} · {} · {} · {}:{} · {} {code}",
                        item.utc, item.event.replace('_', " "), item.function.as_deref().unwrap_or("Unknown function"),
                        item.source.as_deref().unwrap_or("Source unavailable"), item.line.unwrap_or_default(), item.detail)));
                }
            }
        }
        row
    });
    let open = status.latest.is_some() || status.directory.is_some();
    dialogs::layer("bug-reports-modal").child(dialogs::surface("bug-reports", "Bug reports", 600., height, p)
        .tab_group().overflow_hidden()
        .child(
            div()
                .flex_none()
                .p(px(18.))
                .child(heading("Bug reports"))
                .child(div().text_color(rgb(p.muted)).child(status_text))
                .child(div().text_size(px(12.)).text_color(rgb(p.muted)).child(cache_text)),
        )
        .child(div().id("bug-reports-list").min_h(px(0.)).overflow_y_scroll().px(px(18.))
            .when(status.recent.is_empty(), |el| el.child("No issues recorded.")).children(items))
        .child(div().flex().flex_none().justify_end().gap(px(8.)).p(px(12.))
            .child(ui_button("reports-folder", "Open report folder", Command::OpenReportFolder, open, cx)
                .track_focus(&view.report_folder_focus).px(px(12.)).child("Open report folder"))
            .child(ui_button("reports-close", "Close", Command::CloseProperties, true, cx)
                .track_focus(&view.properties_focus).w(px(92.)).bg(rgb(p.accent)).text_color(rgb(p.accent_ink)).child("Close"))))
}

#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use super::*;
use gpui::{Context, Task};
use routing::{OutputEvidence, ProbeStatus, SourceEvidence};
use std::{
    collections::VecDeque,
    fs,
    os::windows::fs::MetadataExt as _,
    path::PathBuf,
    sync::{
        Arc,
        atomic::{AtomicBool, Ordering},
    },
    time::Instant,
};
use media_player_client::windows_input::{self, FileStamp, drive_type};

mod pending;
use pending::{BUDGET, Pending, observation_in_time};

const CACHE_SIZE: usize = 16;

pub(super) enum OpenQueue {
    Stream,
    Preview(media_player_client::CaptureSource),
    WithSubtitle(PathBuf),
    Keep,
    Replace(Vec<PathBuf>),
    Select(usize),
}

enum Change {
    Open(OpenQueue),
    Preference(Option<u64>),
}

struct Request {
    started: Instant,
    path: PathBuf,
    disc: bool,
    pin: Option<Engine>,
    change: Change,
}

impl Request {
    fn source(&self) -> SourceKind {
        SourceKind::of(&self.path, self.disc)
    }

    fn needs_probe(&self) -> bool {
        self.pin.is_none()
            && self.source() == SourceKind::Local
            && !matches!(self.change, Change::Preference(None))
    }
}

#[derive(Default)]
struct ProbeCache(VecDeque<(FileStamp, SourceEvidence)>);

fn reusable_header(evidence: &SourceEvidence) -> bool {
    evidence.status == ProbeStatus::Observed || evidence.qualified_video()
}

impl ProbeCache {
    fn read(&mut self, runtime: &Path, path: &Path, cancelled: &AtomicBool) -> (SourceEvidence, &'static str) {
        fn unavailable() -> SourceEvidence {
            SourceEvidence { status: ProbeStatus::Unavailable, ..Default::default() }
        }
        // Do not trigger cloud-file hydration or contact a mapped network drive
        // to service a speculative local read.
        const SKIP: u32 = 0x1000 | 0x40000 | 0x400000;
        if cancelled.load(Ordering::Acquire) || !local_drive(path)
            || !fs::metadata(path).is_ok_and(|m| m.is_file() && m.file_attributes() & SKIP == 0)
        {
            return (unavailable(), "not-readable-local");
        }
        let Ok(mut file) = fs::File::open(path) else {
            return (unavailable(), "unavailable-file");
        };
        let stamp = FileStamp::from_file(&file);
        if cancelled.load(Ordering::Acquire) {
            return (unavailable(), "cancelled");
        }
        if let Some(index) = self
            .0
            .iter()
            .position(|(s, _)| Some(s) == stamp.as_ref())
            && let Some(entry) = self.0.remove(index)
        {
            let answer = entry.1.clone();
            self.0.push_back(entry);
            return (answer, "file-cache");
        }
        let answer = routing::probe_open_local(runtime, path, &mut file);
        if let Some(stamp) = stamp {
            if cancelled.load(Ordering::Acquire)
                || Some(&stamp) != FileStamp::from_file(&file).as_ref()
                || Some(&stamp) != FileStamp::read(path).as_ref()
            {
                return (unavailable(), "source-changed");
            }
            if !reusable_header(&answer) {
                return (answer, "worker");
            }
            if self.0.len() == CACHE_SIZE {
                self.0.pop_front();
            }
            self.0.push_back((stamp, answer.clone()));
        }
        (answer, "worker")
    }
}

fn local_drive(path: &Path) -> bool {
    use std::path::{Component, Prefix};
    let Ok(path) = std::path::absolute(path) else { return false };
    let Some(Component::Prefix(prefix)) = path.components().next() else { return false };
    let (Prefix::Disk(drive) | Prefix::VerbatimDisk(drive)) = prefix.kind() else { return false };
    matches!(drive_type(drive), 2 | 3 | 5 | 6)
}

pub(super) fn optical_drives() -> Vec<u8> {
    (b'A'..=b'Z').filter(|&letter| drive_type(letter) == 5).collect()
}

// Never cancel a thread from the GPUI executor. Its next operation might be
// unrelated. This handle owns only one metadata read and no other work.
struct Reader {
    id: u64,
    started: Instant,
    thread: std::thread::JoinHandle<()>,
    cancelled: Arc<AtomicBool>,
}

impl Reader {
    fn cancel(&self) {
        self.cancelled.store(true, Ordering::Release);
        // Best effort. A device can delay cancellation. Keep the slot claimed
        // until completion and let the UI's independent deadline decide.
        if let Err(error) = windows_input::cancel_reader(&self.thread) {
            eprintln!("Could not cancel metadata read {} ({error})", self.id);
        }
    }
}

struct Accepted {
    route: Route,
    evidence: SourceEvidence,
    cache_revision: u64,
}

impl Accepted {
    // The current graph can still describe what it opened after a refresh.
    // Reopening its path requires fresh evidence once file identities expire.
    fn for_routing(&self, revision: u64) -> Option<&SourceEvidence> {
        (self.cache_revision == revision && reusable_header(&self.evidence)).then_some(&self.evidence)
    }
}

#[derive(Default)]
pub(super) struct RouteWork {
    pending: Pending<Request>,
    timer: Option<Task<()>>,
    cache: ProbeCache,
    cache_revision: u64,
    reader: Option<Reader>,
    preparing_mpc: bool,
    prepared_mpc: Option<PathBuf>,
    current: Option<Accepted>,
}

impl RouteWork {
    fn reusable_evidence(&self) -> Option<&SourceEvidence> {
        self.current.as_ref()?.for_routing(self.cache_revision)
    }

    pub(super) fn invalidate_files(&mut self) {
        self.cache_revision = self.cache_revision.wrapping_add(1);
        self.cache.0.clear();
        if let Some(reader) = &self.reader {
            reader.cancel();
        }
    }

    pub(super) fn reason(&self) -> Option<&'static str> {
        self.current.as_ref().map(|accepted| accepted.route.reason)
    }

    pub(super) fn waiting(&self) -> bool {
        self.pending.get().is_some()
    }

    pub(super) fn cancel(&mut self) {
        if let Some(reader) = &self.reader {
            reader.cancel();
        }
        self.pending.take();
        self.timer = None;
    }

    pub(super) fn queue_changed(&mut self) {
        if self.pending.get().is_some_and(|(_, r)| {
            matches!(
                r.change,
                Change::Open(OpenQueue::Select(_) | OpenQueue::Replace(_) | OpenQueue::WithSubtitle(_))
            )
        }) {
            self.cancel();
        }
    }

    pub(super) fn explanation(&self, engine: Engine) -> Option<String> {
        let active = self.current.as_ref()?;
        let why = active.route.explanation(engine);
        Some(format!("{} · {why}", engine.label()))
    }

    pub(crate) fn is_hdr_video(&self) -> bool {
        self.current
            .as_ref()
            .is_some_and(|active| active.evidence.hdr_format().is_hdr())
    }

    pub(super) fn video_standard_summary(&self) -> Option<String> {
        let evidence = &self.current.as_ref()?.evidence;
        let summary = evidence.standards_summary();
        if !summary.is_empty() && summary != "Unverified" {
            let mut parts = vec![summary];
            if evidence.dolby_vision && !evidence.hdr_profile.is_empty() {
                parts.push(format!("profile {}", evidence.hdr_profile));
            }
            if !evidence.codec.is_empty() {
                if evidence.depth > 0 {
                    parts.push(format!("{} {}-bit", evidence.codec, evidence.depth));
                } else {
                    parts.push(evidence.codec.clone());
                }
            } else if evidence.depth > 0 {
                parts.push(format!("{}-bit", evidence.depth));
            }
            if !evidence.primaries.is_empty() {
                parts.push(evidence.primaries.clone());
            }
            return Some(parts.join(" · "));
        }
        None
    }
}

impl MediaApp {
    fn window_output(&self) -> OutputEvidence {
        OutputEvidence::from_windows(gpui_windows::WindowsPlatform::window_output_color(
            self.hwnd,
        ))
    }

    pub(super) fn automatic_for_current(&self) -> Option<Route> {
        let source = self.current_source();
        if let Some(evidence) = self.route_work.reusable_evidence() {
            routing::select_for_output(
                source,
                None,
                &self.options.engines,
                evidence,
                self.window_output(),
            )
        } else {
            routing::select(source, None, &self.options.engines)
        }
    }

    pub(super) fn describe_presentation(&self) -> Option<(String, String)> {
        let active = self.route_work.current.as_ref()?;
        let output = self.window_output();
        Some((
            output.description(),
            active.evidence.presentation(self.engine, output),
        ))
    }

    pub(super) fn describe_active_audio(&self) -> Option<String> {
        let formats = self
            .player
            .as_ref()
            .and_then(|p| p.active_formats(self.state.generation));
        let probed_codec = self
            .route_work
            .current
            .as_ref()
            .map(|a| a.evidence.audio_codec.as_str())
            .filter(|s| !s.is_empty());
        let mut parts = Vec::new();
        if let Some(codec) = formats
            .as_ref()
            .and_then(|f| f.codec.as_deref())
            .filter(|s| !s.is_empty())
            .or(probed_codec)
        {
            parts.push(codec.to_string());
        }
        if let Some(ref f) = formats {
            match (f.decoded_channels, f.output_channels) {
                (Some(dec), Some(out)) if dec != out => {
                    parts.push(format!("{dec} ch → {out} ch"));
                }
                (Some(ch), _) | (_, Some(ch)) => {
                    parts.push(format!("{ch} ch"));
                }
                _ => {}
            }
            if let Some(rate) = f.sample_rate {
                if rate % 1000 == 0 {
                    parts.push(format!("{} kHz", rate / 1000));
                } else {
                    parts.push(format!("{:.1} kHz", rate as f64 / 1000.0));
                }
            }
            if f.stereo_fold == Some(true) {
                parts.push("Stereo fold".into());
            }
            if let Some(decoder) = f.decoder.as_deref().filter(|s| !s.is_empty()) {
                parts.push(decoder.to_string());
            }
        }
        (!parts.is_empty()).then(|| parts.join(" · "))
    }

    pub(super) fn trace_fallback_presentation(&self, engine: Engine) {
        if self.options.trace.is_some()
            && let Some(active) = &self.route_work.current
        {
            let output = self.window_output();
            self.options.record(&format!(
                "route fallback_presentation engine={} {} {} presentation={}",
                engine.id(),
                active.evidence.trace(),
                output.trace(),
                active.evidence.presentation(engine, output)
            ));
        }
    }

    pub(super) fn request_open(
        &mut self,
        path: PathBuf,
        disc: bool,
        queue: OpenQueue,
        cx: &mut Context<Self>,
    ) {
        self.cancel_import();
        let pin = self
            .route_work
            .pending
            .get()
            .map_or(self.pinned_engine, |(_, r)| r.pin);
        self.begin_route(path, disc, pin, Change::Open(queue), cx);
    }

    pub(super) fn request_preference(&mut self, pin: Option<Engine>, cx: &mut Context<Self>) {
        if let Some(pending) = self.route_work.pending.take()
            && let Change::Open(queue) = pending.change
        {
            self.begin_route(pending.path, pending.disc, pin, Change::Open(queue), cx);
        } else {
            let path = self.current.clone().unwrap_or_default();
            let generation = self.current.as_ref().map(|_| self.state.generation);
            self.begin_route(path, self.disc, pin, Change::Preference(generation), cx);
        }
    }

    fn begin_route(
        &mut self,
        path: PathBuf,
        disc: bool,
        pin: Option<Engine>,
        change: Change,
        cx: &mut Context<Self>,
    ) {
        self.route_work.cancel();
        if self.closing {
            return;
        }
        let started = Instant::now();
        if matches!(change, Change::Open(_)) {
            self.open_request = self.open_request.wrapping_add(1);
            self.picker_open = false;
        }
        let kind = SourceKind::of(&path, disc);
        if kind == SourceKind::Capture && matches!(change, Change::Open(_))
            && !matches!(change, Change::Open(OpenQueue::Preview(_)))
        {
            self.error = Some(self.reports.issue("routing", "MediaApp::begin_route",
                "Start a live preview from the Capture device tab in Open media."));
            cx.notify();
            return;
        }
        let pin = match &change {
            // Only the explicit Network panel may opt into this handoff.
            // File opens, CLI requests and engine changes keep the usual gates.
            Change::Open(OpenQueue::Stream) if kind == SourceKind::Address => None,
            Change::Open(OpenQueue::Stream) => {
                self.show_ineligible(&path, disc, cx);
                return;
            }
            Change::Open(_) => kind.open_pin(pin),
            Change::Preference(_) => pin,
        };
        if routing::select(kind, pin, &self.options.engines).is_none() {
            self.show_ineligible(&path, disc, cx);
            return;
        }
        let request = Request {
            started,
            path,
            disc,
            pin,
            change,
        };
        let needs_probe = request.needs_probe();
        let active_evidence =
            if needs_probe && matches!(request.change, Change::Preference(Some(_))) {
                self.route_work.reusable_evidence().cloned()
            } else {
                None
            };
        let needs_mpc = pin == Some(Engine::Mpc)
            && !self.mpc_runtime_ready
            && !matches!(request.change, Change::Preference(None));
        let id = self.route_work.pending.replace(request);
        if needs_mpc {
            self.prepare_route_mpc(cx);
        } else if let Some(evidence) = active_evidence {
            self.finish_route(id, evidence, "active-source", cx);
        } else if !needs_probe {
            self.finish_route(id, SourceEvidence::default(), "source-kind", cx);
        } else {
            // Independent of the file reader. A blocked Windows read cannot
            // postpone this decision or start an obsolete route when it returns.
            let wait = cx
                .background_executor()
                .timer(BUDGET.saturating_sub(started.elapsed()));
            self.route_work.timer = Some(cx.spawn(async move |entity, cx| {
                wait.await;
                let _ = entity.update(cx, |view, cx| {
                    view.finish_route(
                        id,
                        SourceEvidence::timed_out(started.elapsed().as_micros() as u64),
                        "deadline",
                        cx,
                    );
                });
            }));
            self.start_pending_probe(cx);
        }
    }

    fn start_pending_probe(&mut self, cx: &mut Context<Self>) {
        let Some((id, request)) = self
            .route_work
            .pending
            .get()
            .filter(|(_, r)| r.needs_probe())
        else {
            return;
        };
        if !observation_in_time(request.started.elapsed()) {
            return;
        }
        let path = request.path.clone();
        let queued = request.started.elapsed();
        if !self.route_work.pending.claim_worker(id) {
            if let Some(reader) = &self.route_work.reader
                && self.options.trace.is_some()
            {
                self.options.record(&format!(
                    "probe queued id={id} reader={} age_us={}",
                    reader.id, reader.started.elapsed().as_micros()
                ));
            }
            return;
        }
        let runtime = self.options.runtime.clone();
        let revision = self.route_work.cache_revision;
        let started = Instant::now();
        let mut cache = std::mem::take(&mut self.route_work.cache);
        let cancelled = Arc::new(AtomicBool::new(false));
        let stopping = cancelled.clone();
        let (send, work) = futures_channel::oneshot::channel();
        let Ok(thread) = std::thread::Builder::new().name("Media metadata".into()).spawn(move || {
            let (evidence, via) = cache.read(&runtime, &path, &stopping);
            let _ = send.send((cache, evidence, via));
        }) else {
            self.route_work.pending.release_worker(id);
            self.finish_route(id, SourceEvidence::default(), "reader-unavailable", cx);
            return;
        };
        self.route_work.reader = Some(Reader { id, started, thread, cancelled });
        cx.spawn(async move |entity, cx| {
            let (cache, evidence, via) = work.await.unwrap_or_else(|_| {
                (ProbeCache::default(), SourceEvidence::default(), "reader-failed")
            });
            let _ = entity.update(cx, |view, cx| {
                view.route_work.reader.take();
                if view.options.trace.is_some() {
                    view.options.record(&format!(
                        "probe finished id={id} queued_us={} work_us={}",
                        queued.as_micros(),
                        started.elapsed().as_micros()
                    ));
                }
                view.route_work.pending.release_worker(id);
                if view.route_work.cache_revision == revision {
                    view.route_work.cache = cache;
                    view.finish_route(id, evidence, via, cx);
                }
                view.start_pending_probe(cx);
            });
        })
        .detach();
    }

    fn prepare_route_mpc(&mut self, cx: &mut Context<Self>) {
        if let Some(directory) = self.route_work.prepared_mpc.as_ref() {
            if self
                .player
                .as_ref()
                .is_some_and(|player| player.set_mpc_runtime(directory))
            {
                self.mpc_runtime_ready = true;
                if let Some((id, _)) = self.route_work.pending.get() {
                    self.finish_route(id, SourceEvidence::default(), "source-kind", cx);
                }
            } else {
                self.route_work.cancel();
                self.error = Some(self.reports.issue(
                    "routing",
                    "MediaApp::prepare_route_mpc",
                    "The playback controller rejected the private MPC-HC directory.",
                ));
                cx.notify();
            }
            return;
        }
        if self.route_work.preparing_mpc {
            return;
        }
        self.route_work.preparing_mpc = true;
        let options = self.options.clone();
        let work = cx
            .background_executor()
            .spawn(async move { transport_flyout::controlled_mpc_runtime(&options) });
        cx.spawn(async move |entity, cx| {
            let result = work.await;
            let _ = entity.update(cx, |view, cx| {
                view.route_work.preparing_mpc = false;
                let needed = view
                    .route_work
                    .pending
                    .get()
                    .is_some_and(|(_, r)| r.pin == Some(Engine::Mpc));
                match result {
                    Ok(path) => {
                        view.route_work.prepared_mpc = Some(path);
                        if needed {
                            view.prepare_route_mpc(cx);
                        }
                    }
                    Err(error) if needed => {
                        view.route_work.cancel();
                        view.error = Some(view.reports.ui_error(
                            "routing",
                            "MediaApp::prepare_route_mpc",
                            "The private MPC-HC runtime could not be prepared.",
                            format!("Could not prepare the private MPC-HC profile. {error}").into(),
                        ));
                        cx.notify();
                    }
                    Err(_) => {}
                }
            });
        })
        .detach();
    }

    fn finish_route(
        &mut self,
        id: u64,
        mut evidence: SourceEvidence,
        mut via: &'static str,
        cx: &mut Context<Self>,
    ) {
        if self.closing {
            return;
        }
        let Some(request) = self.route_work.pending.finish(id) else {
            return;
        };
        self.route_work.timer = None;
        let elapsed = request.started.elapsed();
        if request.needs_probe() && !observation_in_time(elapsed) && via != "active-source" {
            evidence = SourceEvidence::timed_out(elapsed.as_micros() as u64);
            via = "deadline";
        }
        if via == "deadline" && let Some(reader) = &self.route_work.reader {
            reader.cancel();
        }
        // Retire obsolete work before either a success or a blocked decision
        // can update the current UI, including error reports and route traces.
        match &request.change {
            Change::Preference(generation)
                if *generation != self.current.as_ref().map(|_| self.state.generation) => return,
            Change::Open(OpenQueue::Select(slot))
                if self.queue.get(*slot) != Some(&request.path) => return,
            _ => {}
        }
        if via == "deadline" && self.options.trace.is_some() {
            let waiting = self.route_work.reader.as_ref().is_some_and(|reader| reader.id != id);
            self.options.record(&format!(
                "probe deadline id={id} waiting_for_reader={waiting}"
            ));
        }
        let source = request.source();
        if matches!(request.change, Change::Preference(Some(_)))
            && request.pin.is_some()
            && let Some(active) = self.route_work.reusable_evidence()
        {
            evidence = active.clone();
            via = "active-source";
        }
        let output = self.window_output();
        let assessment = routing::assess(
            source,
            request.pin,
            &self.options.engines,
            &evidence,
            output,
        );
        let decision_us = request.started.elapsed().as_micros();
        if self.options.trace.is_some() {
            self.options.record(&format!("route evaluation id={id} {}", assessment.trace()));
        }
        let Some(route) = assessment.route else {
            if request.pin.is_none()
                && let Some(reason) = assessment.block_reason()
            {
                if self.options.trace.is_some() {
                    self.options.record(&format!("route decision id={id} source={source:?} via={via} decision_us={decision_us} engine=none reason={} {} {}", assessment.block_code().unwrap_or("unavailable"), evidence.trace(), output.trace()));
                }
                self.error = Some(self.reports.ui_error(
                    "routing",
                    "MediaApp::finish_route",
                    "No automatic playback route was available for this source.",
                    reason.into(),
                ));
                self.dismiss_menu();
                cx.notify();
            } else {
                self.show_ineligible(&request.path, request.disc, cx);
            }
            return;
        };
        if self.options.trace.is_some() {
            let candidates = route.order().map(|e| e.id()).collect::<Vec<_>>().join(",");
            self.options.record(&format!("route decision id={id} source={source:?} via={via} decision_us={decision_us} engine={} reason={} {} {} candidates={candidates} audio_endpoint=unverified presentation={}",
                route.engine.id(), route.reason, evidence.trace(), output.trace(), evidence.presentation(route.engine, output)));
        }
        let preference = matches!(request.change, Change::Preference(_));
        let stream = matches!(request.change, Change::Open(OpenQueue::Stream));
        match request.change {
            Change::Open(queue) => {
                if !self.accept_source(request.path, request.disc, route, queue, cx) {
                    return;
                }
            }
            Change::Preference(generation) => {
                if generation.is_some()
                    && self.engine != route.engine
                    && !self
                        .player
                        .as_ref()
                        .is_some_and(|p| p.change_engine(route.engine))
                {
                    self.error = Some(self.reports.issue(
                        "routing",
                        "MediaApp::finish_route",
                        "The playback engine could not switch this source.",
                    ));
                    cx.notify();
                    return;
                }
                if self.engine != route.engine {
                    self.opening_route = None;
                } else if let Some((_, opening)) = &mut self.opening_route {
                    *opening = route;
                }
                self.engine = route.engine;
                self.scrub = None;
                self.error = None;
                self.rendered_subtitle = "".into();
                self.bitmap_subtitle.set(None, cx);
                self.subtitle_delay = None;
                self.audio_delay = None;
                self.loop_markers = LoopMarkers::default();
                self.navigation = None;
                self.next_navigation = Instant::now();
                if self.options.trace.is_some() {
                    self.options.record(&format!(
                        "route selection {} reason {}",
                        route.engine.id(),
                        route.reason
                    ));
                }
            }
        }
        // A disc or live preview may require a one-source override. A later
        // file must still use the user's saved engine preference.
        if preference || (!stream && source.open_pin(self.pinned_engine) == self.pinned_engine) {
            self.pinned_engine = request.pin;
        }
        self.route_work.current = Some(Accepted {
            route,
            evidence,
            cache_revision: self.route_work.cache_revision,
        });
        cx.notify();
    }
}

#[cfg(test)]
mod reuse_tests {
    use super::*;

    #[test]
    fn switching_to_auto_reuses_only_qualified_headers_before_refresh() {
        let mut accepted = Accepted {
            route: routing::select(SourceKind::Local, None, &Engine::ALL).unwrap(),
            cache_revision: 7,
            evidence: SourceEvidence {
                status: ProbeStatus::Limited,
                bytes: 65_536,
                reads: 1,
                selected_video: Some(0),
                videos: 1,
                codec: "HEVC".into(),
                width: 1920,
                height: 1080,
                depth: 10,
                hlg: true,
                primaries: "BT.2020".into(),
                ..Default::default()
            },
        };
        assert!(accepted.for_routing(7).unwrap().hlg);
        assert!(accepted.for_routing(8).is_none());
        accepted.evidence.height = 0;
        assert!(accepted.for_routing(7).is_none());
        accepted.evidence.status = ProbeStatus::Observed;
        assert!(accepted.for_routing(7).is_some());
        assert!(accepted.for_routing(8).is_none());
        accepted.evidence = SourceEvidence::timed_out(100_000);
        assert!(accepted.for_routing(7).is_none());
    }
}

#[cfg(test)]
mod identity_tests {
    use super::*;

    #[test]
    fn hard_link_hits_byte_identity_but_replacement_misses() {
        let root = PathBuf::from(std::env::var_os("MEDIA_PLAYER_TEST_ROOT").unwrap());
        let original = root.join("route-original.mkv");
        let alias = root.join("route-alias.mkv");
        fs::write(&original, b"source-a").unwrap();
        fs::hard_link(&original, &alias).unwrap();
        let first = FileStamp::read(&original).unwrap();
        let mut cache = ProbeCache::default();
        cache.0.push_back((first, SourceEvidence {
            status: ProbeStatus::Observed, codec: "sample".into(), ..Default::default()
        }));
        let cancelled = AtomicBool::new(false);
        let (evidence, via) = cache.read(&root, &alias, &cancelled);
        assert_eq!((via, evidence.codec.as_str()), ("file-cache", "sample"));
        assert_eq!(cache.0.len(), 1);
        let other = root.join("route-other.mkv");
        fs::write(&other, b"source-b").unwrap();
        fs::rename(&other, &alias).unwrap();
        assert!(cache.0[0].0 != FileStamp::read(&alias).unwrap());
        cancelled.store(true, Ordering::Release);
        assert_eq!(cache.read(&root, &alias, &cancelled).0.status, ProbeStatus::Unavailable);
    }
}

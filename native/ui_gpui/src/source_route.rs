use super::*;
use gpui::Task;
use routing::{OutputEvidence, ProbeStatus, SourceEvidence};
use std::{collections::VecDeque, os::windows::fs::MetadataExt as _};

mod pending;
use pending::{BUDGET, Pending, observation_in_time};

const CACHE_SIZE: usize = 16;

pub(super) enum OpenQueue {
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

#[derive(Eq, PartialEq)]
struct FileStamp {
    created: u64,
    modified: u64,
    length: u64,
}

impl FileStamp {
    fn read(path: &Path) -> Option<Self> {
        let m = fs::metadata(path).ok()?;
        m.is_file().then(|| Self {
            created: m.creation_time(),
            modified: m.last_write_time(),
            length: m.file_size(),
        })
    }
}

#[derive(Default)]
struct ProbeCache(VecDeque<(PathBuf, FileStamp, SourceEvidence)>);

impl ProbeCache {
    fn read(&mut self, runtime: &Path, path: &Path) -> (SourceEvidence, &'static str) {
        let stamp = FileStamp::read(path);
        if let Some(index) = self
            .0
            .iter()
            .position(|(p, s, _)| p == path && Some(s) == stamp.as_ref())
            && let Some(entry) = self.0.remove(index)
        {
            let answer = entry.2.clone();
            self.0.push_back(entry);
            return (answer, "file-cache");
        }
        let answer = routing::probe_local(runtime, path);
        if answer.status == ProbeStatus::Observed
            && let Some(stamp) = stamp
            && Some(&stamp) == FileStamp::read(path).as_ref()
        {
            self.0.retain(|(p, _, _)| p != path);
            if self.0.len() == CACHE_SIZE {
                self.0.pop_front();
            }
            self.0.push_back((path.to_owned(), stamp, answer.clone()));
        }
        (answer, "worker")
    }
}

struct Accepted {
    route: Route,
    evidence: SourceEvidence,
}

#[derive(Default)]
pub(super) struct RouteWork {
    pending: Pending<Request>,
    timer: Option<Task<()>>,
    cache: ProbeCache,
    preparing_mpc: bool,
    prepared_mpc: Option<PathBuf>,
    current: Option<Accepted>,
}

impl RouteWork {
    pub(super) fn reason(&self) -> Option<&'static str> {
        self.current.as_ref().map(|accepted| accepted.route.reason)
    }

    pub(super) fn waiting(&self) -> bool {
        self.pending.get().is_some()
    }

    pub(super) fn cancel(&mut self) {
        self.pending.take();
        self.timer = None;
    }

    pub(super) fn queue_changed(&mut self) {
        if self.pending.get().is_some_and(|(_, r)| {
            matches!(
                r.change,
                Change::Open(OpenQueue::Select(_) | OpenQueue::Replace(_))
            )
        }) {
            self.cancel();
        }
    }

    pub(super) fn explanation(&self, engine: Engine) -> Option<String> {
        let active = self.current.as_ref()?;
        let why = if engine != active.route.engine {
            "the first playback host could not start"
        } else {
            match active.route.reason {
                "explicit" => "selected in Settings",
                "source-hdr10" => "the source declares an HDR10 base",
                "source-hdr-on-sdr" => "HDR source on a Windows SDR output",
                "source-pq" => "the source declares PQ transfer",
                "source-hlg" => "the source declares HLG transfer",
                "source-dolby-vision" => "the source declares Dolby Vision",
                "source-dolby-vision-no-declared-fallback" => {
                    "Dolby Vision without a declared compatible base"
                }
                "media-address" => "network address",
                "network-share" => "network share",
                "authored-dvd" => "local DVD folder",
                "authored-dvd-share" => "shared DVD folder",
                "available-package-engine" => "available in this package",
                _ => "default for this source",
            }
        };
        Some(format!("{} · {why}", engine.label()))
    }
}

impl MediaApp {
    fn window_output(&self) -> OutputEvidence {
        OutputEvidence::from_windows(gpui_windows::WindowsPlatform::window_output_color(self.hwnd))
    }

    pub(super) fn automatic_for_current(&self) -> Option<Route> {
        let source = self.current_source();
        if let Some(active) = &self.route_work.current {
            routing::select_for_output(
                source,
                None,
                &self.options.engines,
                &active.evidence,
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
                self.route_work
                    .current
                    .as_ref()
                    .filter(|a| a.evidence.status == ProbeStatus::Observed)
                    .map(|a| a.evidence.clone())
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
        if !self.route_work.pending.claim_worker(id) {
            return;
        }
        let runtime = self.options.runtime.clone();
        let mut cache = std::mem::take(&mut self.route_work.cache);
        let work = cx.background_executor().spawn(async move {
            let (evidence, via) = cache.read(&runtime, &path);
            (cache, evidence, via)
        });
        cx.spawn(async move |entity, cx| {
            let (cache, evidence, via) = work.await;
            let _ = entity.update(cx, |view, cx| {
                view.route_work.cache = cache;
                view.route_work.pending.release_worker(id);
                view.finish_route(id, evidence, via, cx);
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
                self.error =
                    Some(self.reports.issue("routing", "MediaApp::prepare_route_mpc", "The playback controller rejected the private MPC-HC directory."));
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
                        view.error = Some(view.reports.ui_error("routing", "MediaApp::prepare_route_mpc", "The private MPC-HC runtime could not be prepared.", format!("Could not prepare the private MPC-HC profile. {error}").into()));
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
        let source = request.source();
        if matches!(request.change, Change::Preference(Some(_)))
            && request.pin.is_some()
            && let Some(active) = &self.route_work.current
        {
            evidence = active.evidence.clone();
            via = "active-source";
        }
        let output = self.window_output();
        let Some(route) = routing::select_for_output(
            source,
            request.pin,
            &self.options.engines,
            &evidence,
            output,
        ) else {
            if request.pin.is_none()
                && let Some(reason) = evidence.automatic_block_reason()
            {
                if self.options.trace.is_some() {
                    self.options.record(&format!("route decision id={id} source={source:?} via={via} decision_us={} engine=none reason=protected-source {} {}", elapsed.as_micros(), evidence.trace(), output.trace()));
                }
                self.error = Some(self.reports.ui_error("routing", "MediaApp::finish_route", "No authorized playback route was available for the source.", reason.into()));
                self.dismiss_menu();
                cx.notify();
            } else {
                self.show_ineligible(&request.path, request.disc, cx);
            }
            return;
        };
        if self.options.trace.is_some() {
            self.options.record(&format!("route decision id={id} source={source:?} via={via} decision_us={} engine={} reason={} {} {} presentation={}",
                elapsed.as_micros(), route.engine.id(), route.reason, evidence.trace(), output.trace(), evidence.presentation(route.engine, output)));
        }
        match request.change {
            Change::Open(queue) => {
                if let OpenQueue::Select(slot) = &queue
                    && self.queue.get(*slot) != Some(&request.path)
                {
                    return;
                }
                if !self.accept_source(request.path, request.disc, route, cx) {
                    return;
                }
                match queue {
                    OpenQueue::Replace(paths) => {
                        self.queue.replace(paths);
                        self.record_slot("queue-start");
                        let save = Instant::now();
                        self.save_queue_profile();
                        if self.options.trace.is_some() {
                            self.options.record(&format!(
                                "route queue_profile_us={}",
                                save.elapsed().as_micros()
                            ));
                        }
                    }
                    OpenQueue::Select(slot) => {
                        self.queue.select(slot);
                        self.record_slot("queue-start");
                    }
                    OpenQueue::Keep => {}
                }
            }
            Change::Preference(generation) => {
                if generation != self.current.as_ref().map(|_| self.state.generation) {
                    return;
                }
                if generation.is_some()
                    && self.engine != route.engine
                    && !self
                        .player
                        .as_ref()
                        .is_some_and(|p| p.change_engine(route.engine))
                {
                    self.error = Some(self.reports.issue("routing", "MediaApp::finish_route", "The playback engine could not switch this source."));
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
                self.bitmap_subtitle = None;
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
        self.pinned_engine = request.pin;
        self.route_work.current = Some(Accepted { route, evidence });
        cx.notify();
    }
}

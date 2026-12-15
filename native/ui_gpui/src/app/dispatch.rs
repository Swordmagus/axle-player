//! Generation-checked command dispatch, playback routing/open handlers, scrubbing,
//! volume control, file pickers, and menu navigation state transitions.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::{
    fs,
    path::{Path, PathBuf},
    time::{Duration, Instant},
};

use gpui::{Context, PathPromptOptions, ScrollHandle, Window, px};
use media_player_client::queue::{PlayQueue, Repeat, Step};
use media_player_client::routing::{self, Route, SourceKind};
use gpui_windows::set_video_scene;

use crate::{
    Command, Entry, EntryKind, MediaApp, Menu, OpenPane, Page, Picker, VolumeRequest, bug_report,
    commands::{self, CommandContext, CommandRegistry},
    controls, diagnostics, import, media_extension, media_title, open_media,
    playback::{
        Action, Capability, DelayTarget, Engine, LoopAction, LoopMarkers, NavigationKind,
        PlaybackState, Player,
    },
    profile, search,
    source_route::OpenQueue,
    timeline_scrub,
};

impl MediaApp {
    pub(crate) fn open(&mut self, paths: Vec<PathBuf>, cx: &mut Context<Self>) {
        if let Err(message) = PlayQueue::check_size(paths.len()) {
            self.route_work.cancel();
            self.error = Some(self.reports.ui_error(
                "library",
                "MediaApp::open",
                "The requested play queue was rejected.",
                message.into(),
            ));
            self.wake.notify();
            cx.notify();
            return;
        }
        if let Some(path) = paths.first().cloned() {
            self.request_open(path, false, OpenQueue::Replace(paths), cx);
        }
    }

    pub(crate) fn open_path(&mut self, path: PathBuf, cx: &mut Context<Self>) {
        if let Some(slot) = self.queue.iter().position(|item| item == &path) {
            self.open_slot(slot, cx);
        } else {
            self.open(vec![path], cx);
        }
    }

    pub(crate) fn open_slot(&mut self, slot: usize, cx: &mut Context<Self>) {
        if let Some(path) = self.queue.get(slot).cloned() {
            self.request_open(path, false, OpenQueue::Select(slot), cx);
        }
    }

    pub(crate) fn record_slot(&self, event: &str) {
        if self.options.trace.is_some()
            && let Some(slot) = self.queue.selected()
        {
            self.options.record(&format!("{event} {slot}"));
        }
    }

    pub(crate) fn route_for(&self, source: SourceKind) -> Option<Route> {
        routing::select(
            source,
            source.open_pin(self.pinned_engine),
            &self.options.engines,
        )
    }

    pub(crate) fn current_source(&self) -> SourceKind {
        self.current
            .as_deref()
            .map_or(SourceKind::Local, |p| SourceKind::of(p, self.disc))
    }

    pub(crate) fn start_route(
        &mut self,
        path: &Path,
        disc: bool,
        route: Route,
        preview: Option<media_player_client::CaptureSource>,
    ) -> bool {
        let Some(player) = &self.player else {
            return false;
        };
        let before = player.poll().map(|state| state.generation);
        let source = SourceKind::of(path, disc);
        if self.options.trace.is_some() {
            self.options.record(&format!(
                "route attempt {source:?} {} reason {}",
                route.engine.id(),
                route.reason
            ));
        }
        let accepted = if let Some(kind) = preview {
            source == SourceKind::Capture
                && route.engine == Engine::Vlc
                && player.preview_capture(kind)
        } else if disc {
            player.open_disc(path, route.engine)
        } else {
            player.open(path, route.engine)
        };
        let state = player.poll().unwrap_or_default();
        let can_retry = state.failed()
            && before.is_some_and(|old| old != state.generation)
            && route.alternative.is_some()
            && player.host_startup_failed(state.generation);
        if !accepted && !can_retry {
            self.options.record("route rejected");
            self.error = Some(self.reports.opening_error(
                Some(player),
                before
                    .filter(|old| *old != state.generation)
                    .map(|_| state.generation),
                "MediaApp::start_route",
                "The selected playback engine rejected the source.",
                state
                    .error()
                    .unwrap_or_else(|| {
                        if disc {
                            open_media::rejection(source).into()
                        } else {
                            "Could not open the selected media".into()
                        }
                    })
                    .into(),
            ));
            self.wake.notify();
            return false;
        }
        self.opening_route = None;
        self.engine = route.engine;
        if Self::empty_opening_end(&state, source) {
            self.state = state;
            self.report_empty_opening();
            self.wake.notify();
            return true;
        }
        if state.ready() || state.ended() {
            self.options.record(if state.ready() {
                "route ready"
            } else {
                "route ended"
            });
            if state.extent != 0 && self.options.trace.is_some() {
                self.options
                    .record(&format!("video-ready {} {}", route.engine.id(), state.extent));
            }
        } else {
            self.opening_route = Some((state.generation, route));
        }
        self.end_of_item.opened(state.generation);
        self.state = state;
        self.error = None;
        self.wake.notify();
        true
    }

    pub(crate) fn empty_opening_end(state: &PlaybackState, source: SourceKind) -> bool {
        state.ended()
            && state.extent == 0
            && state.surface == 0
            && !(state.position.is_finite() && state.position > 0.0)
            && (source == SourceKind::Address
                || !(state.duration.is_finite() && state.duration > 0.0))
    }

    pub(crate) fn report_empty_opening(&mut self) {
        self.pending_open = None;
        self.opening_route = None;
        self.end_of_item.stop();
        self.options.record("route failed terminal ended-before-ready");
        self.error = Some(self.reports.opening_error(
            self.player.as_ref(),
            Some(self.state.generation),
            "MediaApp::report_empty_opening",
            "The opening generation ended before the first media sample.",
            "Playback ended before audio or video could start. Check the file or try another source.".into(),
        ));
    }

    pub(crate) fn observe_opening_route(
        &mut self,
        state: &PlaybackState,
        cx: &mut Context<Self>,
    ) -> bool {
        let Some((generation, route)) = self.opening_route else {
            return false;
        };
        if generation != state.generation || self.closing {
            self.opening_route = None;
            self.pending_open = None;
        } else if state.ended() && Self::empty_opening_end(state, self.current_source()) {
            if self.route_work.waiting() {
                return false;
            }
            self.report_empty_opening();
            cx.notify();
        } else if state.ready() || state.ended() {
            if state.ready() {
                self.confirm_open(generation);
            } else {
                self.pending_open = None;
            }
            self.options.record(if state.ready() {
                "route ready"
            } else {
                "route ended"
            });
            self.opening_route = None;
        } else if state.failed() {
            if self.route_work.waiting() {
                return false;
            }
            let next = route.next_fallback().filter(|_| {
                self.player
                    .as_ref()
                    .is_some_and(|p| p.host_startup_failed(state.generation))
            });
            if let Some(fallback) = next {
                if !state.retired() {
                    return false;
                }
                self.opening_route = None;
                if let Some(path) = self.current.clone() {
                    if self.options.trace.is_some() {
                        self.options.record(&format!(
                            "route retired {} generation {generation}: host startup",
                            route.engine.id()
                        ));
                    }
                    self.trace_fallback_presentation(fallback.engine);
                    if self.start_route(&path, self.disc, fallback, None) {
                        if let Some(open) = &mut self.pending_open {
                            open.generation = self.state.generation;
                        }
                        if self.state.ready() {
                            self.confirm_open(self.state.generation);
                        }
                    } else {
                        self.pending_open = None;
                    }
                    cx.notify();
                    return true;
                }
            } else {
                self.pending_open = None;
                self.options.record("route failed terminal");
                self.opening_route = None;
                self.error = Some(self.reports.opening_error(
                    self.player.as_ref(),
                    Some(state.generation),
                    "MediaApp::observe_opening_route",
                    "The opening playback generation reported a terminal failure.",
                    state
                        .error()
                        .unwrap_or_else(|| "The playback engine could not open this source.".into())
                        .into(),
                ));
                cx.notify();
            }
        }
        false
    }

    pub(crate) fn open_source(&mut self, path: PathBuf, disc: bool, cx: &mut Context<Self>) {
        self.request_open(path, disc, OpenQueue::Keep, cx);
    }

    pub(crate) fn show_ineligible(&mut self, path: &Path, disc: bool, cx: &mut Context<Self>) {
        let source = SourceKind::of(path, disc);
        self.options.record(&format!("route ineligible {source:?}"));
        self.error = Some(self.reports.ui_error(
            "routing",
            "MediaApp::show_ineligible",
            "The installed or pinned engines do not accept this source.",
            match source {
                SourceKind::BluRay
                | SourceKind::AudioCd
                | SourceKind::Vcd
                | SourceKind::Capture => "This input needs the isolated VLC engine in the full player.",
                SourceKind::Address => {
                    "Open a network address with the VLC engine in the full player."
                }
                SourceKind::Share => "Choose an engine that can read network paths.",
                SourceKind::Dvd => {
                    "Choose VLC or the native MPC engine for an authored DVD folder."
                }
                SourceKind::SharedDvd => "Open a shared DVD folder with VLC in the full player.",
                SourceKind::UnsupportedDvd => {
                    "Choose a local disc folder or an available optical drive."
                }
                SourceKind::Local => "Choose an available playback engine in Settings.",
            }
            .into(),
        ));
        self.dismiss_menu();
        self.wake.notify();
        cx.notify();
    }

    pub(crate) fn accept_source(
        &mut self,
        path: PathBuf,
        disc: bool,
        route: Route,
        queue: OpenQueue,
        cx: &mut Context<Self>,
    ) -> bool {
        let preview = match &queue {
            OpenQueue::Preview(kind) => Some(*kind),
            _ => None,
        };
        let opened = self.start_route(&path, disc, route, preview);
        if opened {
            self.title = open_media::source_title(&path, disc).unwrap_or_else(|| media_title(&path));
            self.now_playing = true;
            self.drop_library_thumbnails(cx);
            self.disc = disc;
            self.navigation = None;
            self.next_navigation = Instant::now();
            self.current = Some(path);
            self.pending_open = Some(profile::Opening {
                generation: self.state.generation,
                queue,
                revision: self.browser.queue_revision(),
            });
            if self.state.ready() {
                self.confirm_open(self.state.generation);
            } else if self.state.ended() {
                self.pending_open = None;
            }
            self.subtitle_cursor = 0;
            self.rendered_subtitle = "".into();
            self.bitmap_subtitle.set(None, cx);
            self.subtitle_delay = None;
            self.audio_delay = None;
            self.loop_markers = LoopMarkers::default();
            self.entry = None;
            self.equalizer = None;
            self.scrub = None;
            self.volume_request = None;
        }
        self.dismiss_menu();
        self.wake.notify();
        cx.notify();
        opened
    }

    pub(crate) fn open_picker(&mut self, picker: Picker, window: &Window, cx: &mut Context<Self>) {
        if matches!(picker, Picker::Files | Picker::Folder | Picker::Dvd) {
            self.route_work.cancel();
            self.cancel_import();
        }
        let folders = matches!(
            picker,
            Picker::Folder
                | Picker::Dvd
                | Picker::LibraryMusic
                | Picker::LibraryVideo
                | Picker::Media(open_media::Browse::Folder)
        );
        let selected = cx.prompt_for_paths(PathPromptOptions {
            files: !folders,
            directories: folders,
            multiple: matches!(
                picker,
                Picker::Files | Picker::PlaylistFiles | Picker::Media(open_media::Browse::Files)
            ),
            prompt: Some(
                match picker {
                    Picker::Files => "Open file(s)",
                    Picker::Folder => "Open folder",
                    Picker::Subtitle => "Add subtitle file",
                    Picker::Dvd => "Open DVD folder",
                    Picker::LibraryMusic | Picker::LibraryVideo => "Add folder",
                    Picker::PlaylistFiles => "Add files to playlist",
                    Picker::Media(kind) => kind.label(),
                }
                .into(),
            ),
        });
        let playlist = self
            .browser
            .selected_playlist
            .as_ref()
            .filter(|_| picker == Picker::PlaylistFiles)
            .map(|s| s.path.clone());
        let generation = self.state.generation;
        self.open_request = self.open_request.wrapping_add(1);
        let request = self.open_request;
        self.picker_open = true;
        cx.spawn_in(window, async move |view, cx| {
            let paths = match selected.await {
                Ok(Ok(Some(paths))) => Some(paths),
                _ => None,
            };
            let _ = view.update(cx, |view, cx| {
                if request != view.open_request {
                    return;
                }
                view.picker_open = false;
                view.wake.notify();
                let Some(paths) = paths else {
                    cx.notify();
                    return;
                };
                if let Picker::Media(kind) = picker {
                    if let Some(panel) = view.open_media.as_mut() {
                        panel.picked(kind, paths);
                    }
                    cx.notify();
                } else if picker == Picker::Subtitle {
                    if generation == view.state.generation
                        && let Some(path) = paths.first()
                    {
                        view.file_command(Action::SubtitleFile, path, cx);
                    }
                } else if picker == Picker::Dvd {
                    if let Some(path) = paths.into_iter().next() {
                        view.open_source(path, true, cx);
                    }
                } else if matches!(picker, Picker::LibraryMusic | Picker::LibraryVideo) {
                    if let Some(path) = paths.into_iter().next() {
                        view.change_folder(picker == Picker::LibraryMusic, path, true, cx);
                    }
                } else if picker == Picker::PlaylistFiles {
                    if let Some(list) = playlist
                        && !view.closing
                        && !view.now_playing
                        && view.page == Page::Playlists
                        && view
                            .browser
                            .selected_playlist
                            .as_ref()
                            .is_some_and(|s| s.path == list)
                        && !paths.is_empty()
                    {
                        if paths.iter().all(|path| media_extension(path).is_some()) {
                            view.add_playlist_entries(list, &paths, cx);
                        } else {
                            view.error = Some(view.reports.issue(
                                "library",
                                "MediaApp::open_picker",
                                "Choose supported audio or video files. No files were added.",
                            ));
                        }
                    }
                    cx.notify();
                } else if paths.is_empty() {
                    view.error = Some(view.reports.issue(
                        "library",
                        "MediaApp::open_picker",
                        "The folder contains no supported media files",
                    ));
                    cx.notify();
                } else {
                    view.import_files(paths, picker == Picker::Folder, cx);
                }
            });
        })
        .detach();
    }

    pub(crate) fn save_snapshot(&mut self, window: &Window, cx: &mut Context<Self>) {
        let Some(path) = self.current.as_ref() else {
            return;
        };
        let directory = path.parent().unwrap_or(&self.options.runtime);
        let path = cx.prompt_for_new_path(directory, Some("Snapshot.png"));
        let generation = self.state.generation;
        cx.spawn_in(window, async move |view, cx| {
            if let Ok(Ok(Some(path))) = path.await {
                let _ = view.update(cx, |view, cx| {
                    if generation == view.state.generation {
                        view.file_command(Action::Snapshot, &path, cx);
                    }
                });
            }
        })
        .detach();
    }

    pub(crate) fn save_playlist(&self, window: &Window, cx: &mut Context<Self>) {
        let directory = self
            .queue
            .first()
            .and_then(|path| path.parent())
            .unwrap_or(&self.options.runtime);
        let selected = cx.prompt_for_new_path(directory, Some("Play queue.m3u8"));
        let queue = self.queue.to_vec();
        cx.spawn_in(window, async move |view, cx| {
            let Ok(Ok(Some(path))) = selected.await else {
                return;
            };
            let result = cx
                .background_executor()
                .spawn(async move {
                    let mut playlist = String::from("#EXTM3U\n");
                    for path in queue {
                        let path = path.to_string_lossy();
                        if !path.contains(['\r', '\n']) {
                            playlist.push_str(&path);
                            playlist.push('\n');
                        }
                    }
                    fs::write(path, playlist)
                })
                .await;
            if let Err(error) = result {
                let _ = view.update(cx, |view, cx| {
                    view.error = Some(view.reports.ui_error(
                        "library",
                        "MediaApp::save_playlist",
                        "Writing the playlist failed.",
                        format!("Could not save the playlist. {error}").into(),
                    ));
                    view.wake.notify();
                    cx.notify();
                });
            }
        })
        .detach();
    }

    pub(crate) fn show_entry(&mut self, kind: EntryKind, window: &mut Window, cx: &mut Context<Self>) {
        let text = match kind {
            EntryKind::Time => controls::clock(self.state.position),
            EntryKind::Network | EntryKind::Playlist | EntryKind::Delay(_) => String::new(),
        };
        self.entry = Some(Entry {
            kind,
            generation: self.state.generation,
            edit: search::SearchEdit::selected(text),
            error: false,
        });
        window.focus(&self.entry_focus, cx);
    }

    pub(crate) fn close_entry(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.entry = None;
        window.focus(&self.focus, cx);
    }

    pub(crate) fn submit_entry(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(entry) = &mut self.entry else {
            return;
        };
        let text = entry.edit.text.trim();
        match entry.kind {
            EntryKind::Delay(target) => {
                let generation = entry.generation;
                let ms = DelayTarget::parse_ms(&entry.edit.text);
                if ms.is_some_and(|ms| self.request_delay(target, generation, ms)) {
                    self.close_entry(window, cx);
                } else if let Some(entry) = &mut self.entry {
                    entry.error = true;
                }
                return;
            }
            EntryKind::Playlist => {
                let title = text.to_owned();
                if self.create_owned_playlist(&title, cx) {
                    self.close_entry(window, cx);
                    window.focus(&self.playlist_add_focus, cx);
                } else if let Some(entry) = self.entry.as_mut() {
                    entry.error = true;
                }
                return;
            }
            EntryKind::Time
                if entry.generation == self.state.generation && self.state.can_seek() =>
            {
                if let Some(seconds) = Player::parse_time(text, self.state.duration) {
                    self.native(Action::Seek, seconds);
                    self.close_entry(window, cx);
                    return;
                }
            }
            EntryKind::Network => {
                let valid = text.split_once("://").is_some_and(|(scheme, target)| {
                    ["http", "https", "rtsp", "rtmp", "mms"]
                        .iter()
                        .any(|s| scheme.eq_ignore_ascii_case(s))
                        && !target.is_empty()
                        && !target.starts_with('/')
                        && !text.chars().any(char::is_whitespace)
                });
                if valid && self.options.engines.contains(&Engine::Vlc) {
                    let path = PathBuf::from(text);
                    self.close_entry(window, cx);
                    self.request_open(path, false, OpenQueue::Stream, cx);
                    return;
                }
            }
            _ => {}
        }
        entry.error = true;
    }

    pub(crate) fn begin_scrub(
        &mut self,
        generation: u64,
        target: f64,
        grab_offset: f32,
        cx: &mut Context<Self>,
    ) {
        let Some(player) = &self.player else { return };
        if self.closing || generation != self.state.generation || !self.state.can_seek() {
            return;
        }
        if let Some(previous) = self.scrub.as_mut()
            && previous.generation == generation
            && previous.end.is_some()
            && !Self::submit_scrub_end(player, previous)
        {
            return;
        }
        let was_playing = self.state.playing()
            || self
                .scrub
                .as_ref()
                .is_some_and(|previous| previous.generation == generation && previous.resume);
        if was_playing && !player.session_command(generation, Action::Pause, 0.0) {
            return;
        }
        let mut scrub = timeline_scrub::Scrub::start(
            generation,
            target,
            self.state.duration,
            grab_offset,
            was_playing,
        );
        scrub.origin = self.state.position;
        self.reports.expect_paint("timeline drag");
        scrub.preview(Instant::now(), |value, _| {
            player.scrub(generation, value, false)
        });
        self.scrub = Some(scrub);
        self.wake.notify();
        cx.notify();
    }

    pub(crate) fn move_scrub(&mut self, target: f64, cx: &mut Context<Self>) {
        self.reports.expect_paint("timeline drag");
        if let Some(scrub) = self.scrub.as_mut()
            && scrub.held
            && scrub.generation == self.state.generation
            && scrub.target != target
        {
            scrub.target = target;
            if let Some(player) = &self.player
                && self.state.can_seek()
            {
                let generation = scrub.generation;
                scrub.preview(Instant::now(), |value, settled| {
                    if settled {
                        player.refine_scrub(generation, value)
                    } else {
                        player.scrub(generation, value, false)
                    }
                });
            }
            self.wake.notify();
            cx.notify();
        }
    }

    pub(crate) fn submit_scrub_end(player: &Player, scrub: &mut timeline_scrub::Scrub) -> bool {
        let generation = scrub.generation;
        scrub.submit_end(
            Instant::now(),
            |target| player.finish_scrub(generation, Some(target)),
            || player.finish_scrub(generation, None),
        )
    }

    pub(crate) fn end_scrub(&mut self, target: Option<f64>, cx: &mut Context<Self>) {
        let Some(scrub) = self.scrub.as_mut().filter(|scrub| scrub.held) else {
            return;
        };
        scrub.release(target);
        if self.options.trace.is_some() {
            self.options.record(&format!(
                "scrub end commit={} target={:.3} generation={}",
                target.is_some(),
                scrub.target,
                scrub.generation
            ));
        }
        if self.closing || scrub.generation != self.state.generation || self.state.retired() {
            self.scrub = None;
        } else if self.state.can_seek()
            && let Some(player) = &self.player
        {
            Self::submit_scrub_end(player, scrub);
        }
        self.wake.notify();
        cx.notify();
    }

    pub(crate) fn finish_scrub(&mut self, target: f64, cx: &mut Context<Self>) {
        self.end_scrub(Some(target), cx);
    }

    pub(crate) fn cancel_scrub(&mut self, cx: &mut Context<Self>) {
        self.end_scrub(None, cx);
    }

    pub(crate) fn displayed_volume(&self) -> i32 {
        self.volume_request
            .as_ref()
            .map_or(self.state.volume, |request| request.percent)
    }

    pub(crate) fn set_volume(&mut self, percent: i32, cx: &mut Context<Self>) {
        let percent = percent.clamp(0, 100);
        if self.displayed_volume() != percent && self.submit_native(Action::Volume, percent.into())
        {
            self.volume_request = Some(VolumeRequest {
                percent,
                generation: self.state.generation,
                deadline: Instant::now() + VolumeRequest::ACK_TIMEOUT,
            });
            self.wake.notify();
            cx.notify();
        }
    }

    pub(crate) fn finish_volume_drag(&mut self, cx: &mut Context<Self>) {
        if self.volume_grab_offset.take().is_some() {
            if let Some(request) = &mut self.volume_request {
                request.deadline = Instant::now() + VolumeRequest::ACK_TIMEOUT;
            }
            self.wake.notify();
            cx.notify();
        }
    }

    pub(crate) fn dropped(
        &mut self,
        paths: &gpui::ExternalPaths,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self.closing
            || self.picker_open
            || self.entry.is_some()
            || self.open_media.is_some()
            || self.equalizer.is_some()
            || self.properties.is_some()
        {
            return;
        }
        let files = paths.paths();
        self.dismiss_menu();
        self.sync_menu_focus(window, cx);
        if let [path] = files
            && path
                .extension()
                .and_then(|s| s.to_str())
                .is_some_and(|ext| {
                    ["srt", "ass", "ssa", "vtt"]
                        .iter()
                        .any(|e| ext.eq_ignore_ascii_case(e))
                })
        {
            if self.state.ready() && self.state.supports(Capability::ExternalSubtitles) {
                self.file_command(Action::SubtitleFile, path, cx);
            } else {
                self.error = Some(self.reports.issue(
                    "library",
                    "MediaApp::dropped",
                    "Open a video that supports external subtitles first.",
                ));
            }
        } else if import::droppable(files) {
            self.import_files(files.to_vec(), false, cx);
        } else {
            self.error = Some(self.reports.issue(
                "library",
                "MediaApp::dropped",
                "Drop audio or video files together, or drop one subtitle file.",
            ));
        }
        self.chrome_activity = true;
        self.wake.notify();
        cx.notify();
    }

    pub(crate) fn file_command(&mut self, action: Action, path: &Path, cx: &mut Context<Self>) {
        if self
            .player
            .as_ref()
            .is_none_or(|player| !player.command_with_path(self.state.generation, action, path))
        {
            self.error = Some(self.reports.issue(
                "playback",
                "MediaApp::file_command",
                "The playback engine could not complete the command",
            ));
            cx.notify();
        }
        self.wake.notify();
    }

    pub(crate) fn request_delay(&mut self, target: DelayTarget, generation: u64, ms: i32) -> bool {
        let submitted = self.state.generation == generation
            && self
                .player
                .as_ref()
                .is_some_and(|player| player.request_delay(&self.state, self.engine, target, ms));
        self.options
            .record(&format!("delay {target:?} {ms} submitted {submitted}"));
        if submitted {
            match target {
                DelayTarget::Audio => self.audio_delay = Some(ms),
                DelayTarget::Subtitle => self.subtitle_delay = Some(ms),
            }
            self.wake.notify();
        }
        submitted
    }

    pub(crate) fn native(&mut self, action: Action, number: f64) {
        self.submit_native(action, number);
    }

    pub(crate) fn submit_native(&mut self, action: Action, number: f64) -> bool {
        if matches!(action, Action::Stop) {
            self.cancel_import();
            self.route_work.cancel();
        }
        if let Some(player) = &self.player {
            if matches!(action, Action::Play | Action::Pause)
                && let Some(scrub) = self.scrub.as_mut()
                && scrub.generation == self.state.generation
                && scrub.end.is_some()
            {
                scrub.resume = matches!(action, Action::Play);
                if self.state.can_seek() {
                    Self::submit_scrub_end(player, scrub);
                }
                self.wake.notify();
                return true;
            }
            let accepted = player.command(action, number);
            if !accepted {
                self.reports.journal.report(
                    diagnostics::Severity::Warning,
                    "controls",
                    "command_rejected",
                    "MediaApp::submit_native",
                    "The active engine did not accept a submitted transport command.",
                    Some(action as i64),
                );
            }
            if accepted {
                match action {
                    Action::Stop => {
                        self.pending_open = None;
                        self.opening_route = None;
                        self.end_of_item.stop();
                        self.open_request = self.open_request.wrapping_add(1);
                        self.picker_open = false;
                        self.scrub = None;
                        player.loop_action(LoopAction::Clear, &mut self.loop_markers);
                    }
                    Action::Play => {
                        self.scrub = None;
                        self.end_of_item.play(self.state.ended());
                    }
                    Action::Pause => self.scrub = None,
                    Action::Seek
                    | Action::Back10
                    | Action::Forward30
                    | Action::PreviousChapter
                    | Action::NextChapter => {
                        if let Some(scrub) = self.scrub.as_mut()
                            && scrub.end.is_some()
                        {
                            scrub.end = Some(timeline_scrub::End::ResumeOnly);
                        }
                    }
                    _ => {}
                }
            }
            if self.options.trace.is_some() {
                self.options
                    .record(&format!("command {action:?} {number} accepted {accepted}"));
            }
            self.wake.notify();
            return accepted;
        }
        false
    }

    pub(crate) fn navigation_menu(menu: Menu) -> bool {
        matches!(
            menu,
            Menu::Advanced | Menu::VideoTracks | Menu::DiscTitles | Menu::Chapters | Menu::Disc
        )
    }

    pub(crate) fn prepare_menu(&mut self, menu: Menu) {
        self.menu = Some(menu);
        self.menu_bar.clear_row_hover();
        self.menu_index = None;
        self.menu_generation = self.menu_generation.wrapping_add(1);
        self.menu_opened_at = Instant::now();
        self.menu_session = self.state.generation;
        self.menu_scrolls.borrow_mut().remove(&menu);
        self.options.record(&format!("menu {:?}", self.menu));
        if matches!(
            menu,
            Menu::Languages
                | Menu::Audio
                | Menu::AudioTracks
                | Menu::Subtitle
                | Menu::SubtitleTracks
        ) {
            self.menu_tracks = self.player.as_ref().map_or_else(Vec::new, |player| {
                [true, false]
                    .into_iter()
                    .filter(|audio| {
                        self.menu_anchor() == Some(Menu::Languages)
                            || *audio == matches!(menu, Menu::Audio | Menu::AudioTracks)
                    })
                    .flat_map(|audio| {
                        player
                            .tracks(audio)
                            .into_iter()
                            .map(move |track| (audio, track))
                    })
                    .collect()
            });
        }
        if matches!(menu, Menu::AudioTracks | Menu::SubtitleTracks) {
            let audio = menu == Menu::AudioTracks;
            if let Some(index) = self
                .menu_tracks
                .iter()
                .filter(|(kind, _)| *kind == audio)
                .position(|(_, track)| track.selected)
            {
                self.menu_index = Some(index);
                self.menu_scroll(menu).scroll_to_item(index);
            }
        }
        if Self::navigation_menu(menu) {
            self.navigation = self.player.as_ref().and_then(Player::navigation);
            self.next_navigation = Instant::now() + Duration::from_millis(100);
        }
        self.wake.notify();
    }

    pub(crate) fn menu_anchor(&self) -> Option<Menu> {
        self.menu_parents
            .first()
            .map(|parent| parent.menu)
            .or(self.menu)
    }

    pub(crate) fn menu_scroll(&self, menu: Menu) -> ScrollHandle {
        self.menu_scrolls
            .borrow_mut()
            .entry(menu)
            .or_default()
            .clone()
    }

    pub(crate) fn sync_menu_focus(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if let Some(owner) = self.transport_windows.owner_for(window) {
            cx.defer(move |cx| {
                let _ = owner.update(cx, |view, window, cx| view.sync_menu_focus(window, cx));
            });
            return;
        }
        if self.menu.is_some() {
            if self.menu_return_focus.is_none() {
                self.menu_return_focus =
                    Some(window.focused(cx).unwrap_or_else(|| self.focus.clone()));
            }
            window.focus(&self.menu_focus, cx);
        } else if let Some(previous) = self.menu_return_focus.take()
            && self.menu_focus.contains_focused(window, cx)
        {
            window.focus(&previous, cx);
        }
    }

    pub(crate) fn hover_title_menu(&mut self, menu: Menu, cx: &mut Context<Self>) {
        if self
            .menu_anchor()
            .is_some_and(|anchor| anchor.in_titlebar() && anchor != menu)
        {
            self.dismiss_menu();
            self.prepare_menu(menu);
            cx.notify();
        }
    }

    pub(crate) fn open_panes(&self) -> impl Iterator<Item = OpenPane> + '_ {
        self.menu_parents
            .iter()
            .map(|p| OpenPane {
                menu: p.menu,
                selected: Some(p.row),
                generation: p.generation,
                opened_at: p.opened_at,
            })
            .chain(self.menu.map(|menu| OpenPane {
                menu,
                selected: self.menu_index,
                generation: self.menu_generation,
                opened_at: self.menu_opened_at,
            }))
    }

    pub(crate) fn menu_instance(&self, menu: Menu, generation: u64) -> bool {
        self.open_panes()
            .any(|pane| pane.menu == menu && pane.generation == generation)
    }

    pub(crate) fn activate_menu_item(
        &mut self,
        menu: Menu,
        index: usize,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let Some(action) = controls::menu_rows(self, menu, window.is_fullscreen())
            .get(index)
            .and_then(|item| item.invocation(self.state.generation))
        else {
            return;
        };
        if matches!(action, Command::Submenu(_))
            && self
                .menu_parents
                .iter()
                .any(|parent| parent.menu == menu && parent.row == index)
        {
            return;
        }
        let origin_generation = self.menu_session;
        if self.menu != Some(menu) {
            let Some(ancestor) = self.menu_parents.iter().position(|item| item.menu == menu) else {
                return;
            };
            let opened_at = self.menu_parents[ancestor].opened_at;
            self.menu_parents.truncate(ancestor);
            self.prepare_menu(menu);
            self.menu_opened_at = opened_at;
        }
        self.menu_index = Some(index);
        self.dispatch_command(Some(origin_generation), action, window, cx);
    }

    pub(crate) fn dismiss_menu(&mut self) {
        self.menu = None;
        self.menu_bar.clear_row_hover();
        self.menu_parents.clear();
        self.menu_index = None;
        self.menu_scrolls.borrow_mut().clear();
        self.volume_grab_offset = None;
        self.thumb_motion[1] = Default::default();
    }

    pub(crate) fn dismiss_window_menu(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if self.menu.is_some() {
            self.dismiss_menu();
            self.menu_bar.alt_pending = false;
            self.menu_bar.hot_heading = None;
            self.sync_menu_focus(window, cx);
            cx.notify();
        }
    }

    pub(crate) fn back_menu(&mut self) {
        if let Some(parent) = self.menu_parents.pop() {
            let scroll = self.menu_scroll(parent.menu);
            self.prepare_menu(parent.menu);
            self.menu_opened_at = parent.opened_at;
            self.menu_scrolls
                .borrow_mut()
                .insert(parent.menu, scroll.clone());
            self.menu_index = Some(parent.row);
            scroll.scroll_to_item(parent.row);
        } else {
            self.dismiss_menu();
        }
    }

    pub(crate) fn previous_rewinds(&self) -> bool {
        self.state.can_seek() && self.state.position > 3.0
    }

    pub(crate) fn can_previous(&self) -> bool {
        self.previous_rewinds() || self.queue.target(Step::Previous, self.repeat).is_some()
    }

    pub(crate) fn can_next(&self) -> bool {
        self.queue.target(Step::Next, self.repeat).is_some()
    }

    pub(crate) fn select_adjacent(&mut self, step: Step, cx: &mut Context<Self>) {
        if step == Step::Previous && self.previous_rewinds() {
            self.native(Action::Seek, 0.0);
        } else if let Some(slot) = self.queue.target(step, self.repeat) {
            self.open_slot(slot, cx);
        } else if step == Step::End
            && self.repeat == Repeat::One
            && self.disc
            && let Some(path) = self.current.clone()
        {
            self.open_source(path, true, cx);
        } else if step == Step::End {
            self.record_slot("queue-end");
        }
    }

    pub(crate) fn command(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.dispatch_command(None, command, window, cx);
    }

    /// Unified generation-checked command entry point (A01, A02, BUG-034).
    pub(crate) fn dispatch_command(
        &mut self,
        origin_generation: Option<u64>,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self.closing {
            return;
        }
        if let Some((owner, menu, revision, media_generation)) =
            self.transport_windows.command_source(window)
        {
            // A detached popup may close or switch media between its pointer
            // callback and dispatch on the root. Validate both menu revision
            // and source media generation.
            let captured_generation = origin_generation.or(Some(media_generation));
            cx.defer(move |cx| {
                let _ = owner.update(cx, |view, window, cx| {
                    if view.menu_instance(menu, revision) {
                        view.dispatch_command(captured_generation, command, window, cx);
                    }
                });
            });
            return;
        }
        let ctx = CommandContext::from_view(self, window.is_fullscreen());
        if Window::window_handle(window).downcast::<Self>().is_none()
            || !commands::modal_allows(
                command,
                self.properties.is_some(),
                self.open_media.is_some(),
            )
            || CommandRegistry::validate_execution(command, origin_generation, &ctx).is_err()
        {
            return;
        }
        if let Some(action) = bug_report::visual_action(command) {
            self.reports.expect_paint(action);
        }
        self.chrome_activity = true;
        self.wake.notify();
        if let Command::MenuItem(menu, index, generation) = command {
            if self.menu_instance(menu, generation) {
                self.activate_menu_item(menu, index, window, cx);
            }
            return;
        }
        let previous_menu = self.menu;
        let previous_anchor = self.menu_anchor();
        let keeps_menu = commands::keeps_menu(previous_menu, command);
        if !keeps_menu {
            self.dismiss_menu();
        }
        match command {
            Command::Media(action) => self.media_action(action, window, cx),
            Command::Rtx(generation, enable) => {
                if generation != self.state.generation
                    || !CommandRegistry::engine_supports_rtx_vsr(self.engine)
                    || !self.state.supports(Capability::RtxAvailable)
                    || !self.submit_native(Action::RtxSuperResolution, f64::from(enable))
                {
                    self.error = Some(self.reports.issue(
                        "playback",
                        "MediaApp::dispatch_command",
                        "The renderer could not accept the RTX Video Super Resolution request.",
                    ));
                }
            }
            Command::ToggleMenu(menu) => self.toggle_menu(menu, previous_anchor, window, cx),
            Command::Submenu(menu) => self.enter_submenu(menu, previous_menu),
            Command::ToggleMenuBar => self.show_menu_bar = !self.show_menu_bar,
            Command::BackMenu => self.back_menu(),
            Command::MenuItem(..) => return,
            Command::CastUnavailable => return,
            Command::LaunchOriginalTool(tool) => {
                self.launch_original_tool(tool, window, cx);
            }
            Command::SelectTrack(generation, action, id) => {
                self.select_track(generation, action, id)
            }
            Command::CaptionStyle(style) => self.set_caption_style(style),
            Command::OpenFiles
            | Command::OpenFolder
            | Command::OpenDvd
            | Command::OpenNetwork
            | Command::OpenRecent(_)
            | Command::SavePlaylist
            | Command::GoTo
            | Command::SubmitEntry
            | Command::CancelEntry
            | Command::SubtitleFile
            | Command::SaveSnapshot => self.file_command_action(command, window, cx),
            Command::Properties => self.open_properties(window, cx),
            Command::CloseProperties => self.close_properties(window, cx),
            Command::DismissError => {
                self.error = None;
                self.overlay.expire(&mut self.error, Instant::now());
                window.focus(&self.focus, cx);
                cx.notify();
            }
            Command::BugReports => self.show_bug_reports(window, cx),
            Command::OpenReportFolder => {
                let status = self.reports.journal.status();
                if let Some(path) = status.latest.or(status.directory) {
                    cx.reveal_path(&path);
                }
            }
            Command::VolumeDelta(_)
            | Command::PlayPause
            | Command::Native(..)
            | Command::Previous
            | Command::Next
            | Command::Shuffle
            | Command::Repeat => self.transport_command(command, cx),
            Command::Page(..) => self.change_page(command, window, cx),
            Command::Theme(..)
            | Command::Accent(..)
            | Command::SettingsSection(..)
            | Command::RefreshLibraries
            | Command::RememberRecent
            | Command::LibraryFolder(..)
            | Command::RemoveLibraryFolder(..) => self.update_setting(command, window, cx),
            Command::LibrarySort(..)
            | Command::VideoFolders(..)
            | Command::ShowFolder(..)
            | Command::BrowseVideoFolder(..)
            | Command::UpVideoFolder
            | Command::ToggleSelected(..)
            | Command::SelectAllVisible
            | Command::ClearSelection
            | Command::LibraryProperties
            | Command::PlayLibrary(..)
            | Command::QueueSelection(..)
            | Command::AddSelectionToPlaylist(..)
            | Command::ClearQueue
            | Command::PlayQueueItem(..)
            | Command::CreatePlaylist(..)
            | Command::Playlist(..)
            | Command::PlayLibraryCard(..)
            | Command::QueueLibraryCard(..) => self.act_on_library(command, window, cx),
            Command::ToggleSidebar => self.sidebar_open = !self.sidebar_open,
            Command::Search => {
                self.now_playing = false;
                self.sidebar_open = window.viewport_size().width < px(1100.0);
                window.focus(&self.search_focus, cx);
            }
            Command::ClearSearch => {
                self.clear_search();
                self.browser.selected.clear();
                window.focus(&self.search_focus, cx);
            }
            Command::Equalizer
                if self.state.supports(Capability::Equalizer) && self.state.ready() =>
            {
                self.open_equalizer(window, cx)
            }
            Command::Equalizer => {}
            Command::EqToggle
            | Command::EqGain(..)
            | Command::EqLink
            | Command::EqAdvanced
            | Command::EqPreset
            | Command::EqReset
            | Command::EqApply
            | Command::EqClose => self.edit_equalizer(command, window, cx),
            Command::TogglePlaying | Command::ShowPlaying => {
                self.toggle_playing_page(command, window, cx)
            }
            Command::Fullscreen => self.request_fullscreen(window, cx),
            Command::Mini => self.toggle_mini(window, cx),
            Command::Pin if !window.is_fullscreen() => self.toggle_pin(),
            Command::Pin => {}
            Command::Engine(preference) => {
                self.cancel_scrub(cx);
                self.request_preference(preference, cx);
            }
            Command::Navigate(kind, id) => {
                self.invoke_navigation(kind, id);
                if matches!(kind, NavigationKind::DiscMenu) {
                    window.focus(&self.focus, cx);
                    self.chrome_keyboard = false;
                    self.chrome_activity = false;
                }
            }
            Command::EnterDelay(_)
            | Command::TimingDelay(..)
            | Command::Loop(_)
            | Command::AddBookmark
            | Command::SeekBookmark(_)
            | Command::ClearBookmarks => self.timeline_command(command, window, cx),
            Command::Close => {
                if self.request_close(cx) {
                    window.remove_window();
                }
            }
        }
        if self.menu != previous_menu
            || matches!(command, Command::ToggleMenu(_) | Command::Submenu(_))
        {
            self.sync_menu_focus(window, cx);
        }
        cx.notify();
    }

    pub(crate) fn request_close(&mut self, cx: &mut Context<Self>) -> bool {
        self.cancel_import();
        self.route_work.cancel();
        self.opening_route = None;
        self.pending_open = None;
        self.transport_windows.close(cx);
        let Some(player) = &self.player else {
            return true;
        };
        if self.state.retired() && self.current.is_none() {
            return true;
        }
        if !self.closing {
            self.scrub = None;
            self.closing = true;
            self.menu = None;
            set_video_scene(self.hwnd, None);
            player.request_shutdown();
            self.wake.notify();
            cx.notify();
        }
        false
    }
}

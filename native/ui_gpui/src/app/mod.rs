//! Application bootstrap, window lifecycle, thumbnail orchestration, and GPUI Render impl.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

pub(crate) mod dispatch;
pub(crate) mod polling;
pub(crate) mod state;
pub(crate) mod window_events;

use std::{
    borrow::Cow,
    cell::RefCell,
    collections::HashMap,
    env,
    fs::{self, OpenOptions},
    io::Write,
    path::PathBuf,
    rc::Rc,
    sync::Arc,
    time::{Duration, Instant},
};

use anyhow::{Context as _, Result, bail, ensure};
use gpui::{
    Application, Bounds, Context, Render, SharedString, TitlebarOptions, Window,
    WindowBackgroundAppearance, WindowBounds, WindowOptions, prelude::*, px, size,
};
use gpui_windows::{VideoPlane, VideoScene, VideoViewport, WindowsPlatform, set_video_scene};
use media_player_client::library::{self, Source};
use media_player_client::queue::{EndOfItem, PlayQueue, Repeat};
use media_player_client::routing::SourceKind;
use raw_window_handle::{HasWindowHandle, RawWindowHandle};

use crate::{
    TITLE_HEIGHT,
    appearance::{Appearance, Palette},
    browser::Browser,
    bug_report, controls, diagnostics, media_title, menu_bar, open_media, overlay,
    playback::{
        CaptionSlot, ChromeFrame, Engine, LoopMarkers, PlaybackState, Player, TransportLayout,
    },
    profile, search,
    source_route::RouteWork,
    thumbnail_cache, transport_flyout,
};

pub(crate) use state::*;

#[derive(Clone)]
pub(crate) struct Options {
    pub(crate) assets: PathBuf,
    pub(crate) app_icon: bool,
    pub(crate) home_gradient: bool,
    pub(crate) runtime: PathBuf,
    pub(crate) worker: PathBuf,
    pub(crate) files: Vec<PathBuf>,
    pub(crate) disc: bool,
    pub(crate) engine: Engine,
    pub(crate) pinned_engine: Option<Engine>,
    pub(crate) engines: Vec<Engine>,
    pub(crate) trace: Option<PathBuf>,
    pub(crate) profile: Option<PathBuf>,
    pub(crate) smoke_report: Option<PathBuf>,
    pub(crate) test_window_title: Option<SharedString>,
    pub(crate) test_popup_failure: bool,
}

impl Options {
    pub(crate) fn read() -> Result<Self> {
        let exe = env::current_exe()?;
        let bin = exe
            .parent()
            .context("Could not find the player directory")?;
        let runtime = bin
            .ancestors()
            .nth(2)
            .context("Could not find the runtime directory")?;
        let mut options = Self {
            assets: bin.join("reference-assets"),
            app_icon: false,
            home_gradient: false,
            runtime: runtime.to_path_buf(),
            worker: bin.join("MediaPlayer.VlcWorker.exe"),
            files: Vec::new(),
            disc: false,
            engine: Engine::Vlc,
            pinned_engine: None,
            engines: Vec::new(),
            trace: None,
            profile: None,
            smoke_report: None,
            test_window_title: None,
            test_popup_failure: false,
        };
        let mut requested_engine = None;
        let mut chrome_smoke = false;
        let mut args = env::args_os().skip(1);
        while let Some(arg) = args.next() {
            let mut value = || {
                args.next()
                    .with_context(|| format!("Missing value for {}", arg.to_string_lossy()))
            };
            if options.files.len() > 10_000 {
                bail!("Open up to 10,000 items at a time.");
            }
            match arg.to_str() {
                Some("--open" | "--dvd" | "--bluray") => {
                    let source = PathBuf::from(value()?);
                    options.files.push(if arg == "--bluray" {
                        open_media::bluray_path(source)
                    } else {
                        source
                    });
                    options.disc |= arg != "--open";
                }
                Some("--") => {
                    options
                        .files
                        .extend(args.take(10_001 - options.files.len()).map(PathBuf::from));
                    break;
                }
                Some("--runtime-root") => options.runtime = value()?.into(),
                Some("--reference-assets") => options.assets = value()?.into(),
                Some("--worker") => options.worker = value()?.into(),
                Some("--trace") => options.trace = Some(value()?.into()),
                Some("--test-popup-failure") => options.test_popup_failure = true,
                Some("--profile-root") => options.profile = Some(value()?.into()),
                Some("--test-window-title") => {
                    options.test_window_title =
                        Some(value()?.to_string_lossy().into_owned().into());
                }
                Some("--ui-chrome-smoke") => chrome_smoke = true,
                Some("--smoke-report") => options.smoke_report = Some(value()?.into()),
                Some("--backend") => {
                    let name = value()?;
                    requested_engine = if name == "auto" {
                        None
                    } else {
                        Some(
                            name.to_str()
                                .and_then(Engine::from_cli)
                                .context("Choose auto, vlc, mpc-native, mpc or mpv")?,
                        )
                    };
                }
                Some(flag) if flag.starts_with('-') => bail!("Unknown option {flag}"),
                _ => options.files.push(arg.into()),
            }
        }
        ensure!(
            options.files.len() <= 10_000,
            "Open up to 10,000 items at a time."
        );
        ensure!(
            !options.test_popup_failure || (options.trace.is_some() && options.profile.is_some()),
            "Popup testing requires an explicit trace and test profile."
        );
        ensure!(
            options.profile.as_ref().is_none_or(|p| p.is_absolute()),
            "The profile directory must be absolute."
        );
        ensure!(
            !options.disc || options.files.len() == 1,
            "Open a disc folder on its own"
        );
        let valid_image = |name: &str| {
            let file = options.assets.join(name);
            fs::metadata(&file).is_ok_and(|m| m.len() <= 8 << 20) && image::open(file).is_ok()
        };
        options.app_icon = valid_image("MediaPlayerAppList.png");
        options.home_gradient = valid_image("HomeGradient.png");
        ensure!(
            chrome_smoke == options.smoke_report.is_some(),
            "Supply --ui-chrome-smoke together with --smoke-report"
        );
        if options.trace.is_none() && options.profile.is_none() {
            options.profile = env::var_os("LOCALAPPDATA")
                .map(|root| PathBuf::from(root).join("MediaPlayer.GPUI"));
        }
        let compiled = Player::compiled_adapters();
        options.engines = Engine::ALL
            .into_iter()
            .filter(|engine| {
                compiled.contains(*engine) && engine.available(&options.runtime, &options.worker)
            })
            .collect();
        options.engine = if let Some(engine) = requested_engine {
            ensure!(
                options.engines.contains(&engine),
                "{} is unavailable in this package",
                engine.label()
            );
            engine
        } else {
            *options
                .engines
                .first()
                .context("No playback engine was found")?
        };
        options.pinned_engine = requested_engine;
        Ok(options)
    }

    pub(crate) fn record(&self, message: &str) {
        let Some(path) = &self.trace else { return };
        if let Ok(mut output) = OpenOptions::new().create(true).append(true).open(path) {
            let _ = writeln!(output, "{message}");
        }
    }
}

// Resolve the diagnostic destination even when a later argument is rejected.
// Stop at -- so file names can never redirect the startup journal.
pub(crate) fn startup_profile() -> Option<PathBuf> {
    let mut explicit = None;
    let mut trace = false;
    let mut args = env::args_os().skip(1);
    while let Some(flag) = args.next() {
        match flag.to_str() {
            Some("--") => break,
            Some("--profile-root") => {
                let path = PathBuf::from(args.next()?);
                if !path.is_absolute() || SourceKind::of(&path, false) != SourceKind::Local {
                    return None;
                }
                explicit = Some(path);
            }
            Some("--trace") => {
                trace = true;
                args.next();
            }
            Some(
                "--open" | "--dvd" | "--bluray" | "--runtime-root" | "--reference-assets"
                | "--worker" | "--test-window-title" | "--smoke-report" | "--backend",
            ) => {
                args.next();
            }
            _ => {}
        }
    }
    explicit.or_else(|| {
        if trace {
            None
        } else {
            env::var_os("LOCALAPPDATA").map(|p| PathBuf::from(p).join("MediaPlayer.GPUI"))
        }
    })
}

pub(crate) fn run() -> Result<()> {
    let options = Arc::new(Options::read().inspect_err(|_| {
        let profile = startup_profile();
        let journal = diagnostics::Journal::start(
            profile.as_deref(),
            option_env!("MEDIA_PLAYER_SOURCE_ID"),
        );
        journal.report(
            diagnostics::Severity::Error,
            "startup",
            "options_rejected",
            "run",
            "The player could not validate its launch arguments or required assets.",
            None,
        );
    })?);
    let journal = Rc::new(diagnostics::Journal::start(
        options.profile.as_deref(),
        option_env!("MEDIA_PLAYER_SOURCE_ID"),
    ));
    journal.install_panic_hook();
    let font = fs::read(options.assets.join("MediaPlayerIcons.ttf")).ok();
    let platform = Rc::new(WindowsPlatform::new(false).inspect_err(|_| {
        journal.report(
            diagnostics::Severity::Error,
            "startup",
            "windows_platform",
            "run",
            "The Windows UI platform failed to initialize.",
            None,
        );
    })?);
    let failed = Rc::new(std::cell::Cell::new(false));
    let failed_in_app = failed.clone();
    Application::with_platform(platform).run(move |cx| {
        cx.set_reduce_motion(Appearance::reduce_motion());
        let launch = (|| -> Result<()> {
            if font.is_none_or(|font| cx.text_system().add_fonts(vec![Cow::Owned(font)]).is_err()) {
                controls::use_system_icons();
                options.record("assets system-icons");
            }
            let bounds = Bounds::centered(None, size(px(1384.0), px(892.0)), cx);
            cx.open_window(
                WindowOptions {
                    titlebar: Some(TitlebarOptions {
                        title: Some(
                            options
                                .test_window_title
                                .clone()
                                .unwrap_or_else(|| "Media Player".into()),
                        ),
                        appears_transparent: true,
                        ..Default::default()
                    }),
                    window_bounds: Some(WindowBounds::Windowed(bounds)),
                    window_background: WindowBackgroundAppearance::Transparent,
                    // Leave room for a page between the title and transport.
                    // Mini player starts at 450 by 300 logical pixels.
                    window_min_size: Some(size(px(390.0), px(300.0))),
                    ..Default::default()
                },
                |window, cx| {
                    cx.new(|cx| MediaApp::new(options.clone(), journal.clone(), window, cx))
                },
            )?;
            cx.activate(true);
            Ok(())
        })();
        if launch.is_err() {
            journal.report(
                diagnostics::Severity::Error,
                "startup",
                "window_creation",
                "run",
                "The player could not create its main window.",
                None,
            );
            options.record("startup-error window_creation");
            failed_in_app.set(true);
            cx.quit();
        }
    });
    ensure!(!failed.get(), "Window creation failed");
    Ok(())
}

impl MediaApp {
    pub(crate) fn new(
        options: Arc<Options>,
        journal: Rc<diagnostics::Journal>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> Self {
        let hwnd = match HasWindowHandle::window_handle(window).map(|handle| handle.as_raw()) {
            Ok(RawWindowHandle::Win32(handle)) => handle.hwnd.get() as usize,
            _ => 0,
        };
        let (wake, wake_rx) = polling::wake_channel();
        let reports = bug_report::Reporter::new(hwnd, journal);
        let player = Player::new(hwnd, &options.runtime, &options.worker);
        if player.is_err() {
            reports.journal.report(
                diagnostics::Severity::Error,
                "playback",
                "controller_init",
                "MediaApp::new",
                "The native playback controller could not start.",
                None,
            );
        }
        if let (Ok(player), Some(path)) = (&player, &options.trace) {
            player.trace(path);
        }
        let backend_wake_active = if let Ok(player) = &player {
            let notifier = player.state_notifier();
            let wake_for_backend = wake.clone();
            std::thread::Builder::new()
                .name("Playback state wake".into())
                .spawn(move || {
                    let mut seen = notifier.sequence();
                    loop {
                        match notifier.wait_for_change(seen, None) {
                            crate::playback::WaitOutcome::Changed(next) => {
                                seen = next;
                                wake_for_backend.notify();
                            }
                            crate::playback::WaitOutcome::TimedOut(next) => {
                                seen = next;
                            }
                            crate::playback::WaitOutcome::Closed => break,
                        }
                    }
                })
                .is_ok()
        } else {
            false
        };
        let error = player
            .as_ref()
            .err()
            .map(|error| SharedString::from(error.to_string()));
        let focus = cx.focus_handle();
        window.focus(&focus, cx);
        cx.observe_window_activation(window, |view, window, cx| {
            if window.is_window_active() {
                view.chrome_activity = true;
                if window.focused(cx).is_none() && !view.picker_open {
                    window.focus(&view.focus, cx);
                }
                window.refresh();
                view.refresh_appearance(window, cx);
                view.options.record("owner-active 1");
            } else {
                view.overlay.cursor(view.hwnd, false, Instant::now());
                view.cancel_scrub(cx);
                view.play_pressed = false;
                view.finish_volume_drag(cx);
                view.menu_bar.alt_pending = false;
                view.menu_bar.hot_heading = None;
                view.dismiss_window_menu(window, cx);
                view.transport_windows.close(cx);
                view.options.record("owner-active 0");
            }
            view.wake.notify();
            cx.notify();
        })
        .detach();
        cx.observe_window_appearance(window, |view, window, cx| {
            view.refresh_appearance(window, cx);
        })
        .detach();
        let entity = cx.weak_entity();
        let mut maximized = window.is_maximized();
        cx.observe_window_bounds(window, move |view, window, cx| {
            let next = window.is_maximized();
            if std::mem::replace(&mut maximized, next) != next {
                view.dismiss_window_menu(window, cx);
            }
            view.wake.notify();
        })
        .detach();
        window.on_window_should_close(cx, move |_, cx| {
            entity
                .update(cx, |view, cx| view.request_close(cx))
                .unwrap_or(true)
        });
        // Event-driven wakeup loop (BUG-016 / R07): sleeps indefinitely at 0 Hz
        // when idle/paused/retired, waking immediately on WakeHandle::notify().
        cx.spawn_in(window, async move |view, cx| {
            loop {
                let plan = {
                    let Some(player) = view.upgrade() else { break };
                    cx.update(|window, cx| player.update(cx, |view, cx| view.tick(window, cx)))
                        .unwrap_or(polling::PollPlan::WaitUntil(Duration::from_millis(250)))
                };
                let keep_running = match plan {
                    polling::PollPlan::WaitIndefinitely => wake_rx.wait().await,
                    polling::PollPlan::WaitUntil(delay) => {
                        let timer = cx.background_executor().timer(delay);
                        wake_rx.wait_or(timer).await
                    }
                };
                if !keep_running {
                    break;
                }
            }
        })
        .detach();
        let recent = options
            .profile
            .as_ref()
            .map_or_else(Vec::new, |root| Player::recent_media(root, None));
        let appearance = Appearance::read(options.profile.as_deref(), window.appearance());
        let mut browser = Browser::default();
        browser.ready = options.profile.is_none();
        let history = options
            .profile
            .as_deref()
            .and_then(|root| library::remember_recent(root, None));
        browser.remember = history.unwrap_or(options.profile.is_none());
        let error = error.or_else(|| {
            (history.is_none() && options.profile.is_some()).then(|| {
                SharedString::from(
                    "Could not read the full profile. Saved history and queue are protected.",
                )
            })
        });
        let queue = options
            .profile
            .as_deref()
            .and_then(|root| library::list(root, Source::Queue))
            .unwrap_or_default();
        let fullscreen_probe = options
            .smoke_report
            .as_ref()
            .map(|_| FullscreenProbe::default());
        let mut view = Self {
            wake,
            backend_wake_active,
            engine: options.engine,
            pinned_engine: options.pinned_engine,
            opening_route: None,
            pending_open: None,
            profile_writer: profile::Writer::default(),
            subtitle_cursor: 0,
            route_work: RouteWork::default(),
            mpc_runtime_ready: false,
            report_folder_focus: cx.focus_handle(),
            reports,
            options,
            player: player.ok(),
            hwnd,
            state: PlaybackState::default(),
            error,
            current: None,
            disc: false,
            title: "".into(),
            recent,
            appearance,
            browser,
            page_animation: 0,
            navigation_motion: None,
            thumbnails: HashMap::new(),
            thumbnail_requests: ThumbnailRequests::default(),
            thumbnail_policy: thumbnail_cache::Policy::default(),
            queue: PlayQueue::new(queue),
            end_of_item: EndOfItem::default(),
            focus,
            title_focus: cx.focus_handle(),
            transport_focus: cx.focus_handle(),
            menu: None,
            show_menu_bar: true,
            menu_bar: menu_bar::BarState::new(cx),
            menu_parents: Vec::new(),
            transport_windows: Default::default(),
            menu_index: None,
            menu_generation: 0,
            menu_opened_at: Instant::now(),
            menu_session: 0,
            menu_focus: cx.focus_handle(),
            menu_return_focus: None,
            menu_anchors: Rc::default(),
            menu_scrolls: RefCell::default(),
            open_request: 0,
            import_cancel: None,
            poll_counts: (Instant::now(), 0, 0),
            format_trace: None,
            picker_open: false,
            menu_tracks: Vec::new(),
            pending_tracks: [None; 2],
            rendered_subtitle: "".into(),
            bitmap_subtitle: CaptionSlot::default(),
            subtitle_delay: None,
            audio_delay: None,
            pinned: false,
            volume_grab_offset: None,
            volume_request: None,
            thumb_motion: Default::default(),
            loop_markers: LoopMarkers::default(),
            bookmarks: Default::default(),
            entry: None,
            open_media: None,
            entry_focus: cx.focus_handle(),
            equalizer: None,
            equalizer_focus: cx.focus_handle(),
            properties: None,
            properties_focus: cx.focus_handle().tab_stop(true),
            confirmed_equalizer: None,
            library_query: String::new(),
            search_edit: search::SearchEdit::default(),
            search_focus: cx.focus_handle(),
            playlist_add_focus: cx.focus_handle().tab_stop(true),
            navigation: None,
            next_navigation: Instant::now(),
            page: Page::Home,
            now_playing: false,
            compact_restore: None,
            repeat: Repeat::Off,
            sidebar_open: false,
            closing: false,
            play_hovered: false,
            play_pressed: false,
            scrub: None,
            chrome: ChromeFrame::default(),
            overlay: overlay::Overlay::default(),
            chrome_activity: false,
            chrome_keyboard: false,
            chrome_geometry: None,
            chrome_protected_until: Instant::now(),
            chrome_trace: None,
            fullscreen_probe,
        };
        view.options
            .record(&format!("window {} hwnd {hwnd:x}", std::process::id()));
        view.refresh_libraries(cx);
        if !view.options.files.is_empty() {
            let paths = view.options.files.clone();
            if view.options.disc {
                view.open_source(paths[0].clone(), true, cx);
            } else {
                view.import_files(paths, false, cx);
            }
        }
        view
    }

    pub(crate) fn palette(&self) -> Palette {
        self.appearance.palette(self.now_playing)
    }

    pub(crate) fn drop_library_thumbnails(&mut self, cx: &mut Context<Self>) {
        self.thumbnail_requests.epoch = self.thumbnail_requests.epoch.wrapping_add(1);
        self.thumbnail_requests.visible.clear();
        for stale in self.thumbnail_policy.leave_library() {
            if let Some(Some(image)) = self.thumbnails.remove(&stale) {
                cx.drop_image(image, None);
            }
        }
    }

    pub(crate) fn queue_thumbnails(&mut self, cx: &mut Context<Self>) {
        self.trace_thumbnails();
        self.thumbnail_requests.epoch = self.thumbnail_requests.epoch.wrapping_add(1);
        self.thumbnail_requests.visible.clear();
        let items = self.browser.data.music.iter().chain(&self.browser.data.videos);
        for stale in self
            .thumbnail_policy
            .refresh(items.map(|i| (i.path.as_path(), i.modified)))
        {
            if let Some(Some(image)) = self.thumbnails.remove(&stale) {
                cx.drop_image(image, None);
            }
        }
    }

    pub(crate) fn trace_thumbnails(&self) {
        if self.options.trace.is_some() {
            self.options.record(&format!(
                "library-thumbnails started={} stale={} {}",
                self.thumbnail_requests.started,
                self.thumbnail_requests.stale,
                self.thumbnail_policy.trace()
            ));
        }
    }

    pub(crate) fn request_thumbnails(&mut self, paths: Vec<PathBuf>, cx: &mut Context<Self>) {
        if self.closing || self.now_playing {
            return;
        }
        let requests = &mut self.thumbnail_requests;
        requests.visible = paths;
        requests.visible.truncate(ThumbnailRequests::MAX_VISIBLE);
        for expired in self.thumbnail_policy.touch(&requests.visible, Instant::now()) {
            self.thumbnails.remove(&expired);
        }
        if requests.deferred || requests.next(&self.thumbnails).is_none() {
            return;
        }
        requests.deferred = true;
        let weak = cx.weak_entity();
        cx.defer(move |cx| {
            let _ = weak.update(cx, |view, cx| {
                view.thumbnail_requests.deferred = false;
                view.load_visible_thumbnails(cx);
            });
        });
    }

    fn load_visible_thumbnails(&mut self, cx: &mut Context<Self>) {
        while !self.closing && !self.now_playing {
            let Some(path) = self.thumbnail_requests.next(&self.thumbnails).cloned() else {
                break;
            };
            let epoch = self.thumbnail_requests.epoch;
            self.thumbnail_requests.started = self.thumbnail_requests.started.saturating_add(1);
            self.thumbnail_policy.record_shell_fetch();
            self.thumbnail_requests.active.push((epoch, path.clone()));
            cx.spawn(async move |view, cx| {
                let (path, image, bytes, revision) = cx
                    .background_executor()
                    .spawn(async move {
                        let revision = fs::metadata(&path).and_then(|m| m.modified()).ok();
                        let (image, bytes) = crate::playback::thumbnail(&path).unzip();
                        (path, image, bytes.unwrap_or_default(), revision)
                    })
                    .await;
                let _ = view.update(cx, |view, cx| {
                    let wanted = view.thumbnail_requests.complete(epoch, &path);
                    if !wanted {
                        view.thumbnail_policy.record_stale_rejection();
                    }
                    if wanted && !view.closing && !view.now_playing {
                        for old in view.thumbnail_policy.insert(
                            &path,
                            bytes,
                            revision,
                            &view.thumbnail_requests.visible,
                            Instant::now(),
                            ThumbnailRequests::MAX_CACHED,
                        ) {
                            if let Some(Some(image)) = view.thumbnails.remove(&old) {
                                cx.drop_image(image, None);
                            }
                        }
                        let ready = image.is_some();
                        view.thumbnails.insert(path, image);
                        if ready {
                            cx.notify();
                        }
                    }
                    view.load_visible_thumbnails(cx);
                });
            })
            .detach();
        }
    }

    pub(crate) fn playback_viewport(
        &self,
        window: &Window,
        layout: &TransportLayout,
    ) -> VideoViewport {
        if !self.mini_player(window.is_fullscreen()) {
            return VideoViewport::FULL_CLIENT;
        }
        let scale = window.scale_factor();
        let title = if layout.shows(TransportLayout::TITLE) {
            TITLE_HEIGHT
        } else {
            0.0
        };
        VideoViewport::Window {
            title_height: (title * scale).round(),
            transport_height: (layout.footer_height as f32 * scale).round(),
        }
    }

    pub(crate) fn publish_picture(&self, window: &Window, layout: &TransportLayout) {
        let state = &self.state;
        let available = self.now_playing || layout.shows(TransportLayout::ARTWORK);
        let plane = state
            .video_source()
            .filter(|_| available && !self.closing)
            .map(|source| {
                let scale = window.scale_factor();
                let viewport = if self.now_playing {
                    self.playback_viewport(window, layout)
                } else {
                    VideoViewport::Rect {
                        x: 5.0 * scale,
                        y: (f32::from(window.viewport_size().height)
                            - layout.bottom_inset as f32
                            - 77.0)
                            * scale,
                        width: layout.artwork_width as f32 * scale,
                        height: 72.0 * scale,
                    }
                };
                VideoPlane {
                    handle: source.handle,
                    generation: source.generation,
                    source_width: source.width,
                    source_height: source.height,
                    viewport,
                }
            });
        let hdr_video = plane.is_some() && self.now_playing && self.route_work.is_hdr_video();
        let scene = if self.now_playing {
            VideoScene::playback(plane)
        } else {
            VideoScene::library(plane, self.palette().light)
        };
        let radius = if window.is_fullscreen() || window.is_maximized() {
            0.0
        } else {
            24.0 * window.scale_factor()
        };
        set_video_scene(
            self.hwnd,
            Some(scene.with_corner_radius(radius).with_hdr_video(hdr_video)),
        );
    }
}

impl Render for MediaApp {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        self.reports.view_built();
        let viewport = window.viewport_size();
        let width = f32::from(viewport.width);
        let height = f32::from(viewport.height);
        let layout = self.transport_layout(window);
        self.update_chrome(window, &layout, cx);
        self.publish_picture(window, &layout);
        if self.menu_anchor().is_some_and(transport_flyout::is_root)
            || !self.transport_windows.is_empty()
        {
            cx.defer_in(window, |view, window, cx| {
                view.sync_transport_windows(window, cx)
            });
        }
        self.thumbnail_requests.visible.clear();
        self.sync_library_cache(cx);
        if !self.now_playing && self.page == Page::Home && !self.recent.is_empty() {
            let paths = self
                .recent
                .iter()
                .filter(|path| {
                    self.library_query.is_empty()
                        || media_title(path)
                            .to_lowercase()
                            .contains(&self.library_query)
                })
                .take(30)
                .cloned()
                .collect();
            self.request_thumbnails(paths, cx);
        }
        controls::player(self, &layout, width, height, window, cx)
    }
}

impl Drop for MediaApp {
    fn drop(&mut self) {
        if let Some(player) = &self.player {
            player.wake_waiters();
        }
        self.wake.close();
        self.overlay.cursor(self.hwnd, false, Instant::now());
        set_video_scene(self.hwnd, None);
    }
}

#[cfg(test)]
mod thumbnail_request_tests {
    use super::*;

    #[test]
    fn scrolled_rows_replace_pending_requests_and_reject_old_completions() {
        let old = PathBuf::from("old");
        let new = PathBuf::from("new");
        let mut requests = ThumbnailRequests::default();
        let mut cache = HashMap::new();
        cache.insert(PathBuf::from("known-missing"), None::<()>);
        requests.visible = vec![old.clone(), PathBuf::from("known-missing")];
        assert_eq!(requests.next(&cache), Some(&old));
        requests.active.push((0, old.clone()));
        assert_eq!(requests.next(&cache), None);
        requests.visible = vec![new.clone()];
        assert_eq!(requests.next(&cache), Some(&new));
        requests.active.push((0, new.clone()));
        assert_eq!(requests.next(&cache), None);
        assert!(!requests.complete(0, &old));
        assert!(requests.complete(0, &new));
        assert!(!requests.complete(0, &new));
        assert_eq!(requests.stale, 1);
        assert!(requests.active.is_empty());
    }

    #[test]
    fn rescan_blocks_duplicate_calls_and_rejects_results_for_the_same_path() {
        let path = PathBuf::from("same.mp4");
        let cache = HashMap::<PathBuf, ()>::new();
        let mut requests = ThumbnailRequests {
            visible: vec![path.clone(), path.clone()],
            active: vec![(0, path.clone())],
            epoch: 1,
            ..Default::default()
        };
        assert_eq!(requests.next(&cache), None);
        assert!(!requests.complete(0, &path));
        assert_eq!(requests.next(&cache), Some(&path));
    }
}

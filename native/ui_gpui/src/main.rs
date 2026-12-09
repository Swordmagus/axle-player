#![windows_subsystem = "windows"]

mod appearance;
mod browser;
mod bug_report;
mod controls;
mod diagnostics;
mod dialogs;
mod library_ui;
mod menu_bar;
mod navigation;
mod playback;
mod search;
mod source_route;
mod timeline_scrub;
mod transport_flyout;

use std::{
    borrow::Cow,
    cell::RefCell,
    collections::HashMap,
    env,
    fs::{self, OpenOptions},
    io::Write,
    path::{Path, PathBuf},
    rc::Rc,
    sync::Arc,
    time::{Duration, Instant},
};

use anyhow::{Context as _, Result, bail, ensure};
use appearance::{Appearance, CaptionStyle, Palette, Theme};
use browser::{Browser, LibraryCard, PlaylistAction, PlaylistRow, SettingsSection};
use gpui::{
    Application, Bounds, Context, FocusHandle, KeyDownEvent, PathPromptOptions, Pixels,
    Render, RenderImage, ScrollHandle, SharedString, TitlebarOptions, Window,
    WindowBackgroundAppearance, WindowBounds, WindowOptions, prelude::*, px, size,
};
use gpui_windows::{VideoPlane, VideoScene, VideoViewport, WindowsPlatform, set_video_scene};
use media_player_client::library::{self, Sort, Source};
use media_player_client::queue::{EndOfItem, PlayQueue, Repeat, Step};
use media_player_client::routing::{self, Route, SourceKind};
use raw_window_handle::{HasWindowHandle, RawWindowHandle};

use playback::{
    Action, Capability, CaptionPicture, ChromeFrame, DelayTarget, DiscAction, Engine,
    EqualizerConfig, LoopAction, LoopMarkers, Navigation, NavigationKind, PlaybackState, Player,
    Track, TransportLayout,
};
use source_route::{OpenQueue, RouteWork};

const ICON_FAMILY: &str = "Media Player Fluent Icons";
const TITLE_HEIGHT: f32 = 32.0;

#[derive(Clone)]
struct Options {
    assets: PathBuf,
    runtime: PathBuf,
    worker: PathBuf,
    files: Vec<PathBuf>,
    disc: bool,
    engine: Engine,
    pinned_engine: Option<Engine>,
    engines: Vec<Engine>,
    trace: Option<PathBuf>,
    profile: Option<PathBuf>,
    smoke_report: Option<PathBuf>,
    test_window_title: Option<SharedString>,
}

impl Options {
    fn read() -> Result<Self> {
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
        };
        let mut requested_engine = None;
        let mut chrome_smoke = false;
        let mut args = env::args_os().skip(1);
        while let Some(arg) = args.next() {
            let mut value = || {
                args.next()
                    .with_context(|| format!("Missing value for {}", arg.to_string_lossy()))
            };
            match arg.to_str() {
                Some("--open" | "--dvd") => {
                    options.files.push(value()?.into());
                    options.disc |= arg == "--dvd";
                }
                Some("--") => {
                    options.files.extend(args.map(PathBuf::from));
                    break;
                }
                Some("--runtime-root") => options.runtime = value()?.into(),
                Some("--reference-assets") => options.assets = value()?.into(),
                Some("--worker") => options.worker = value()?.into(),
                Some("--trace") => options.trace = Some(value()?.into()),
                Some("--profile-root") => options.profile = Some(value()?.into()),
                Some("--test-window-title") => {
                    options.test_window_title =
                        Some(value()?.to_string_lossy().into_owned().into());
                }
                Some("--ui-chrome-smoke") => chrome_smoke = true,
                Some("--smoke-report") => options.smoke_report = Some(value()?.into()),
                Some("--backend") => {
                    let name = value()?;
                    requested_engine = if name == "auto" { None } else {
                        Some(name.to_str().and_then(Engine::from_cli)
                            .context("Choose auto, vlc, mpc-native or mpc")?)
                    };
                }
                Some(flag) if flag.starts_with('-') => bail!("Unknown option {flag}"),
                _ => options.files.push(arg.into()),
            }
        }
        ensure!(
            !options.disc || options.files.len() == 1,
            "Open a DVD folder on its own"
        );
        ensure!(
            options.assets.join("MediaPlayerAppList.png").is_file(),
            "The original app icon is missing"
        );
        ensure!(
            chrome_smoke == options.smoke_report.is_some(),
            "Supply --ui-chrome-smoke together with --smoke-report"
        );
        if options.trace.is_none() && options.profile.is_none() {
            options.profile = env::var_os("LOCALAPPDATA")
                .map(|root| PathBuf::from(root).join("MediaPlayer.GPUI"));
        }
        options.engines = Engine::ALL
            .into_iter()
            .filter(|engine| engine.available(&options.runtime, &options.worker))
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

    fn record(&self, message: &str) {
        let Some(path) = &self.trace else { return };
        if let Ok(mut output) = OpenOptions::new().create(true).append(true).open(path) {
            let _ = writeln!(output, "{message}");
        }
    }
}

fn run() -> Result<()> {
    let options = Arc::new(Options::read().inspect_err(|_| {
        let profile = env::var_os("LOCALAPPDATA").map(|p| PathBuf::from(p).join("MediaPlayer.GPUI"));
        let journal = diagnostics::Journal::start(profile.as_deref(), option_env!("MEDIA_PLAYER_SOURCE_ID"));
        journal.report(diagnostics::Severity::Error, "startup", "options_rejected", "run",
            "The player could not validate its launch arguments or required assets.", None, None);
    })?);
    let journal = Rc::new(diagnostics::Journal::start(options.profile.as_deref(), option_env!("MEDIA_PLAYER_SOURCE_ID")));
    journal.install_panic_hook();
    let font = fs::read(options.assets.join("MediaPlayerIcons.ttf"))
        .inspect_err(|error| {
            journal.report(diagnostics::Severity::Error, "startup", "icon_font", "run",
                "The player could not read its icon font.", Some("OS error"), error.raw_os_error().map(i64::from));
        })
        .context("Could not read the original Media Player icon font")?;
    let platform = Rc::new(WindowsPlatform::new(false).inspect_err(|_| {
        journal.report(diagnostics::Severity::Error, "startup", "windows_platform", "run",
            "The Windows UI platform failed to initialize.", None, None);
    })?);
    Application::with_platform(platform).run(move |cx| {
        cx.set_reduce_motion(Appearance::reduce_motion());
        let launch = (|| -> Result<()> {
            cx.text_system().add_fonts(vec![Cow::Owned(font)])?;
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
                |window, cx| cx.new(|cx| MediaApp::new(options.clone(), journal.clone(), window, cx)),
            )?;
            cx.activate(true);
            Ok(())
        })();
        if let Err(error) = launch {
            journal.report(diagnostics::Severity::Error, "startup", "window_creation", "run",
                "The player could not create its main window.", None, None);
            options.record(&format!("startup-error {error:#}"));
            let _ = write_startup_error(&error);
            cx.quit();
        }
    });
    Ok(())
}

fn write_startup_error(error: &anyhow::Error) -> Result<()> {
    let exe = env::current_exe()?;
    fs::write(exe.with_extension("error.log"), format!("{error:#}\n"))?;
    Ok(())
}

fn main() {
    if let Err(error) = run() {
        let _ = write_startup_error(&error);
        std::process::exit(1);
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
enum Page {
    #[default]
    Home,
    Music,
    Videos,
    Queue,
    Playlists,
    Settings,
}

impl Page {
    fn title(self) -> &'static str {
        match self {
            Self::Home => "Home",
            Self::Music => "Music library",
            Self::Videos => "Video library",
            Self::Queue => "Play queue",
            Self::Playlists => "Playlists",
            Self::Settings => "Settings",
        }
    }

    fn heading(self) -> &'static str {
        match self {
            Self::Music => "Music",
            Self::Videos => "Video",
            _ => self.title(),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
enum Menu {
    Media,
    Playback,
    Audio,
    Video,
    Subtitle,
    Tools,
    View,
    Open,
    Overflow,
    TitleOverflow,
    Volume,
    Languages,
    TransportAdvanced,
    OriginalTools,
    Speed,
    Engine,
    AudioTracks,
    SubtitleTracks,
    SubtitleStyles,
    SubtitleTiming,
    AudioTiming,
    Recent,
    Bookmarks,
    AbRepeat,
    Advanced,
    VideoTracks,
    DiscTitles,
    Chapters,
    Disc,
    LibrarySort,
    LibraryFolders,
    LibraryAddTo,
    LibraryCard(LibraryCard),
    Playlist(PlaylistRow),
}

impl Menu {
    fn in_titlebar(self) -> bool {
        menu_bar::heading(self).is_some()
    }
}

#[derive(Clone, Copy)]
struct MenuParent {
    menu: Menu,
    row: usize,
    generation: u64,
    opened_at: Instant,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Picker {
    Files,
    Folder,
    Subtitle,
    Dvd,
    LibraryMusic,
    LibraryVideo,
    PlaylistFiles,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum EntryKind {
    Network,
    Time,
    Playlist,
    Delay(DelayTarget),
}

struct Entry {
    kind: EntryKind,
    generation: u64,
    text: String,
    caret: usize,
    selected: bool,
    error: bool,
}

struct EqualizerPanel {
    generation: u64,
    settings: EqualizerConfig,
    advanced: bool,
    linked: bool,
    preset_open: bool,
    drag_lane: Option<usize>,
    pending: bool,
    error: bool,
}

impl EqualizerPanel {
    fn band_limit(&self) -> i32 {
        if self.advanced || self.settings.bands.iter().any(|gain| gain.abs() > 12) {
            20
        } else {
            12
        }
    }

    fn set_gain(&mut self, lane: usize, gain: i32) {
        if lane == 0 {
            self.settings.preamp = gain.clamp(-20, 20);
            return;
        }
        let limit = self.band_limit();
        let bands = &mut self.settings.bands;
        let band = lane - 1;
        let gain = gain.clamp(-limit, limit);
        let delta = gain - bands[band];
        bands[band] = gain;
        if self.linked && delta != 0 {
            let offset = (delta as f32 * 0.5).round() as i32;
            for neighbor in [band.checked_sub(1), Some(band + 1)].into_iter().flatten() {
                if let Some(value) = bands.get_mut(neighbor) {
                    *value = (*value + offset).clamp(-limit, limit);
                }
            }
        }
    }
}

#[derive(Default)]
struct FullscreenProbe {
    original: Option<gpui::Size<Pixels>>,
    next: Option<Instant>,
    toggles: usize,
    observations: Vec<String>,
}

#[derive(Clone, Copy)]
enum Command {
    ToggleMenu(Menu),
    ToggleMenuBar,
    Submenu(Menu),
    MenuItem(Menu, usize, u64),
    MenuHeading,
    SelectTrack(u64, Action, i32),
    CaptionStyle(CaptionStyle),
    BackMenu,
    OpenFiles,
    OpenFolder,
    OpenDvd,
    OpenNetwork,
    OpenRecent(usize),
    SavePlaylist,
    LaunchOriginalTool(transport_flyout::Tool),
    CastUnavailable,
    GoTo,
    SubmitEntry,
    CancelEntry,
    SubtitleFile,
    SaveSnapshot,
    Properties,
    BugReports,
    OpenReportFolder,
    CloseProperties,
    PlayPause,
    Native(Action, f64),
    VolumeDelta(i32),
    Previous,
    Next,
    Shuffle,
    Repeat,
    Page(Page),
    TogglePlaying,
    ShowPlaying,
    Fullscreen,
    Mini,
    Engine(Option<Engine>),
    Navigate(NavigationKind, i32),
    EnterDelay(DelayTarget),
    TimingDelay(DelayTarget, i32),
    Loop(LoopAction),
    AddBookmark,
    SeekBookmark(f64),
    ClearBookmarks,
    ToggleSidebar,
    Search,
    ClearSearch,
    Theme(Theme),
    Accent(bool),
    SettingsSection(SettingsSection),
    RefreshLibraries,
    RememberRecent,
    LibraryFolder(bool),
    RemoveLibraryFolder(bool, usize),
    LibrarySort(Sort),
    VideoFolders(bool),
    ShowFolder(Option<usize>),
    BrowseVideoFolder(usize),
    UpVideoFolder,
    ToggleSelected(LibraryCard),
    SelectAllVisible,
    ClearSelection,
    PlayLibrary(bool),
    LibraryProperties,
    QueueSelection(bool),
    AddSelectionToPlaylist(PlaylistRow),
    ClearQueue,
    PlayQueueItem(usize),
    CreatePlaylist(bool),
    Playlist(PlaylistRow, PlaylistAction),
    PlayLibraryCard(LibraryCard),
    QueueLibraryCard(LibraryCard, bool),
    Equalizer,
    EqToggle,
    EqGain(usize, i32),
    EqLink,
    EqAdvanced,
    EqPreset,
    EqReset,
    EqApply,
    EqClose,
    Pin,
    Close,
}

#[derive(Default)]
struct ThumbnailRequests {
    visible: Vec<PathBuf>,
    active: Vec<(u64, PathBuf)>,
    epoch: u64,
    deferred: bool,
}

impl ThumbnailRequests {
    const MAX_VISIBLE: usize = 96;
    const MAX_CACHED: usize = 128;

    fn next<'a, V>(&'a self, cache: &HashMap<PathBuf, V>) -> Option<&'a PathBuf> {
        if self.active.len() >= 2 {
            return None;
        }
        self.visible.iter().find(|path| {
            !cache.contains_key(*path) && !self.active.iter().any(|(_, active)| active == *path)
        })
    }

    fn complete(&mut self, epoch: u64, path: &Path) -> bool {
        self.active
            .retain(|(generation, active)| *generation != epoch || active != path);
        self.epoch == epoch && self.visible.iter().any(|wanted| wanted == path)
    }
}

struct VolumeRequest {
    percent: i32,
    generation: u64,
    deadline: Instant,
}

impl VolumeRequest {
    // An asynchronous backend may report the preceding volume during a drag.
    // After release, a missing acknowledgement yields to the actual backend.
    const ACK_TIMEOUT: Duration = Duration::from_secs(1);
}

struct MediaApp {
    reports: bug_report::Reporter,
    report_folder_focus: FocusHandle,
    options: Arc<Options>,
    player: Option<Player>,
    hwnd: usize,
    state: PlaybackState,
    error: Option<SharedString>,
    engine: Engine,
    pinned_engine: Option<Engine>,
    opening_route: Option<(u64, Route)>,
    route_work: RouteWork,
    mpc_runtime_ready: bool,
    current: Option<PathBuf>,
    disc: bool,
    title: SharedString,
    recent: Vec<PathBuf>,
    appearance: Appearance,
    browser: Browser,
    page_animation: u64,
    navigation_motion: Option<navigation::Motion>,
    thumbnails: HashMap<PathBuf, Option<Arc<RenderImage>>>,
    thumbnail_requests: ThumbnailRequests,
    queue: PlayQueue,
    end_of_item: EndOfItem,
    focus: FocusHandle,
    title_focus: FocusHandle,
    transport_focus: FocusHandle,
    menu: Option<Menu>,
    show_menu_bar: bool,
    menu_bar: menu_bar::BarState,
    menu_parents: Vec<MenuParent>,
    transport_windows: transport_flyout::Windows,
    menu_index: Option<usize>,
    menu_generation: u64,
    menu_opened_at: Instant,
    menu_session: u64,
    menu_focus: FocusHandle,
    menu_return_focus: Option<FocusHandle>,
    menu_anchors: Rc<RefCell<HashMap<Menu, (gpui::Size<Pixels>, Bounds<Pixels>)>>>,
    menu_scrolls: RefCell<HashMap<Menu, ScrollHandle>>,
    open_request: u64,
    picker_open: bool,
    menu_tracks: Vec<(bool, Track)>,
    pending_tracks: [Option<transport_flyout::TrackChange>; 2],
    rendered_subtitle: SharedString,
    bitmap_subtitle: Option<CaptionPicture>,
    subtitle_delay: Option<i32>,
    audio_delay: Option<i32>,
    pinned: bool,
    volume_grab_offset: Option<f32>,
    volume_request: Option<VolumeRequest>,
    thumb_motion: [controls::ThumbMotion; 2],
    loop_markers: LoopMarkers,
    bookmarks: std::collections::HashMap<PathBuf, Vec<f64>>,
    entry: Option<Entry>,
    entry_focus: FocusHandle,
    equalizer: Option<EqualizerPanel>,
    equalizer_focus: FocusHandle,
    properties: Option<dialogs::Properties>,
    properties_focus: FocusHandle,
    confirmed_equalizer: Option<(u64, EqualizerConfig)>,
    library_query: String,
    search_edit: search::SearchEdit,
    search_focus: FocusHandle,
    playlist_add_focus: FocusHandle,
    navigation: Option<Navigation>,
    next_navigation: Instant,
    page: Page,
    now_playing: bool,
    compact_restore: Option<gpui::Size<Pixels>>,
    repeat: Repeat,
    sidebar_open: bool,
    closing: bool,
    play_hovered: bool,
    play_pressed: bool,
    scrub: Option<timeline_scrub::Scrub>,
    chrome: ChromeFrame,
    chrome_activity: bool,
    chrome_keyboard: bool,
    chrome_geometry: Option<(gpui::Size<Pixels>, bool)>,
    chrome_protected_until: Instant,
    chrome_trace: Option<(bool, bool, bool, bool, bool)>,
    fullscreen_probe: Option<FullscreenProbe>,
}

impl MediaApp {
    fn new(options: Arc<Options>, journal: Rc<diagnostics::Journal>, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let hwnd = match HasWindowHandle::window_handle(window).map(|handle| handle.as_raw()) {
            Ok(RawWindowHandle::Win32(handle)) => handle.hwnd.get() as usize,
            _ => 0,
        };
        let reports = bug_report::Reporter::new(hwnd, journal);
        let player = Player::new(hwnd, &options.runtime, &options.worker);
        if player.is_err() {
            reports.journal.report(diagnostics::Severity::Error, "playback", "controller_init",
                "MediaApp::new", "The native playback controller could not start.", None, None);
        }
        if let (Ok(player), Some(path)) = (&player, &options.trace) {
            player.trace(path);
        }
        let error = player
            .as_ref()
            .err()
            .map(|error| SharedString::from(error.to_string()));
        let focus = cx.focus_handle();
        window.focus(&focus, cx);
        cx.observe_window_activation(window, |view, window, cx| {
            if window.is_window_active() {
                view.chrome_activity = true;
                view.options.record("owner-active 1");
            } else {
                // The release can go to the new foreground window.
                view.cancel_scrub(cx);
                view.play_pressed = false;
                view.finish_volume_drag(cx);
                view.menu_bar.alt_pending = false;
                view.menu_bar.hot_heading = None;
                view.dismiss_window_menu(window, cx);
                view.transport_windows.close(cx);
                view.options.record("owner-active 0");
            }
            cx.notify();
        })
        .detach();
        cx.observe_window_appearance(window, |view, window, cx| {
            let previous = view.appearance;
            view.appearance.update_system(window.appearance());
            if previous != view.appearance {
                // Owned menu panes render this same palette in separate windows.
                cx.refresh_windows();
            }
        })
        .detach();
        let entity = cx.weak_entity();
        let mut maximized = window.is_maximized();
        cx.observe_window_bounds(window, move |view, window, cx| {
            // Also cover Windows snap and system-menu maximize/restore.
            let next = window.is_maximized();
            if std::mem::replace(&mut maximized, next) != next {
                view.dismiss_window_menu(window, cx);
            }
        })
        .detach();
        window.on_window_should_close(cx, move |_, cx| {
            entity
                .update(cx, |view, cx| view.request_close(cx))
                .unwrap_or(true)
        });
        cx.spawn_in(window, async move |view, cx| {
            loop {
                // A native menu also renders this entity. Poll through the
                // original player window even after the menu has been closed.
                let delay = {
                    let Some(player) = view.upgrade() else { break };
                    cx.update(|window, cx| player.update(cx, |view, cx| view.tick(window, cx)))
                        .unwrap_or(Duration::from_millis(33))
                };
                cx.background_executor().timer(delay).await;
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
        browser.remember = options
            .profile
            .as_deref()
            .and_then(|root| library::remember_recent(root, None))
            .unwrap_or(true);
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
            engine: options.engine,
            pinned_engine: options.pinned_engine,
            opening_route: None,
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
            picker_open: false,
            menu_tracks: Vec::new(),
            pending_tracks: [None; 2],
            rendered_subtitle: "".into(),
            bitmap_subtitle: None,
            subtitle_delay: None,
            audio_delay: None,
            pinned: false,
            volume_grab_offset: None,
            volume_request: None,
            thumb_motion: Default::default(),
            loop_markers: LoopMarkers::default(),
            bookmarks: Default::default(),
            entry: None,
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
                view.open(paths, cx);
            }
        }
        view
    }

    fn request_close(&mut self, cx: &mut Context<Self>) -> bool {
        self.route_work.cancel();
        self.opening_route = None;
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
            cx.notify();
        }
        false
    }

    fn tick(&mut self, window: &mut Window, cx: &mut Context<Self>) -> Duration {
        self.check_reports(window, cx);
        if self.scrub.as_ref().is_some_and(|scrub| scrub.held) && !controls::owns_mouse_capture(self.hwnd) {
            self.cancel_scrub(cx);
        }
        if self.volume_grab_offset.is_some() && !controls::owns_mouse_capture(self.hwnd) {
            self.finish_volume_drag(cx);
        }
        if !self.transport_windows.is_empty() && self.transport_windows.lost_activation(self.hwnd as isize) {
            self.dismiss_menu();
            self.transport_windows.close(cx);
            self.sync_menu_focus(window, cx);
            cx.notify();
        }
        let Some(player) = &self.player else {
            return Duration::from_millis(250);
        };
        if let Some(state) = player.poll() {
            if self.observe_opening_route(&state, cx) {
                return Duration::from_millis(16);
            }
            let player = self.player.as_ref().expect("polled player is still owned");
            if self.volume_request.as_ref().is_some_and(|request| {
                request.generation != state.generation || (self.volume_grab_offset.is_none() &&
                    (request.percent == state.volume || Instant::now() >= request.deadline))
            }) {
                self.volume_request = None;
                cx.notify();
            }
            if self.closing && state.retired() {
                window.remove_window();
                return Duration::from_millis(250);
            }
            if self.state != state {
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
                if self.opening_route.is_none() && let Some(error) = state.error() {
                    self.error = Some(self.reports.ui_error("playback", "MediaApp::tick", "The active engine reported a playback error.", error.into()));
                }
                self.state = state;
                if show_progress {
                    cx.notify();
                }
            }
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
                let current: SharedString = player.subtitle().into();
                if current != self.rendered_subtitle {
                    self.rendered_subtitle = current;
                    cx.notify();
                }
                let serial = self
                    .bitmap_subtitle
                    .as_ref()
                    .map_or(0, |picture| picture.serial);
                if let Some(updated) = player.bitmap_subtitle(serial) {
                    self.bitmap_subtitle = updated.map(CaptionPicture::from_native);
                    cx.notify();
                }
            }
            if let Some(scrub) = self.scrub.as_mut() {
                if scrub.generation != self.state.generation || self.closing || self.state.retired()
                    || (!self.state.opening() && !self.state.ready()) {
                    self.scrub = None;
                    cx.notify();
                } else if self.state.can_seek() {
                    if scrub.held {
                        let generation = scrub.generation;
                        scrub.preview(Instant::now(), |target, settled| {
                            if settled { player.refine_scrub(generation, target) }
                            else { player.scrub(generation, target, false) }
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
            let held = self.loop_markers.active()
                || self.scrub.is_some()
                || self.route_work.waiting()
                || self.picker_open
                || self.closing;
            if self.end_of_item.observe(
                self.state.generation,
                self.state.ready(),
                self.state.ended(),
                held,
            ) {
                self.record_slot("queue-eof");
                self.select_adjacent(Step::End, cx);
            }
        }
        if self.menu_session != self.state.generation
            && (self.menu_anchor().is_some_and(transport_flyout::is_root) || self.menu.is_some_and(|menu| {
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
        self.refresh_track_acknowledgements(cx);
        self.advance_fullscreen_probe(window, cx);
        let layout = self.transport_layout(window);
        if self.update_chrome(window, &layout, cx) {
            cx.notify();
        }
        let interval = if self.chrome.animating() {
            12
        } else if self.closing || self.current.is_some() {
            33
        } else {
            200
        };
        Duration::from_millis(interval)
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

    fn open(&mut self, paths: Vec<PathBuf>, cx: &mut Context<Self>) {
        if let Err(message) = PlayQueue::check_size(paths.len()) {
            self.route_work.cancel();
            self.error = Some(self.reports.ui_error("library", "MediaApp::open", "The requested play queue was rejected.", message.into()));
            cx.notify();
            return;
        }
        if let Some(path) = paths.first().cloned() {
            self.request_open(path, false, OpenQueue::Replace(paths), cx);
        }
    }

    fn open_path(&mut self, path: PathBuf, cx: &mut Context<Self>) {
        if let Some(slot) = self.queue.iter().position(|item| item == &path) {
            self.open_slot(slot, cx);
        } else {
            self.open(vec![path], cx);
        }
    }

    fn open_slot(&mut self, slot: usize, cx: &mut Context<Self>) {
        if let Some(path) = self.queue.get(slot).cloned() {
            self.request_open(path, false, OpenQueue::Select(slot), cx);
        }
    }

    fn record_slot(&self, event: &str) {
        if self.options.trace.is_some()
            && let Some(slot) = self.queue.selected()
        {
            self.options.record(&format!("{event} {slot}"));
        }
    }

    fn palette(&self) -> Palette {
        self.appearance.palette(self.now_playing)
    }

    // Called after the browser publishes a new scan. In-flight Windows thumbnail
    // calls cannot be interrupted, so retain their slots until they finish.
    fn queue_thumbnails(&mut self, cx: &mut Context<Self>) {
        self.thumbnail_requests.epoch = self.thumbnail_requests.epoch.wrapping_add(1);
        self.thumbnail_requests.visible.clear();
        for image in self.thumbnails.drain().filter_map(|(_, image)| image) {
            cx.drop_image(image, None);
        }
    }

    fn request_thumbnails(&mut self, paths: Vec<PathBuf>, cx: &mut Context<Self>) {
        if self.closing || self.now_playing {
            return;
        }
        let requests = &mut self.thumbnail_requests;
        requests.visible = paths;
        requests.visible.truncate(ThumbnailRequests::MAX_VISIBLE);
        if requests.deferred || requests.next(&self.thumbnails).is_none() {
            return;
        }
        requests.deferred = true;
        let weak = cx.weak_entity();
        // uniform_list may first measure an offscreen row. Start work after
        // painting, once the actual visible range has replaced that request.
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
            self.thumbnail_requests.active.push((epoch, path.clone()));
            cx.spawn(async move |view, cx| {
                let (path, image) = cx
                    .background_executor()
                    .spawn(async move {
                        let image = playback::thumbnail(&path);
                        (path, image)
                    })
                    .await;
                let _ = view.update(cx, |view, cx| {
                    let wanted = view.thumbnail_requests.complete(epoch, &path);
                    if wanted && !view.closing && !view.now_playing {
                        if view.thumbnails.len() >= ThumbnailRequests::MAX_CACHED {
                            let old = view
                                .thumbnails
                                .keys()
                                .find(|key| !view.thumbnail_requests.visible.contains(key))
                                .cloned();
                            if let Some(old) = old
                                && let Some(Some(image)) = view.thumbnails.remove(&old)
                            {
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

    fn route_for(&self, source: SourceKind) -> Option<Route> {
        routing::select(source, self.pinned_engine, &self.options.engines)
    }

    fn current_source(&self) -> SourceKind {
        self.current.as_deref().map_or(SourceKind::Local, |p| SourceKind::of(p, self.disc))
    }

    fn start_route(&mut self, path: &Path, disc: bool, route: Route) -> bool {
        let Some(player) = &self.player else { return false };
        let before = player.poll().map(|state| state.generation);
        let source = SourceKind::of(path, disc);
        if self.options.trace.is_some() {
            self.options.record(&format!("route attempt {source:?} {} reason {}",route.engine.id(),route.reason));
        }
        let accepted = if disc { player.open_disc(path, route.engine) }
            else { player.open(path, route.engine) };
        let state = player.poll().unwrap_or_default();
        // An immediate host startup failure can consume a new controller generation.
        // A rejected DVD path or a failed handoff can leave the previous one active.
        let can_retry = state.failed() && before.is_some_and(|old| old != state.generation)
            && route.alternative.is_some()
            && state.error().is_some_and(|message| routing::host_startup_failure(route.engine, &message));
        if !accepted && !can_retry {
            self.options.record("route rejected");
            self.error = Some(self.reports.ui_error("routing", "MediaApp::start_route", "The selected playback engine rejected the source.", state.error().unwrap_or_else(|| if disc {
                "Choose an authored DVD folder containing VIDEO_TS".into()
            } else { "Could not open the selected media".into() }).into()));
            return false;
        }
        self.opening_route = None;
        self.engine = route.engine;
        if state.ready() || state.ended() {
            self.options.record(if state.ready() { "route ready" } else { "route ended" });
            if state.extent != 0 && self.options.trace.is_some() {
                self.options.record(&format!("video-ready {} {}", route.engine.id(), state.extent));
            }
        } else {
            self.opening_route = Some((state.generation, route));
        }
        self.end_of_item.opened(state.generation);
        self.state = state;
        self.error = None;
        true
    }

    fn observe_opening_route(&mut self, state: &PlaybackState, cx: &mut Context<Self>) -> bool {
        let Some((generation, route)) = self.opening_route else { return false };
        if generation != state.generation || self.closing {
            self.opening_route = None;
        } else if state.ready() || state.ended() {
            self.options.record(if state.ready() { "route ready" } else { "route ended" });
            self.opening_route = None;
        } else if state.failed() {
            if self.route_work.waiting() { return false; }
            let next = route.alternative.filter(|_| state.error()
                .is_some_and(|message| routing::host_startup_failure(route.engine, &message)));
            if let Some(engine) = next {
                if !state.retired() { return false; }
                self.opening_route = None;
                if let Some(path) = self.current.clone() {
                    if self.options.trace.is_some() && let Some(message) = state.error() {
                        // Only the fixed host errors accepted by the policy arrive here.
                        self.options.record(&format!("route retired {} generation {generation}: {message}", route.engine.id()));
                    }
                    let fallback = Route { engine, alternative: None, reason: "host-startup-failure" };
                    self.trace_fallback_presentation(engine);
                    self.start_route(&path, self.disc, fallback);
                    cx.notify();
                    return true;
                }
            } else {
                self.options.record("route failed terminal");
                self.opening_route = None;
                self.error = Some(self.reports.ui_error("routing", "MediaApp::observe_opening_route", "The opening playback generation reported a terminal failure.", state.error().unwrap_or_else(|| "The playback engine could not open this source.".into()).into()));
                cx.notify();
            }
        }
        false
    }

    fn open_source(&mut self, path: PathBuf, disc: bool, cx: &mut Context<Self>) {
        self.request_open(path, disc, OpenQueue::Keep, cx);
    }

    fn show_ineligible(&mut self, path: &Path, disc: bool, cx: &mut Context<Self>) {
        let source = SourceKind::of(path, disc);
        self.options.record(&format!("route ineligible {source:?}"));
        self.error = Some(self.reports.ui_error("routing", "MediaApp::show_ineligible", "The installed or pinned engines do not accept this source.", match source {
            SourceKind::Address => "Open a network address with the VLC engine in the full player.",
            SourceKind::Share => "Choose an engine that can read network paths.",
            SourceKind::Dvd => "Choose VLC or the native MPC engine for an authored DVD folder.",
            SourceKind::SharedDvd => "Open a shared DVD folder with VLC in the full player.",
            SourceKind::UnsupportedDvd => "Choose a DVD folder on a local drive or a named network server.",
            SourceKind::Local => "Choose an available playback engine in Settings.",
        }.into()));
        self.dismiss_menu();
        cx.notify();
    }

    fn accept_source(&mut self, path: PathBuf, disc: bool, route: Route, cx: &mut Context<Self>) -> bool {
        let opened = self.start_route(&path, disc, route);
        if opened {
            self.title = media_title(&path);
            self.now_playing = true;
            self.disc = disc;
            self.navigation = None;
            self.next_navigation = Instant::now();
            if disc {
                self.queue.clear();
            } else if let Some(profile) = &self.options.profile {
                let save = Instant::now();
                self.recent = Player::recent_media(profile, Some(&path));
                if self.options.trace.is_some() {
                    self.options.record(&format!("route recent_profile_us={}", save.elapsed().as_micros()));
                }
            } else if self.browser.remember {
                self.recent.retain(|entry| *entry != path);
                self.recent.insert(0, path.clone());
                self.recent.truncate(30);
            }
            self.current = Some(path);
            self.rendered_subtitle = "".into();
            self.bitmap_subtitle = None;
            self.subtitle_delay = None;
            self.audio_delay = None;
            self.loop_markers = LoopMarkers::default();
            self.entry = None;
            self.equalizer = None;
            self.scrub = None;
            self.volume_request = None;
        }
        self.dismiss_menu();
        cx.notify();
        opened
    }

    fn open_picker(&mut self, picker: Picker, window: &Window, cx: &mut Context<Self>) {
        if matches!(picker, Picker::Files | Picker::Folder | Picker::Dvd) {
            self.route_work.cancel();
        }
        let folders = matches!(
            picker,
            Picker::Folder | Picker::Dvd | Picker::LibraryMusic | Picker::LibraryVideo
        );
        let selected = cx.prompt_for_paths(PathPromptOptions {
            files: !folders,
            directories: folders,
            multiple: matches!(picker, Picker::Files | Picker::PlaylistFiles),
            prompt: Some(
                match picker {
                    Picker::Files => "Open file(s)",
                    Picker::Folder => "Open folder",
                    Picker::Subtitle => "Add subtitle file",
                    Picker::Dvd => "Open DVD folder",
                    Picker::LibraryMusic | Picker::LibraryVideo => "Add folder",
                    Picker::PlaylistFiles => "Add files to playlist",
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
            let mut paths = match selected.await {
                Ok(Ok(Some(paths))) => Some(paths),
                _ => None,
            };
            if picker == Picker::Folder
                && let Some(folders) = paths.take()
            {
                paths = cx
                    .background_executor()
                    .spawn(async move {
                        let mut files: Vec<_> = folders
                            .iter()
                            .flat_map(|path| fs::read_dir(path).into_iter().flatten().flatten())
                            .map(|entry| entry.path())
                            .filter(|path| path.is_file() && media_extension(path).is_some())
                            .collect();
                        files.sort();
                        Some(files)
                    })
                    .await;
            }
            let _ = view.update(cx, |view, cx| {
                if request != view.open_request {
                    return;
                }
                view.picker_open = false;
                let Some(paths) = paths else {
                    cx.notify();
                    return;
                };
                if picker == Picker::Subtitle {
                    if generation == view.state.generation {
                        if let Some(path) = paths.first() {
                            view.file_command(Action::SubtitleFile, path, cx);
                        }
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
                            view.error = Some(view.reports.issue("library", "MediaApp::open_picker", "Choose supported audio or video files. No files were added."));
                        }
                    }
                    cx.notify();
                } else if paths.is_empty() {
                    view.error = Some(view.reports.issue("library", "MediaApp::open_picker", "The folder contains no supported media files"));
                    cx.notify();
                } else {
                    if paths.len() == 1
                        && paths[0]
                            .extension()
                            .and_then(|ext| ext.to_str())
                            .is_some_and(|ext| {
                                ext.eq_ignore_ascii_case("m3u") || ext.eq_ignore_ascii_case("m3u8")
                            })
                    {
                        if let Some(entries) = library::playlist_entries(&paths[0]) {
                            view.open(entries, cx);
                        } else {
                            view.error = Some(view.reports.issue("library", "MediaApp::open_picker", "This playlist has no readable entries."));
                        }
                    } else {
                        view.open(paths, cx);
                    }
                }
            });
        })
        .detach();
    }

    fn save_snapshot(&mut self, window: &Window, cx: &mut Context<Self>) {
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

    fn save_playlist(&self, window: &Window, cx: &mut Context<Self>) {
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
                    view.error = Some(view.reports.ui_error("library", "MediaApp::save_playlist", "Writing the playlist failed.", format!("Could not save the playlist. {error}").into()));
                    cx.notify();
                });
            }
        })
        .detach();
    }

    fn show_entry(&mut self, kind: EntryKind, window: &mut Window, cx: &mut Context<Self>) {
        let text = match kind {
            EntryKind::Time => controls::clock(self.state.position),
            EntryKind::Network | EntryKind::Playlist | EntryKind::Delay(_) => String::new(),
        };
        self.entry = Some(Entry {
            kind,
            generation: self.state.generation,
            caret: text.len(),
            text,
            selected: true,
            error: false,
        });
        window.focus(&self.entry_focus, cx);
    }

    fn close_entry(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.entry = None;
        window.focus(&self.focus, cx);
    }

    fn submit_entry(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(entry) = &mut self.entry else { return };
        let text = entry.text.trim();
        match entry.kind {
            EntryKind::Delay(target) => {
                let generation = entry.generation;
                let ms = DelayTarget::parse_ms(&entry.text);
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
                if valid {
                    let path = PathBuf::from(text);
                    self.close_entry(window, cx);
                    self.open(vec![path], cx);
                    return;
                }
            }
            _ => {}
        }
        entry.error = true;
    }

    fn begin_scrub(&mut self, generation: u64, target: f64, grab_offset: f32, cx: &mut Context<Self>) {
        let Some(player) = &self.player else { return };
        if self.closing || generation != self.state.generation || !self.state.can_seek() {
            return;
        }
        // Pause a running clock while holding a frame, including at the end of the
        // rail. Final seek and resume are ordered on the very same backend.
        if let Some(previous) = self.scrub.as_mut()
            && previous.generation == generation && previous.end.is_some()
            && !Self::submit_scrub_end(player, previous) {
            return;
        }
        let was_playing = self.state.playing() || self.scrub.as_ref().is_some_and(|previous| {
            previous.generation == generation && previous.resume
        });
        if was_playing && !player.session_command(generation, Action::Pause, 0.0) {
            return;
        }
        let mut scrub = timeline_scrub::Scrub::start(generation, target, self.state.duration, grab_offset, was_playing);
        self.reports.expect_paint("timeline drag");
        scrub.preview(Instant::now(), |value, _| player.scrub(generation, value, false));
        self.scrub = Some(scrub);
        cx.notify();
    }

    fn move_scrub(&mut self, target: f64, cx: &mut Context<Self>) {
        self.reports.expect_paint("timeline drag");
        if let Some(scrub) = self.scrub.as_mut()
            && scrub.held && scrub.generation == self.state.generation && scrub.target != target {
            scrub.target = target;
            cx.notify();
        }
    }

    fn submit_scrub_end(player: &Player, scrub: &mut timeline_scrub::Scrub) -> bool {
        let generation = scrub.generation;
        scrub.submit_end(Instant::now(), |target| player.scrub(generation, target, true),
            || player.session_command(generation, Action::Play, 0.0))
    }

    fn end_scrub(&mut self, target: Option<f64>, cx: &mut Context<Self>) {
        let Some(scrub) = self.scrub.as_mut().filter(|scrub| scrub.held) else { return };
        scrub.release(target);
        if self.closing || scrub.generation != self.state.generation || self.state.retired() {
            self.scrub = None;
        } else if self.state.can_seek() && let Some(player) = &self.player {
            Self::submit_scrub_end(player, scrub);
        }
        cx.notify();
    }

    fn finish_scrub(&mut self, target: f64, cx: &mut Context<Self>) {
        self.end_scrub(Some(target), cx);
    }

    fn cancel_scrub(&mut self, cx: &mut Context<Self>) {
        self.end_scrub(None, cx);
    }

    fn displayed_volume(&self) -> i32 {
        self.volume_request.as_ref().map_or(self.state.volume, |request| request.percent)
    }

    fn set_volume(&mut self, percent: i32, cx: &mut Context<Self>) {
        let percent = percent.clamp(0, 100);
        if self.displayed_volume() != percent && self.submit_native(Action::Volume, percent.into()) {
            self.volume_request = Some(VolumeRequest {
                percent,
                generation: self.state.generation,
                deadline: Instant::now() + VolumeRequest::ACK_TIMEOUT,
            });
            cx.notify();
        }
    }

    fn finish_volume_drag(&mut self, cx: &mut Context<Self>) {
        if self.volume_grab_offset.take().is_some() {
            if let Some(request) = &mut self.volume_request {
                request.deadline = Instant::now() + VolumeRequest::ACK_TIMEOUT;
            }
            cx.notify();
        }
    }

    fn dropped(
        &mut self,
        paths: &gpui::ExternalPaths,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self.closing || self.picker_open || self.entry.is_some() || self.equalizer.is_some() || self.properties.is_some() {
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
                self.error = Some(self.reports.issue("library", "MediaApp::dropped", "Open a video that supports external subtitles first."));
            }
        } else if !files.is_empty() && files.iter().all(|p| media_extension(p).is_some()) {
            self.open(files.to_vec(), cx);
        } else {
            self.error =
                Some(self.reports.issue("library", "MediaApp::dropped", "Drop audio or video files together, or drop one subtitle file."));
        }
        self.chrome_activity = true;
        cx.notify();
    }

    fn file_command(&mut self, action: Action, path: &Path, cx: &mut Context<Self>) {
        if self
            .player
            .as_ref()
            .is_none_or(|player| !player.command_with_path(self.state.generation, action, path))
        {
            self.error = Some(self.reports.issue("playback", "MediaApp::file_command", "The playback engine could not complete the command"));
            cx.notify();
        }
    }

    fn request_delay(&mut self, target: DelayTarget, generation: u64, ms: i32) -> bool {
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
        }
        submitted
    }

    fn native(&mut self, action: Action, number: f64) {
        self.submit_native(action, number);
    }

    fn submit_native(&mut self, action: Action, number: f64) -> bool {
        if matches!(action, Action::Stop) {
            self.route_work.cancel();
        }
        if let Some(player) = &self.player {
            if matches!(action, Action::Play | Action::Pause)
                && let Some(scrub) = self.scrub.as_mut()
                && scrub.generation == self.state.generation && scrub.end.is_some() {
                // The worker is already paused for this gesture. A new user
                // transport choice supersedes its unsubmitted resume.
                scrub.resume = matches!(action, Action::Play);
                if self.state.can_seek() { Self::submit_scrub_end(player, scrub); }
                return true;
            }
            let accepted = player.command(action, number);
            if !accepted {
                self.reports.journal.report(diagnostics::Severity::Warning, "controls", "command_rejected",
                    "MediaApp::submit_native", "The active engine did not accept a submitted transport command.",
                    None, Some(action as i64));
            }
            if accepted {
                match action {
                    Action::Stop => {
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
                    Action::Seek | Action::Back10 | Action::Forward30 |
                    Action::PreviousChapter | Action::NextChapter => {
                        if let Some(scrub) = self.scrub.as_mut() && scrub.end.is_some() {
                            // A newer discrete seek supersedes an older unsent position.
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
            return accepted;
        }
        false
    }

    fn navigation_menu(menu: Menu) -> bool {
        matches!(
            menu,
            Menu::Advanced | Menu::VideoTracks | Menu::DiscTitles | Menu::Chapters | Menu::Disc
        )
    }

    fn prepare_menu(&mut self, menu: Menu) {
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
            Menu::Languages | Menu::AudioTracks | Menu::SubtitleTracks
        ) {
            self.menu_tracks = self.player.as_ref().map_or_else(Vec::new, |player| {
                [true, false]
                    .into_iter()
                    .filter(|audio| {
                        self.menu_anchor() == Some(Menu::Languages) || *audio == (menu == Menu::AudioTracks)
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
            if let Some(index) = self.menu_tracks.iter().filter(|(kind, _)| *kind == audio)
                .position(|(_, track)| track.selected) {
                self.menu_index = Some(index);
                self.menu_scroll(menu).scroll_to_item(index);
            }
        }
        if Self::navigation_menu(menu) {
            self.navigation = self.player.as_ref().and_then(Player::navigation);
            self.next_navigation = Instant::now() + Duration::from_millis(100);
        }
    }

    fn menu_anchor(&self) -> Option<Menu> {
        self.menu_parents
            .first()
            .map(|parent| parent.menu)
            .or(self.menu)
    }

    fn menu_scroll(&self, menu: Menu) -> ScrollHandle {
        self.menu_scrolls
            .borrow_mut()
            .entry(menu)
            .or_default()
            .clone()
    }

    fn sync_menu_focus(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if let Some(owner) = self.transport_windows.owner_for(window) {
            cx.defer(move |cx| { let _ = owner.update(cx, |view,window,cx| view.sync_menu_focus(window,cx)); });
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

    fn hover_title_menu(&mut self, menu: Menu, cx: &mut Context<Self>) {
        if self
            .menu_anchor()
            .is_some_and(|anchor| anchor.in_titlebar() && anchor != menu)
        {
            self.dismiss_menu();
            self.prepare_menu(menu);
            cx.notify();
        }
    }

    fn menu_instance(&self, menu: Menu, generation: u64) -> bool {
        (self.menu == Some(menu) && self.menu_generation == generation)
            || self
                .menu_parents
                .iter()
                .any(|p| p.menu == menu && p.generation == generation)
    }

    fn activate_menu_item(
        &mut self,
        menu: Menu,
        index: usize,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let Some((_, _, action, true)) = controls::menu_rows(self, menu, window.is_fullscreen())
            .get(index)
            .cloned()
        else {
            return;
        };
        // Pressing a branch that is already open keeps its child, scroll
        // position and original animation clock.
        if matches!(action, Command::Submenu(_)) &&
            self.menu_parents.iter().any(|parent| parent.menu == menu && parent.row == index) {
            return;
        }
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
        self.command(action, window, cx);
    }

    fn dismiss_menu(&mut self) {
        self.menu = None;
        self.menu_bar.clear_row_hover();
        self.menu_parents.clear();
        self.menu_index = None;
        self.menu_scrolls.borrow_mut().clear();
        self.volume_grab_offset = None;
        self.thumb_motion[1] = Default::default();
    }

    fn dismiss_window_menu(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if self.menu.is_some() {
            self.dismiss_menu();
            self.menu_bar.alt_pending = false;
            self.menu_bar.hot_heading = None;
            self.sync_menu_focus(window, cx);
            cx.notify();
        }
    }

    fn back_menu(&mut self) {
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

    fn previous_rewinds(&self) -> bool {
        self.state.can_seek() && self.state.position > 3.0
    }

    fn can_previous(&self) -> bool {
        self.previous_rewinds() || self.queue.target(Step::Previous, self.repeat).is_some()
    }

    fn can_next(&self) -> bool {
        self.queue.target(Step::Next, self.repeat).is_some()
    }

    fn select_adjacent(&mut self, step: Step, cx: &mut Context<Self>) {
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

    fn command(&mut self, command: Command, window: &mut Window, cx: &mut Context<Self>) {
        if let Some(owner) = self.transport_windows.owner_for(window) {
            cx.defer(move |cx| { let _ = owner.update(cx, |view,window,cx| view.command(command,window,cx)); });
            return;
        }
        if self.closing {
            return;
        }
        if self.properties.is_some() && !matches!(command, Command::CloseProperties | Command::OpenReportFolder) {
            return;
        }
        if let Some(action) = bug_report::visual_action(command) {
            self.reports.expect_paint(action);
        }
        self.chrome_activity = true;
        if let Command::MenuItem(menu, index, generation) = command {
            if self.menu_instance(menu, generation) {
                self.activate_menu_item(menu, index, window, cx);
            }
            return;
        }
        let previous_menu = self.menu;
        let previous_anchor = self.menu_anchor();
        let keeps_menu = matches!(
            command,
            Command::ToggleMenu(_)
                | Command::Submenu(_)
                | Command::BackMenu
                | Command::TimingDelay(..)
                | Command::Loop(_)
                | Command::AddBookmark
                | Command::ClearBookmarks
        ) || matches!(
            (previous_menu, command),
            (Some(Menu::Volume), Command::Native(Action::Mute, _))
        );
        if !keeps_menu {
            self.dismiss_menu();
        }
        match command {
            Command::ToggleMenu(menu) => {
                self.dismiss_menu();
                if previous_anchor != Some(menu) {
                    if let Menu::Playlist(row) = menu {
                        if self.browser.playlist_selection(row).is_none() {
                            self.playlist_action(row, PlaylistAction::Select, window, cx);
                        }
                        if self.browser.playlist_selection(row).is_some()
                            && self.page == Page::Playlists
                            && !self.now_playing
                        {
                            self.prepare_menu(menu);
                        }
                    } else {
                        self.prepare_menu(menu);
                    }
                }
            }
            Command::Submenu(menu) => {
                if let Some(parent) = previous_menu
                    && parent != menu
                {
                    self.menu_parents.push(MenuParent {
                        menu: parent,
                        row: self.menu_index.unwrap_or(0),
                        generation: self.menu_generation,
                        opened_at: self.menu_opened_at,
                    });
                }
                self.prepare_menu(menu);
            }
            Command::ToggleMenuBar => self.show_menu_bar = !self.show_menu_bar,
            Command::BackMenu => self.back_menu(),
            Command::MenuItem(..) => unreachable!("menu items dispatch before command execution"),
            Command::CastUnavailable | Command::MenuHeading => return,
            Command::LaunchOriginalTool(tool) => {
                self.launch_original_tool(tool, window, cx);
            }
            Command::SelectTrack(generation, action, id) => {
                let accepted = self
                    .player
                    .as_ref()
                    .is_some_and(|player| player.session_command(generation, action, id.into()));
                self.options
                    .record(&format!("command {action:?} {id} accepted {accepted}"));
                if accepted {
                    self.watch_track_change(generation, action, id);
                } else {
                    self.error = Some(self.reports.issue("playback", "MediaApp::command", "That track is no longer available."));
                }
            }
            Command::CaptionStyle(style) => {
                if self
                    .appearance
                    .set_captions(self.options.profile.as_deref(), style)
                    .is_err()
                {
                    self.error = Some(self.reports.issue("playback", "MediaApp::command", "Could not save the subtitle style."));
                }
            }
            Command::OpenFiles => self.open_picker(Picker::Files, window, cx),
            Command::OpenFolder => self.open_picker(Picker::Folder, window, cx),
            Command::OpenDvd => self.open_picker(Picker::Dvd, window, cx),
            Command::OpenNetwork if self.route_for(SourceKind::Address).is_some() => {
                self.show_entry(EntryKind::Network, window, cx)
            }
            Command::OpenNetwork => {}
            Command::OpenRecent(index) => {
                if let Some(path) = self.recent.get(index).cloned() {
                    self.open(vec![path], cx);
                }
            }
            Command::SavePlaylist => self.save_playlist(window, cx),
            Command::GoTo if self.state.can_seek() => self.show_entry(EntryKind::Time, window, cx),
            Command::GoTo => {}
            Command::SubmitEntry => self.submit_entry(window, cx),
            Command::CancelEntry => self.close_entry(window, cx),
            Command::SubtitleFile => self.open_picker(Picker::Subtitle, window, cx),
            Command::SaveSnapshot => self.save_snapshot(window, cx),
            Command::Properties => {
                if let Some(path) = &self.current {
                    let mut fields = vec![("Location", path.display().to_string()),
                        ("Duration", controls::clock(self.state.duration))];
                    if self.state.extent != 0 {
                        fields.push(("Resolution", format!("{} × {}", self.state.extent >> 16, self.state.extent & 0xffff)));
                    }
                    if let Some(explanation) = self.route_work.explanation(self.engine) {
                        fields.push(("Playback route", explanation));
                    }
                    if let Some((output, presentation)) = self.describe_presentation() {
                        fields.push(("Current Windows display", output));
                        fields.push(("Source presentation", presentation));
                    }
                    self.show_properties("Media properties", fields, window, cx);
                }
            }
            Command::CloseProperties => self.close_properties(window, cx),
            Command::BugReports => self.show_bug_reports(window, cx),
            Command::OpenReportFolder => {
                let status = self.reports.journal.status();
                if let Some(path) = status.latest.or(status.directory) { cx.reveal_path(&path); }
            }
            Command::VolumeDelta(delta) => self.set_volume(self.displayed_volume() + delta, cx),
            Command::PlayPause if self.current.is_none() => {
                self.select_adjacent(Step::Next, cx);
            }
            Command::PlayPause => {
                let action = if self.state.playing() {
                    Action::Pause
                } else {
                    Action::Play
                };
                self.native(action, 0.0);
            }
            Command::Native(action, value) => self.native(action, value),
            Command::Previous => self.select_adjacent(Step::Previous, cx),
            Command::Next => self.select_adjacent(Step::Next, cx),
            Command::Shuffle => {
                self.route_work.queue_changed();
                self.queue.toggle_shuffle();
                self.options.record(if self.queue.shuffled() {
                    "queue-shuffle on"
                } else {
                    "queue-shuffle off"
                });
            }
            Command::Repeat => {
                self.repeat = match self.repeat {
                    Repeat::Off => Repeat::All,
                    Repeat::All => Repeat::One,
                    Repeat::One => Repeat::Off,
                }
            }
            Command::Page(page) => {
                self.cancel_scrub(cx);
                self.restore_mini(window);
                if self.page != page {
                    self.navigation_motion = navigation::Motion::retarget(
                        self.navigation_motion.as_ref(), self.page, Instant::now(), cx.reduce_motion(),
                    );
                }
                if self.now_playing || self.sidebar_open {
                    window.focus(&self.focus, cx);
                }
                if self.page != page || self.now_playing {
                    self.page_animation = self.page_animation.wrapping_add(1);
                    self.clear_search();
                    self.browser.selected.clear();
                    self.browser.selected_playlist = None;
                }
                self.page = page;
                self.now_playing = false;
                self.sidebar_open = false;
            }
            Command::Theme(theme) => {
                if self
                    .appearance
                    .set_theme(self.options.profile.as_deref(), theme)
                    .is_err()
                {
                    self.error = Some(self.reports.issue("settings", "MediaApp::command", "Could not save the app theme."));
                }
            }
            Command::Accent(system) => {
                self.appearance.update_system(window.appearance());
                if self
                    .appearance
                    .set_accent(self.options.profile.as_deref(), system)
                    .is_err()
                {
                    self.error = Some(self.reports.issue("settings", "MediaApp::command", "Could not save the accent color."));
                }
            }
            Command::SettingsSection(section) => {
                if !self.browser.settings.remove(&section) {
                    self.browser.settings.insert(section);
                }
            }
            Command::RefreshLibraries => self.refresh_libraries(cx),
            Command::RememberRecent => self.toggle_history(),
            Command::LibraryFolder(audio) => self.open_picker(
                if audio {
                    Picker::LibraryMusic
                } else {
                    Picker::LibraryVideo
                },
                window,
                cx,
            ),
            Command::RemoveLibraryFolder(audio, index) => {
                if let Some(folder) = self.browser.data.locations[usize::from(!audio)]
                    .get(index)
                    .cloned()
                {
                    self.change_folder(audio, folder, false, cx);
                }
            }
            Command::LibrarySort(order) => self.sort_library(order),
            Command::VideoFolders(folders) => {
                if self.browser.folders != folders {
                    self.browser.folders = folders;
                    self.browser.folder = None;
                    self.browser.selected.clear();
                }
            }
            Command::ShowFolder(index) => {
                self.browser.folder =
                    index.and_then(|index| self.browser.configured_video_folder(index));
                self.browser.selected.clear();
            }
            Command::BrowseVideoFolder(index) => {
                if let Some(folder) = self.browser.data.video_folders.get(index) {
                    self.browser.folder = Some(folder.path.clone());
                    self.browser.selected.clear();
                }
            }
            Command::UpVideoFolder => {
                self.browser.folder = self.browser.parent_folder();
                self.browser.selected.clear();
            }
            Command::ToggleSelected(card) => {
                if let Some(path) = self.browser.card_path(self.page, card).map(Path::to_owned)
                    && !self.browser.selected.remove(&path)
                {
                    self.browser.selected.insert(path);
                }
            }
            Command::SelectAllVisible => self.select_all_visible(),
            Command::ClearSelection => self.browser.selected.clear(),
            Command::LibraryProperties => library_ui::show_properties(self, window, cx),
            Command::PlayLibrary(only_selected) => {
                let items = self.library_selection(only_selected);
                if !items.is_empty() {
                    self.browser.selected.clear();
                    self.open(items, cx);
                }
            }
            Command::QueueSelection(next) => self.queue_selection(next),
            Command::AddSelectionToPlaylist(row) => {
                if let Some(playlist) = self.browser.playlist_path(row).cloned() {
                    self.add_playlist_entries(playlist, &self.library_selection(true), cx);
                }
            }
            Command::ClearQueue => {
                self.route_work.cancel();
                self.opening_route = None;
                self.open_request = self.open_request.wrapping_add(1);
                self.picker_open = false;
                self.queue.clear();
                self.save_queue_profile();
            }
            Command::PlayQueueItem(index) => self.open_slot(index, cx),
            Command::CreatePlaylist(from_queue) => self.request_playlist(from_queue, window, cx),
            Command::Playlist(row, action) => self.playlist_action(row, action, window, cx),
            Command::PlayLibraryCard(card) => match card {
                LibraryCard::Media(_) => {
                    if let Some(path) = self.browser.card_path(self.page, card) {
                        self.open_path(path.to_owned(), cx);
                    }
                }
                LibraryCard::Folder(_) => {
                    let items = self.browser.card_media(self.page, card);
                    if !items.is_empty() {
                        self.open(items, cx);
                    }
                }
            },
            Command::QueueLibraryCard(card, next) => {
                self.enqueue(self.browser.card_media(self.page, card), next);
            }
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
                let generation = self.state.generation;
                let settings = self
                    .confirmed_equalizer
                    .filter(|(confirmed, _)| *confirmed == generation)
                    .map_or_else(EqualizerConfig::default, |(_, settings)| settings);
                self.equalizer = Some(EqualizerPanel {
                    generation,
                    settings,
                    advanced: false,
                    linked: true,
                    preset_open: false,
                    drag_lane: None,
                    pending: false,
                    error: false,
                });
                window.focus(&self.equalizer_focus, cx);
            }
            Command::Equalizer => {}
            Command::EqToggle
            | Command::EqGain(..)
            | Command::EqLink
            | Command::EqAdvanced
            | Command::EqPreset
            | Command::EqReset
            | Command::EqApply
            | Command::EqClose => {
                if let Some(editor) = self.equalizer.as_mut().filter(|editor| !editor.pending) {
                    match command {
                        Command::EqToggle => editor.settings.enabled ^= 1,
                        Command::EqGain(lane, gain) => editor.set_gain(lane, gain),
                        Command::EqLink => editor.linked = !editor.linked,
                        Command::EqAdvanced => editor.advanced = !editor.advanced,
                        Command::EqPreset => editor.preset_open = !editor.preset_open,
                        Command::EqReset => {
                            editor.preset_open = false;
                            editor.settings.preamp = 0;
                            editor.settings.bands = [0; 10];
                        }
                        Command::EqApply => {
                            editor.pending = self.player.as_ref().is_some_and(|player| {
                                player.apply_equalizer(editor.generation, &editor.settings)
                            });
                            editor.error = !editor.pending;
                        }
                        Command::EqClose => {
                            self.equalizer = None;
                            window.focus(&self.focus, cx);
                        }
                        _ => {}
                    }
                }
            }
            Command::TogglePlaying | Command::ShowPlaying => {
                self.cancel_scrub(cx);
                if self.current.is_some() {
                    self.now_playing = matches!(command, Command::ShowPlaying) || !self.now_playing;
                    if !self.now_playing {
                        self.restore_mini(window);
                    }
                    window.focus(&self.focus, cx);
                }
            }
            Command::Fullscreen => {
                // Focus the persistent root before the initiating button
                // disappears. F11 and Escape must work in the new mode.
                window.focus(&self.focus, cx);
                if !window.is_fullscreen() && self.current.is_some() {
                    self.now_playing = true;
                }
                self.cancel_scrub(cx);
                self.chrome_protected_until = Instant::now() + Duration::from_millis(500);
                window.toggle_fullscreen();
                self.options.record("fullscreen-request");
            }
            Command::Mini => {
                self.cancel_scrub(cx);
                if !window.is_fullscreen() {
                    window.focus(&self.focus, cx);
                    if self.compact_restore.is_some() {
                        self.restore_mini(window);
                    } else {
                        self.compact_restore = Some(window.viewport_size());
                        self.now_playing = true;
                        window.resize(size(px(450.0), px(300.0)));
                    }
                }
            }
            Command::Pin if !window.is_fullscreen() => {
                let pinned = !self.pinned;
                if self
                    .player
                    .as_ref()
                    .is_some_and(|player| player.set_window_pin(pinned))
                {
                    self.pinned = pinned;
                }
            }
            Command::Pin => {}
            Command::Engine(preference) => {
                self.cancel_scrub(cx);
                self.request_preference(preference, cx);
            }
            Command::Navigate(kind, id) => {
                if let (Some(player), Some(choices)) = (&self.player, &self.navigation) {
                    let accepted = player.navigate(choices, kind, id);
                    if !accepted {
                        self.error = Some(self.reports.issue("playback", "MediaApp::command", "That navigation choice is no longer available"));
                    }
                    self.options
                        .record(&format!("navigation {kind:?} {id} accepted {accepted}"));
                    self.next_navigation = Instant::now();
                }
            }
            Command::EnterDelay(target) => {
                if self.menu_session == self.state.generation
                    && target.available(self.engine, &self.state)
                {
                    self.show_entry(EntryKind::Delay(target), window, cx);
                }
            }
            Command::TimingDelay(target, delay) => {
                if !self.request_delay(target, self.menu_session, delay) {
                    self.error = Some(self.reports.issue("playback", "MediaApp::command", "The player could not submit this timing change."));
                }
            }
            Command::Loop(action) => {
                if let Some(player) = &self.player {
                    player.loop_action(action, &mut self.loop_markers);
                }
            }
            Command::AddBookmark if self.state.can_seek() => {
                if let Some(path) = self.current.clone() {
                    let items = self.bookmarks.entry(path).or_default();
                    let seconds = self.state.position;
                    if items.len() < 50 && !items.iter().any(|old| (old - seconds).abs() < 0.25) {
                        items.push(seconds);
                        items.sort_by(f64::total_cmp);
                    }
                }
            }
            Command::AddBookmark => {}
            Command::SeekBookmark(seconds) if self.state.can_seek() => {
                self.native(Action::Seek, seconds)
            }
            Command::SeekBookmark(_) => {}
            Command::ClearBookmarks => {
                if let Some(path) = &self.current {
                    self.bookmarks.remove(path);
                }
            }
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

    fn menu_key(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        let Some(menu) = self.menu else { return false };
        self.menu_bar.clear_row_hover();
        let key = event.keystroke.key.as_str();
        if matches!(key,"up"|"down"|"home"|"end") || (key.len()==1 && key.as_bytes()[0].is_ascii_alphanumeric()) {
            self.track_menu_navigated(menu);
        }
        if menu == Menu::Volume {
            match key {
                "left" | "down" => self.set_volume(self.displayed_volume() - 5, cx),
                "right" | "up" => self.set_volume(self.displayed_volume() + 5, cx),
                "home" => self.set_volume(0, cx),
                "end" => self.set_volume(100, cx),
                "m" => self.native(Action::Mute, f64::from(!self.state.muted())),
                "escape" => self.dismiss_menu(),
                _ => return false,
            }
            if self.menu.is_none() {
                self.sync_menu_focus(window, cx);
            }
            cx.stop_propagation();
            cx.notify();
            return true;
        }
        let rows = controls::menu_rows(self, menu, window.is_fullscreen());
        if menu == Menu::Open
            && !event.keystroke.modifiers.control
            && !event.keystroke.modifiers.platform
            && let Some(row) = rows
                .iter()
                .position(|item| item.3 && item.1.eq_ignore_ascii_case(key))
        {
            self.activate_menu_item(menu, row, window, cx);
            cx.stop_propagation();
            return true;
        }
        let active: Vec<_> = rows
            .iter()
            .enumerate()
            .filter_map(|(i, row)| row.3.then_some(i))
            .collect();
        let index = self
            .menu_index
            .and_then(|selected| active.iter().position(|i| *i == selected));
        match key {
            "left" if self.menu_parents.is_empty() && menu.in_titlebar() => {
                self.switch_heading(menu, false, window, cx);
            }
            "escape" | "left" => {
                self.back_menu();
                self.sync_menu_focus(window, cx);
            }
            "up" | "down" | "home" | "end" if !active.is_empty() => {
                let end = active.len() - 1;
                let next = match key {
                    "up" => index.map_or(end, |i| if i == 0 { end } else { i - 1 }),
                    "down" => index.map_or(0, |i| if i == end { 0 } else { i + 1 }),
                    "end" => end,
                    _ => 0,
                };
                self.menu_index = Some(active[next]);
                self.menu_scroll(menu).scroll_to_item(active[next]);
                self.sync_menu_focus(window, cx);
            }
            "right" | "enter" | "space" => {
                if let Some(&row) = index.and_then(|i| active.get(i)).or(active.first()) {
                    let action = rows[row].2;
                    if key != "right" || matches!(action, Command::Submenu(_)) {
                        self.activate_menu_item(menu, row, window, cx);
                        if matches!(action, Command::Submenu(_)) && self.menu_index.is_none() {
                            self.select_menu_edge(false, window);
                        }
                    } else if self.menu_parents.is_empty() {
                        self.switch_heading(menu, true, window, cx);
                    }
                }
            }
            _ if key.len() == 1 && key.as_bytes()[0].is_ascii_alphanumeric()
                && !event.keystroke.modifiers.control && !event.keystroke.modifiers.alt => {
                // Search from the next enabled item and wrap, like a native menu.
                let next = active.iter().cycle().skip(index.map_or(0, |i| i + 1))
                    .take(active.len()).find(|&&i| rows[i].0.get(..1).is_some_and(|c| c.eq_ignore_ascii_case(key)));
                if let Some(&i) = next {
                    self.menu_index = Some(i);
                    self.menu_scroll(menu).scroll_to_item(i);
                }
            }
            _ => return false,
        }
        cx.stop_propagation();
        cx.notify();
        true
    }

    fn entry_key(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> bool {
        let Some(entry) = &mut self.entry else {
            return false;
        };
        let key = event.keystroke.key.as_str();
        let modifiers = event.keystroke.modifiers;
        if key == "enter" && !event.is_held {
            self.submit_entry(window, cx);
        } else if key == "escape" {
            self.close_entry(window, cx);
        } else if key == "tab" {
            return false;
        } else {
            let at = entry.caret;
            let previous = entry.text[..at]
                .char_indices()
                .next_back()
                .map_or(0, |(index, _)| index);
            let next = at + entry.text[at..].chars().next().map_or(0, char::len_utf8);
            let inserted = match (modifiers.control, key) {
                (true, "a") => {
                    entry.selected = true;
                    None
                }
                (true, "c" | "x") if entry.selected => {
                    cx.write_to_clipboard(gpui::ClipboardItem::new_string(entry.text.clone()));
                    (key == "x").then(String::new)
                }
                (true, "v") => cx.read_from_clipboard().and_then(|item| item.text()),
                (false, "backspace" | "delete") if entry.selected => Some(String::new()),
                (false, "backspace" | "delete") => {
                    let removed = if key == "backspace" {
                        previous..at
                    } else {
                        at..next
                    };
                    entry.caret = removed.start;
                    entry.text.replace_range(removed, "");
                    entry.error = false;
                    None
                }
                (false, "left" | "right" | "home" | "end") => {
                    entry.caret = match key {
                        "left" if !entry.selected => previous,
                        "right" if !entry.selected => next,
                        "left" | "home" => 0,
                        _ => entry.text.len(),
                    };
                    entry.selected = false;
                    None
                }
                (false, "space") if !modifiers.alt && !modifiers.platform => {
                    Some(String::from(" "))
                }
                (false, _) if !modifiers.alt && !modifiers.platform => {
                    event.keystroke.key_char.clone()
                }
                _ => None,
            };
            if let Some(inserted) = inserted {
                let replacement: String = inserted
                    .chars()
                    .filter(|c| !c.is_control())
                    .take(8192)
                    .collect();
                let range = if entry.selected {
                    0..entry.text.len()
                } else {
                    at..at
                };
                if entry.text.len() - range.len() + replacement.len() <= 8192 {
                    entry.caret = range.start + replacement.len();
                    entry.text.replace_range(range, &replacement);
                    entry.selected = false;
                    entry.error = false;
                }
            }
        }
        cx.stop_propagation();
        cx.notify();
        true
    }

    fn key(&mut self, event: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        let key = event.keystroke.key.as_str();
        if self.properties.is_some() {
            let reports = self.reports_open();
            match key {
                "tab" if reports && !self.report_folder_focus.is_focused(window) => window.focus(&self.report_folder_focus, cx),
                "enter" | "space" if reports && self.report_folder_focus.is_focused(window) && !event.is_held => {
                    self.command(Command::OpenReportFolder, window, cx);
                }
                "enter" | "escape" | "space" if !event.is_held => self.close_properties(window, cx),
                "tab" => window.focus(&self.properties_focus, cx),
                _ => {}
            }
            cx.stop_propagation();
            return;
        }
        self.menu_bar.alt_pending = false;
        self.chrome_keyboard = true;
        self.chrome_activity = true;
        if self.entry_key(event, window, cx) {
            return;
        }
        if self.search_key(event, window, cx) {
            return;
        }
        if self.equalizer.is_some() && key != "tab" {
            if key == "escape" {
                self.command(Command::EqClose, window, cx);
            }
            cx.stop_propagation();
            return;
        }
        if self.now_playing && self.entry.is_none() && key == "f10" && !event.is_held
            && !event.keystroke.modifiers.shift
        {
            self.focus_menu_start(window, cx);
            cx.stop_propagation();
            return;
        }
        if self.entry.is_none()
            && self.now_playing
            && event.keystroke.modifiers.alt
            && !event.keystroke.modifiers.control
            && !event.keystroke.modifiers.platform
        {
            let menu = menu_bar::shortcut(key).or_else(|| (key == "r").then_some(Menu::TitleOverflow));
            if let Some(menu) = menu {
                if !event.is_held {
                    self.open_keyboard_heading(menu, window, cx);
                }
                cx.stop_propagation();
                return;
            }
        }
        if self.heading_key(event, window, cx) || self.menu_key(event, window, cx) {
            return;
        }
        if key == "tab" {
            if self.menu.is_some() {
                self.dismiss_menu();
                self.sync_menu_focus(window, cx);
            }
            if event.keystroke.modifiers.shift {
                window.focus_prev(cx);
            } else {
                window.focus_next(cx);
            }
            cx.stop_propagation();
            return;
        }
        let disc_action = if self.disc
            && self
                .navigation
                .as_ref()
                .is_some_and(Navigation::interactive)
        {
            match key {
                "up" => Some(DiscAction::Up),
                "down" => Some(DiscAction::Down),
                "left" => Some(DiscAction::Left),
                "right" => Some(DiscAction::Right),
                "enter" if !event.is_held => Some(DiscAction::Activate),
                _ => None,
            }
        } else {
            None
        };
        if let Some(action) = disc_action {
            cx.stop_propagation();
            self.command(
                Command::Navigate(NavigationKind::DiscMenu, action as i32),
                window,
                cx,
            );
            return;
        }
        let command = match key {
            "f11" if !event.is_held => {
                if let Some(player) = &self.player {
                    player.trace_f11();
                }
                Command::Fullscreen
            }
            "escape" if window.is_fullscreen() && !event.is_held => Command::Fullscreen,
            "escape" if self.mini_player(window.is_fullscreen()) => Command::Mini,
            "space" if !event.is_held => Command::PlayPause,
            "o" if event.keystroke.modifiers.control => Command::OpenFiles,
            "f" if event.keystroke.modifiers.control
                && !self.mini_player(window.is_fullscreen()) =>
            {
                Command::Search
            }
            "u" if event.keystroke.modifiers.control => Command::OpenNetwork,
            "g" if event.keystroke.modifiers.control => Command::GoTo,
            "left" if self.state.can_seek() => Command::Native(Action::Back10, 0.0),
            "right" if self.state.can_seek() => Command::Native(Action::Forward30, 0.0),
            "up" if self.state.ready() => Command::VolumeDelta(5),
            "down" if self.state.ready() => Command::VolumeDelta(-5),
            "m" if !event.is_held => Command::Native(Action::Mute, f64::from(!self.state.muted())),
            "e" if self.state.supports(Capability::FrameStep) => {
                Command::Native(Action::NextFrame, 0.0)
            }
            _ => return,
        };
        cx.stop_propagation();
        self.command(command, window, cx);
    }

    // Preserve the Mini window across F11, but use the normal fullscreen
    // viewport, controls and input while it occupies the monitor.
    fn mini_player(&self, fullscreen: bool) -> bool {
        self.compact_restore.is_some() && self.now_playing && !fullscreen
    }

    fn restore_mini(&mut self, window: &mut Window) {
        if !window.is_fullscreen()
            && let Some(restore) = self.compact_restore.take()
        {
            window.resize(restore);
        }
    }

    fn transport_layout(&self, window: &Window) -> TransportLayout {
        let viewport = window.viewport_size();
        let has_video = self.state.extent != 0
            || self
                .current
                .as_ref()
                .and_then(|path| media_extension(path))
                .is_some_and(|video| video);
        TransportLayout::calculate(
            self.now_playing,
            has_video,
            window.is_fullscreen(),
            self.mini_player(window.is_fullscreen()),
            window.is_maximized(),
            f32::from(viewport.width).into(),
            f32::from(viewport.height).into(),
        )
    }

    fn pointer_activity(&mut self, window: &Window, cx: &mut Context<Self>) {
        self.chrome_activity = true;
        if self.chrome.opacity < 1.0 {
            let layout = self.transport_layout(window);
            if self.update_chrome(window, &layout, cx) {
                cx.notify();
            }
        }
    }

    fn update_chrome(
        &mut self,
        window: &Window,
        layout: &TransportLayout,
        cx: &Context<Self>,
    ) -> bool {
        let viewport = window.viewport_size();
        let geometry = (viewport, window.is_fullscreen());
        let now = Instant::now();
        if self.chrome_geometry != Some(geometry) {
            self.chrome_geometry = Some(geometry);
            self.chrome_protected_until = self
                .chrome_protected_until
                .max(now + Duration::from_millis(350));
        }
        let pointer = window.mouse_position();
        let y = f32::from(pointer.y);
        let pointer_over = window.is_window_hovered()
            && pointer.x >= px(0.0)
            && pointer.x < viewport.width
            && y >= 0.0
            && pointer.y <= viewport.height
            && ((layout.shows(TransportLayout::TITLE) && y < TITLE_HEIGHT)
                || y >= f32::from(viewport.height) - layout.footer_height as f32);
        // A recalled heading can have focus before the newly revealed title
        // has registered its focus subtree in the rendered frame.
        let keyboard = window.is_window_active()
            && (self.menu_bar.alt_pending || (self.chrome_keyboard
                && (self.menu_bar.focus.iter().any(|heading| heading.is_focused(window))
                    || self.title_focus.contains_focused(window, cx)
                    || self.transport_focus.contains_focused(window, cx))));
        let protect = now < self.chrome_protected_until
            || self.menu.is_some()
            || self.properties.is_some()
            || self.entry.is_some()
            || self.equalizer.is_some()
            || self.picker_open
            || self.scrub.as_ref().is_some_and(|scrub| scrub.held)
            || self.play_pressed
            || keyboard
            || self.error.is_some();
        let eligible = self.now_playing
            && !self.mini_player(window.is_fullscreen())
            && !self.closing
            && self.state.playing()
            && self.state.extent != 0
            && !self
                .navigation
                .as_ref()
                .is_some_and(Navigation::interactive);
        let activity = std::mem::take(&mut self.chrome_activity);
        let frame = self
            .player
            .as_ref()
            .map_or_else(ChromeFrame::default, |player| {
                player.chrome(eligible, protect, pointer_over, activity)
            });
        if self.options.trace.is_some() {
            let hidden = frame.opacity == 0.0;
            let inputs = (eligible, protect, pointer_over, keyboard, hidden);
            if self.chrome_trace != Some(inputs) {
                self.chrome_trace = Some(inputs);
                self.options.record(&format!(
                    "chrome eligible {eligible} protected {protect} pointer {pointer_over} keyboard {keyboard} hidden {hidden}"
                ));
            }
        }
        if frame == self.chrome {
            return false;
        }
        self.chrome = frame;
        true
    }

    fn playback_viewport(&self, window: &Window, layout: &TransportLayout) -> VideoViewport {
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

    fn publish_picture(&self, window: &Window, layout: &TransportLayout) {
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
        set_video_scene(self.hwnd, Some(scene.with_corner_radius(radius)));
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
        if self.menu_anchor().is_some_and(transport_flyout::is_root) || !self.transport_windows.is_empty() {
            cx.defer_in(window, |view,window,cx| view.sync_transport_windows(window,cx));
        }
        // Gallery and queue rows publish their actual visible requests during
        // prepaint. Other pages, playback and empty searches retire old demand.
        self.thumbnail_requests.visible.clear();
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
        set_video_scene(self.hwnd, None);
    }
}

fn media_title(path: &Path) -> SharedString {
    library::media_title(path).into()
}

fn media_extension(path: &Path) -> Option<bool> {
    match path.extension()?.to_str()?.to_ascii_lowercase().as_str() {
        "mp4" | "mkv" | "avi" | "mov" | "m4v" | "webm" | "wmv" | "m2ts" | "ts" | "mpg" | "mpeg" => {
            Some(true)
        }
        "mp3" | "flac" | "wav" | "m4a" | "ogg" | "opus" | "aac" | "wma" | "alac" | "aiff" => {
            Some(false)
        }
        _ => None,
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

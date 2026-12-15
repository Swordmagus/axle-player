#![windows_subsystem = "windows"]

mod caption;
mod compositor;
mod rail;
mod renderer;
mod trace;
mod transport;
mod video;

use iced::{
    Font, Point, Size, Subscription, Task, Theme, event, keyboard, mouse,
    widget::{responsive, stack},
    window::{self, raw_window_handle::RawWindowHandle},
};
use media_player_client::{Action, ChromeFrame, Engine, PlaybackState, Player, TransportLayout};
use std::{
    cell::OnceCell,
    ffi::OsString,
    fs::OpenOptions,
    io::Write,
    path::{Path, PathBuf},
    rc::Rc,
    thread,
    time::{Duration, Instant},
};

type Element<'a> = iced::Element<'a, Message, Theme, renderer::Renderer>;
const INITIAL_SIZE: Size = Size::new(1386., 892.);

#[derive(Clone)]
struct Options {
    path: OsString,
    assets: PathBuf,
    runtime: PathBuf,
    worker: PathBuf,
    engine: Engine,
    trace: OsString,
    title: String,
}

impl Options {
    fn read() -> Result<Self, String> {
        let program = std::env::current_exe().map_err(|error| error.to_string())?;
        let bin = program.parent().ok_or("Missing executable directory")?;
        Self::parse(bin, std::env::args_os().skip(1))
    }

    fn parse(bin: &Path, mut args: impl Iterator<Item = OsString>) -> Result<Self, String> {
        let mut options = Self {
            path: OsString::new(),
            assets: bin.join("reference-assets"),
            runtime: bin.join("../.."),
            worker: bin.join("MediaPlayer.VlcWorker.exe"),
            engine: Engine::Vlc,
            trace: OsString::new(),
            title: "Iced playback comparison".into(),
        };
        while let Some(key) = args.next() {
            let value = args
                .next()
                .ok_or_else(|| format!("Missing value for {key:?}"))?;
            match key.to_str() {
                Some("--open") => options.path = value,
                Some("--runtime-root") => options.runtime = value.into(),
                Some("--reference-assets") => options.assets = value.into(),
                Some("--worker") => options.worker = value.into(),
                Some("--trace") => options.trace = value,
                Some("--test-window-title") => options.title = value.to_string_lossy().into_owned(),
                Some("--backend") => {
                    options.engine = value
                        .to_str()
                        .and_then(Engine::from_cli)
                        .filter(|engine| matches!(engine, Engine::Vlc | Engine::MpcNative))
                        .ok_or("Use vlc or mpc-native for this comparison")?;
                }
                _ => return Err(format!("Unsupported option {key:?} {value:?}")),
            }
        }
        if options.path.is_empty() {
            return Err("Supply --open with the viewport test clip".into());
        }
        Ok(options)
    }

    fn record(&self, message: &str) {
        if !self.trace.is_empty()
            && let Ok(mut log) = OpenOptions::new()
                .create(true)
                .append(true)
                .open(&self.trace)
        {
            if let Some(time) = trace::stamp(true) {
                let _ = writeln!(log, "iced-qpc {time}");
            }
            let _ = writeln!(log, "{message}");
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
enum Message {
    Window(window::Id),
    Handle(Option<usize>),
    Tick,
    Resize(Size),
    Pointer(Option<Point>),
    Hold(bool),
    Activity,
    Unfocused,
    PlayPause,
    Back,
    Forward,
    Preview(Option<f64>),
    Seek(u64, f64),
    Volume(u32),
    VolumeBy(i32),
    Mute,
    F11,
    Fullscreen,
    Escape,
}

struct Session {
    hwnd: usize,
    player: Player,
    error: OnceCell<String>,
}

impl Session {
    fn open(hwnd: usize, options: &Options) -> Result<Self, String> {
        if !options.engine.available(&options.runtime, &options.worker) {
            return Err(format!(
                "{} is missing from this package",
                options.engine.label()
            ));
        }
        let player = Player::new(hwnd, &options.runtime, &options.worker)?;
        if !options.trace.is_empty() {
            player.trace(Path::new(&options.trace));
            options.record(&format!("window {} hwnd {hwnd:x}", std::process::id()));
        }
        if !player.open(Path::new(&options.path), options.engine) {
            return Err(player
                .poll()
                .and_then(|s| s.error())
                .unwrap_or_else(|| "Could not open this file".into()));
        }
        Ok(Self {
            hwnd,
            player,
            error: OnceCell::new(),
        })
    }
}

struct Probe {
    options: Options,
    window: Option<window::Id>,
    session: Option<Rc<Session>>,
    playback: PlaybackState,
    caption: caption::Caption,
    size: Size,
    pointer: Option<Point>,
    held: bool,
    scrub: Option<f64>,
    chrome: ChromeFrame,
    protected_until: Instant,
    fullscreen: bool,
    error: Option<String>,
}

impl Probe {
    fn new(options: Options) -> (Self, Task<Message>) {
        (
            Self {
                options,
                window: None,
                session: None,
                playback: PlaybackState::default(),
                caption: caption::Caption::default(),
                size: INITIAL_SIZE,
                pointer: None,
                held: false,
                scrub: None,
                chrome: ChromeFrame::default(),
                protected_until: Instant::now(),
                fullscreen: false,
                error: None,
            },
            window::oldest().map(|window| window.map_or(Message::Handle(None), Message::Window)),
        )
    }

    fn refresh(&mut self) -> Result<(), String> {
        let Some(session) = &self.session else {
            return Ok(());
        };
        let state = session.player.poll().ok_or("Could not poll playback")?;
        if state.generation != self.playback.generation || !state.can_seek() {
            self.scrub = None;
        }
        if self.playback.extent == 0 && state.extent != 0 {
            self.options.record(&format!(
                "video-ready {} {}",
                self.options.engine.id(),
                state.extent
            ));
        }
        self.playback = state;
        if self.options.engine == Engine::MpcNative {
            self.caption
                .update(if self.playback.video_source().is_some() {
                    session.player.subtitle()
                } else {
                    String::new()
                });
        }
        if let Some(e) = session.error.get() {
            return Err(e.clone());
        }
        if let Some(e) = self.playback.error() {
            return Err(e);
        }
        Ok(())
    }

    // Latch errors so a successful retry cannot hide a failed benchmark frame.
    fn fail(&mut self, error: String) {
        if self.error.is_none() {
            self.options.record(&format!("iced-error {error}"));
            eprintln!("{error}");
            self.error = Some(error);
        }
    }

    fn layout(&self, size: Size) -> TransportLayout {
        let maximized = self
            .session
            .as_ref()
            .is_some_and(|s| video::maximized(s.hwnd));
        TransportLayout::calculate(
            true,
            true,
            self.fullscreen,
            false,
            maximized,
            size.width.into(),
            size.height.into(),
        )
    }

    fn animate(&mut self, activity: bool) {
        let Some(session) = &self.session else { return };
        let over = self
            .pointer
            .is_some_and(|at| transport::contains(&self.layout(self.size), self.size, at));
        let protect = self.held
            || self.scrub.is_some()
            || self.error.is_some()
            || Instant::now() < self.protected_until;
        self.chrome = session.player.chrome(
            self.playback.playing() && self.playback.video_source().is_some(),
            protect,
            over,
            activity,
        );
    }

    fn update(&mut self, message: Message) -> Task<Message> {
        let activity = !matches!(
            message,
            Message::Tick | Message::Pointer(None) | Message::Unfocused
        );
        match message {
            Message::Window(id) => {
                self.window = Some(id);
                return window::run(id, |window| match window.window_handle().ok()?.as_raw() {
                    RawWindowHandle::Win32(handle) => Some(handle.hwnd.get() as usize),
                    _ => None,
                })
                .map(Message::Handle);
            }
            Message::Handle(Some(hwnd)) => {
                if self.session.is_none() {
                    match Session::open(hwnd, &self.options) {
                        Ok(session) => {
                            self.session = Some(Rc::new(session));
                            if let Err(e) = self.refresh() {
                                self.fail(e);
                            }
                        }
                        Err(e) => self.fail(e),
                    }
                }
            }
            Message::Handle(None) => self.fail("Missing window handle".into()),
            Message::Tick | Message::Resize(_) => {
                if let Message::Resize(size) = message {
                    self.size = size;
                    self.protected_until = self
                        .protected_until
                        .max(Instant::now() + Duration::from_millis(350));
                }
                if let Err(e) = self.refresh() {
                    self.fail(e);
                }
            }
            Message::Pointer(at) => self.pointer = at,
            Message::Hold(held) => self.held = held,
            Message::Unfocused => {
                self.held = false;
                self.pointer = None;
                self.scrub = None;
            }
            Message::Activity => {}
            Message::PlayPause => self.action(
                if self.playback.playing() {
                    Action::Pause
                } else {
                    Action::Play
                },
                0.,
            ),
            Message::Back if self.playback.can_seek() => self.action(Action::Back10, 0.),
            Message::Forward if self.playback.can_seek() => self.action(Action::Forward30, 0.),
            Message::Back | Message::Forward => {}
            Message::Preview(position) => self.scrub = position,
            Message::Seek(generation, position) => {
                self.scrub = None;
                if self.playback.can_seek() && generation == self.playback.generation {
                    self.action(Action::Seek, position);
                }
            }
            Message::Volume(volume) => self.action(Action::Volume, f64::from(volume)),
            Message::VolumeBy(step) => {
                let volume = self.playback.volume.saturating_add(step).clamp(0, 100);
                self.action(Action::Volume, volume.into());
            }
            Message::Mute => self.action(Action::Mute, f64::from(!self.playback.muted())),
            Message::F11 | Message::Fullscreen | Message::Escape
                if self.fullscreen || !matches!(message, Message::Escape) =>
            {
                if let Some(id) = self.window {
                    if message == Message::F11
                        && let Some(session) = &self.session
                    {
                        session.player.trace_f11();
                    }
                    self.scrub = None;
                    self.protected_until = Instant::now() + Duration::from_millis(500);
                    self.fullscreen = !self.fullscreen;
                    self.animate(true);
                    self.options.record("fullscreen-request");
                    return window::set_mode(
                        id,
                        if self.fullscreen {
                            window::Mode::Fullscreen
                        } else {
                            window::Mode::Windowed
                        },
                    );
                }
            }
            Message::Escape | Message::Fullscreen | Message::F11 => {}
        }
        self.animate(activity);
        Task::none()
    }

    fn action(&mut self, action: Action, value: f64) {
        if let Some(session) = &self.session {
            let accepted = session.player.command(action, value);
            if !self.options.trace.is_empty() {
                self.options
                    .record(&format!("command {action:?} {value} accepted {accepted}"));
            }
            if !accepted {
                self.fail(format!("Playback rejected {action:?}"));
            } else if let Err(e) = self.refresh() {
                self.fail(e);
            }
        }
    }

    fn view(&self) -> Element<'_> {
        let source = self.playback.video_source();
        let caption_revision = self.caption.revision();
        let background = Element::new(renderer::Frame {
            session: self.session.clone(),
            source,
            caption_revision,
            chrome: self.chrome,
            playing: self.playback.playing(),
            position: self.playback.position,
            volume: self.playback.volume,
            muted: self.playback.muted(),
        });
        if self.chrome.opacity == 0. && caption_revision.is_none() {
            return background;
        }
        let mut layers = stack![background];
        if self.chrome.opacity > 0. {
            layers = layers.push(responsive(|size| {
                transport::render(self, &self.layout(size))
            }));
        }
        // Keep the rail in the same widget-tree slot across cue changes.
        if let Some(source) = source
            && caption_revision.is_some()
        {
            layers = layers.push(responsive(move |size| {
                let placement = caption::Placement::new(
                    size.width,
                    size.height,
                    (source.width, source.height),
                    self.layout(size).footer_height as f32,
                );
                transport::caption(self.caption.text(), placement)
            }));
        }
        layers.into()
    }
}

#[derive(Clone, Copy, Debug, Hash, PartialEq, Eq)]
enum PollMode {
    Suspended,
    HiddenPlaying,
    Active,
    Animating,
}

fn poll_mode(
    has_session: bool,
    playback: &PlaybackState,
    chrome: &ChromeFrame,
    scrubbing: bool,
    needs_captions: bool,
) -> PollMode {
    if !has_session || playback.retired() {
        return PollMode::Suspended;
    }
    if chrome.animating() {
        return PollMode::Animating;
    }
    if playback.opening() || scrubbing {
        return PollMode::Active;
    }
    if playback.playing() {
        if chrome.opacity > 0.0 || needs_captions {
            PollMode::Active
        } else {
            PollMode::HiddenPlaying
        }
    } else {
        // Paused, ended, failed, or idle with settled controls: suspend timer to 0 Hz.
        // User input (keyboard, pointer, resize) immediately wakes update() via iced::event.
        PollMode::Suspended
    }
}

fn timer(mode: &PollMode) -> impl iced::futures::Stream<Item = Message> + use<> {
    let interval = match mode {
        PollMode::Animating => Duration::from_millis(12),
        PollMode::Active => Duration::from_millis(33),
        PollMode::HiddenPlaying => Duration::from_millis(250),
        PollMode::Suspended => Duration::from_secs(3600),
    };
    let (mut tx, rx) = iced::futures::channel::mpsc::channel(1);
    thread::spawn(move || {
        loop {
            thread::sleep(interval);
            if tx
                .try_send(Message::Tick)
                .is_err_and(|error| error.is_disconnected())
            {
                break;
            }
        }
    });
    rx
}

fn shortcut(key: keyboard::Key, repeat: bool, status: event::Status) -> Option<Message> {
    use keyboard::{Key, key::Named};
    match key {
        Key::Named(Named::F11) if !repeat => Some(Message::F11),
        Key::Named(Named::Escape) if !repeat => Some(Message::Escape),
        _ if status == event::Status::Captured => None,
        Key::Named(Named::Space) if !repeat => Some(Message::PlayPause),
        Key::Named(Named::ArrowLeft) => Some(Message::Back),
        Key::Named(Named::ArrowRight) => Some(Message::Forward),
        Key::Named(Named::ArrowUp) => Some(Message::VolumeBy(5)),
        Key::Named(Named::ArrowDown) => Some(Message::VolumeBy(-5)),
        Key::Character(s) if s.eq_ignore_ascii_case("m") && !repeat => Some(Message::Mute),
        _ if repeat => None,
        _ => Some(Message::Activity),
    }
}

fn subscription(probe: &Probe) -> Subscription<Message> {
    let events = event::listen_with(|event, status, _| match event {
        iced::Event::Window(window::Event::Resized(size) | window::Event::Opened { size, .. }) => {
            Some(Message::Resize(size))
        }
        iced::Event::Window(window::Event::Unfocused) => Some(Message::Unfocused),
        iced::Event::Mouse(mouse::Event::CursorMoved { position }) => {
            Some(Message::Pointer(Some(position)))
        }
        iced::Event::Mouse(mouse::Event::CursorLeft) => Some(Message::Pointer(None)),
        iced::Event::Mouse(mouse::Event::ButtonPressed(mouse::Button::Left))
        | iced::Event::Touch(iced::touch::Event::FingerPressed { .. }) => Some(Message::Hold(true)),
        iced::Event::Mouse(mouse::Event::ButtonReleased(mouse::Button::Left))
        | iced::Event::Touch(
            iced::touch::Event::FingerLifted { .. } | iced::touch::Event::FingerLost { .. },
        ) => Some(Message::Hold(false)),
        iced::Event::Keyboard(keyboard::Event::KeyPressed { key, repeat, .. }) => {
            shortcut(key, repeat, status)
        }
        _ => None,
    });
    let mode = poll_mode(
        probe.session.is_some(),
        &probe.playback,
        &probe.chrome,
        probe.scrub.is_some(),
        probe.options.engine == Engine::MpcNative,
    );
    if mode != PollMode::Suspended {
        Subscription::batch([events, Subscription::run_with(mode, timer)])
    } else {
        events
    }
}

#[test]
fn engine_override_keeps_the_shell_assets() {
    let bin = PathBuf::from(std::env::var_os("MEDIA_PLAYER_BRIDGE_DIR").unwrap());
    let runtime = std::env::var_os("MEDIA_PLAYER_TEST_MPC_RUNTIME")
        .map(PathBuf::from)
        .unwrap_or_else(|| bin.join("../../../mpc-components"));
    let options = Options::parse(
        &bin,
        [
            "--open".into(),
            "viewport-pattern.mp4".into(),
            "--backend".into(),
            "mpc-native".into(),
            "--runtime-root".into(),
            runtime.into_os_string(),
        ]
        .into_iter(),
    )
    .unwrap();
    assert!(options.engine.available(&options.runtime, &options.worker));
    assert!(!Engine::Mpc.available(&options.runtime, &options.worker));
    assert_eq!(options.assets, bin.join("reference-assets"));
    assert!(options.assets.join("MediaPlayerIcons.ttf").is_file());
}

fn main() -> iced::Result {
    let _apartment = video::Apartment::enter().expect("Could not initialize the window apartment");
    let options = Options::read().unwrap_or_else(|message| panic!("{message}"));
    let errors = options.clone();
    let icons = std::fs::read(options.assets.join("MediaPlayerIcons.ttf"))
        .expect("The local reference icon font is missing");
    iced::application(
        move || Probe::new(options.clone()),
        Probe::update,
        Probe::view,
    )
    .font(icons)
    .title(|probe: &Probe| match &probe.error {
        Some(error) => format!("{} · {error}", probe.options.title),
        None => probe.options.title.clone(),
    })
    .window(window::Settings {
        size: INITIAL_SIZE,
        min_size: Some(Size::new(420.0, 320.0)),
        position: window::Position::Centered,
        ..window::Settings::default()
    })
    .theme(Theme::Dark)
    .default_font(Font::with_name("Segoe UI"))
    .subscription(subscription)
    .run()
    .inspect_err(|error| errors.record(&format!("startup-error {error}")))
}

#[test]
fn shortcuts_honor_repeat_and_widget_capture() {
    use event::Status::{Captured, Ignored};
    use keyboard::{Key, key::Named};
    assert_eq!(
        shortcut(Key::Named(Named::F11), false, Captured),
        Some(Message::F11)
    );
    assert_eq!(
        shortcut(Key::Named(Named::Escape), false, Ignored),
        Some(Message::Escape)
    );
    for key in [Named::F11, Named::Escape, Named::Space] {
        assert!(shortcut(Key::Named(key), true, Ignored).is_none());
    }
    assert_eq!(
        shortcut(Key::Named(Named::Space), false, Ignored),
        Some(Message::PlayPause)
    );
    assert!(shortcut(Key::Named(Named::Space), false, Captured).is_none());
    assert_eq!(
        shortcut(Key::Named(Named::ArrowLeft), true, Ignored),
        Some(Message::Back)
    );
    assert_eq!(
        shortcut(Key::Named(Named::ArrowRight), true, Ignored),
        Some(Message::Forward)
    );
    assert!(shortcut(Key::Named(Named::ArrowDown), true, Captured).is_none());
}

#[test]
fn idle_and_paused_iced_sessions_suspend_polling() {
    let idle = PlaybackState::default();
    let settled = ChromeFrame::default();
    assert_eq!(
        poll_mode(false, &idle, &settled, false, false),
        PollMode::Suspended
    );
    assert_eq!(
        poll_mode(true, &idle, &settled, false, false),
        PollMode::Suspended
    );
}

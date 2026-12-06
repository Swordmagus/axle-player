#![windows_subsystem = "windows"]

mod transport;
mod video;

use iced::{
    Element, Font, Size, Subscription, Task, Theme, event, keyboard,
    window::{self, raw_window_handle::RawWindowHandle},
};
use media_player_client::{Action, Engine, PlaybackState, Player, TransportLayout};
use std::{
    ffi::OsString,
    path::{Path, PathBuf},
    thread,
    time::Duration,
};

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
}

#[derive(Debug, Clone)]
enum Message {
    Window(window::Id),
    Handle(Option<usize>),
    Tick,
    Resize,
    PlayPause,
    Back,
    Forward,
    Seek(f64),
    Volume(u32),
    Fullscreen,
    Escape,
}

// Drop fields in order. Detach the visual first, retire the controller,
// then release the UI thread's COM initialization.
struct Session {
    layer: video::Layer,
    player: Player,
    _apartment: video::Apartment,
}

impl Session {
    fn open(hwnd: usize, options: &Options) -> Result<Self, String> {
        if !options.engine.available(&options.runtime, &options.worker) {
            return Err(format!(
                "{} is missing from this package",
                options.engine.label()
            ));
        }
        let apartment = video::Apartment::enter().map_err(|e| e.to_string())?;
        let player = Player::new(hwnd, &options.runtime, &options.worker)?;
        let layer = video::Layer::new(hwnd).map_err(|e| e.to_string())?;
        if !options.trace.is_empty() {
            player.trace(Path::new(&options.trace));
        }
        if !player.open(Path::new(&options.path), options.engine) {
            return Err(player
                .poll()
                .and_then(|s| s.error())
                .unwrap_or_else(|| "Could not open this file".into()));
        }
        Ok(Self {
            layer,
            player,
            _apartment: apartment,
        })
    }
}

struct Probe {
    options: Options,
    window: Option<window::Id>,
    session: Option<Session>,
    playback: PlaybackState,
    layout: TransportLayout,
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
                layout: TransportLayout::calculate(true, true, false, false, false, 1386., 892.),
                fullscreen: false,
                error: None,
            },
            window::oldest().map(|window| window.map_or(Message::Handle(None), Message::Window)),
        )
    }

    fn refresh(&mut self) -> Result<(), String> {
        let Some(session) = self.session.as_mut() else {
            return Ok(());
        };
        self.playback = session.player.poll().ok_or("Could not poll playback")?;
        if let Some(layout) = session
            .layer
            .present(self.fullscreen, self.playback.video_source())
            .map_err(|e| format!("Could not present video ({e})"))?
        {
            self.layout = layout;
        }
        if let Some(e) = self.playback.error() {
            return Err(e);
        }
        Ok(())
    }

    // Latch errors so a successful retry cannot hide a failed benchmark frame.
    fn fail(&mut self, error: String) {
        if self.error.is_none() {
            eprintln!("{error}");
            self.error = Some(error);
        }
    }

    fn update(&mut self, message: Message) -> Task<Message> {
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
                        Ok(session) => self.session = Some(session),
                        Err(e) => self.fail(e),
                    }
                }
            }
            Message::Handle(None) => self.fail("Missing window handle".into()),
            Message::Tick | Message::Resize => {
                if let Err(e) = self.refresh() {
                    self.fail(e);
                }
            }
            Message::PlayPause => self.action(
                if self.playback.playing() {
                    Action::Pause
                } else {
                    Action::Play
                },
                0.,
            ),
            Message::Back => self.action(Action::Back10, 0.),
            Message::Forward => self.action(Action::Forward30, 0.),
            Message::Seek(position) => {
                if self.playback.can_seek() {
                    self.action(Action::Seek, position);
                }
            }
            Message::Volume(volume) => self.action(Action::Volume, f64::from(volume)),
            Message::Fullscreen | Message::Escape
                if self.fullscreen || matches!(message, Message::Fullscreen) =>
            {
                if let Some(id) = self.window {
                    if let Some(session) = &self.session {
                        session.player.trace_f11();
                    }
                    self.fullscreen = !self.fullscreen;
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
            Message::Escape => {}
            Message::Fullscreen => {}
        }
        Task::none()
    }

    fn action(&mut self, action: Action, value: f64) {
        if self
            .session
            .as_ref()
            .is_some_and(|s| !s.player.command(action, value))
        {
            self.fail(format!("Playback rejected {action:?}"));
        }
    }

    fn view(&self) -> Element<'_, Message> {
        transport::render(
            &self.playback,
            &self.layout,
            self.fullscreen,
            self.error.clone().unwrap_or_default(),
        )
    }
}

fn timer() -> impl iced::futures::Stream<Item = Message> {
    let (mut tx, rx) = iced::futures::channel::mpsc::channel(1);
    thread::spawn(move || {
        loop {
            thread::sleep(Duration::from_millis(33));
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

fn subscription(probe: &Probe) -> Subscription<Message> {
    let events = event::listen_with(|event, status, _| match event {
        iced::Event::Window(window::Event::Resized(_)) => Some(Message::Resize),
        iced::Event::Keyboard(keyboard::Event::KeyPressed {
            key, repeat: false, ..
        }) => {
            use keyboard::{Key, key::Named};
            match key {
                Key::Named(Named::F11) => Some(Message::Fullscreen),
                Key::Named(Named::Escape) => Some(Message::Escape),
                Key::Named(Named::Space) if status == event::Status::Ignored => {
                    Some(Message::PlayPause)
                }
                _ => None,
            }
        }
        _ => None,
    });
    if probe.session.is_some() {
        Subscription::batch([events, Subscription::run(timer)])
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
    let options = Options::read().unwrap_or_else(|message| panic!("{message}"));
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
        size: Size::new(1386.0, 892.0),
        min_size: Some(Size::new(420.0, 320.0)),
        position: window::Position::Centered,
        ..window::Settings::default()
    })
    .theme(Theme::Dark)
    .default_font(Font::with_name("Segoe UI"))
    .subscription(subscription)
    .run()
}

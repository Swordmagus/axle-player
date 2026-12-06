use std::{
    ffi::{OsStr, c_void},
    marker::PhantomData,
    os::windows::ffi::OsStrExt,
    path::{Path, PathBuf},
    ptr::{self, NonNull},
    rc::Rc,
    sync::Arc,
};

use anyhow::{Result, ensure};
use gpui::{RenderImage, SharedString};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Engine {
    Vlc,
    Mpc,
    MpcNative,
}

impl Engine {
    pub const ALL: [Self; 3] = [Self::Vlc, Self::MpcNative, Self::Mpc];

    pub fn available(self, runtime: &Path, worker: &Path) -> bool {
        let runtimes = runtime.join("runtimes");
        let mpc = runtimes.join("mpc-hc-x64");
        match self {
            Self::Vlc => worker.is_file() && runtimes.join("vlc-x64/libvlc.dll").is_file(),
            Self::Mpc => mpc.join("mpc-hc64.exe").is_file(),
            Self::MpcNative => [
                "LAVFilters64/LAVSplitter.ax",
                "LAVFilters64/LAVVideo.ax",
                "LAVFilters64/LAVAudio.ax",
                "MPCVR/MpcVideoRenderer64.ax",
            ]
            .iter()
            .all(|file| mpc.join(file).is_file()),
        }
    }

    pub fn id(self) -> &'static str {
        match self {
            Self::Vlc => "vlc",
            Self::Mpc => "mpc",
            Self::MpcNative => "directshow",
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Vlc => "VLC",
            Self::Mpc => "MPC-HC",
            Self::MpcNative => "MPC (LAV + MPC Video Renderer)",
        }
    }
}

#[derive(Clone, Copy, Debug)]
#[repr(u32)]
pub enum Action {
    Play,
    Pause,
    Stop,
    Seek,
    Back10,
    Forward30,
    Volume,
    Mute,
    Rate,
    AudioTrack,
    SubtitleTrack,
    SubtitleFile,
    Snapshot,
    NextFrame,
    PreviousChapter,
    NextChapter,
    RendererSettings,
    AudioDelay,
    SubtitleDelay,
}

#[derive(Clone, Debug, PartialEq)]
#[repr(C)]
pub struct PlaybackState {
    pub generation: u64,
    pub surface_generation: u64,
    pub surface: usize,
    pub position: f64,
    pub duration: f64,
    pub rate: f64,
    pub extent: u32,
    status: u32,
    pub capabilities: u32,
    pub volume: i32,
    muted: i32,
    retired: i32,
    error: [u16; 512],
}

impl Default for PlaybackState {
    fn default() -> Self {
        Self {
            generation: 0,
            surface_generation: 0,
            surface: 0,
            position: 0.0,
            duration: 0.0,
            rate: 1.0,
            extent: 0,
            status: 0,
            capabilities: 0,
            volume: 70,
            muted: 0,
            retired: 1,
            error: [0; 512],
        }
    }
}

impl PlaybackState {
    pub fn playing(&self) -> bool {
        self.status == 2
    }
    pub fn ready(&self) -> bool {
        self.status == 2 || self.status == 3
    }
    pub fn ended(&self) -> bool {
        self.status == 4
    }
    pub fn can_seek(&self) -> bool {
        self.ready() && self.duration.is_finite() && self.duration > 0.0
    }
    pub fn muted(&self) -> bool {
        self.muted != 0
    }
    pub fn retired(&self) -> bool {
        self.retired != 0
    }
    pub fn error(&self) -> Option<String> {
        let len = self
            .error
            .iter()
            .position(|unit| *unit == 0)
            .unwrap_or(self.error.len());
        (len != 0).then(|| String::from_utf16_lossy(&self.error[..len]))
    }
}

#[derive(Clone, Debug, Eq, PartialEq)]
pub struct Track {
    pub id: i32,
    pub label: SharedString,
    pub selected: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum NavigationKind {
    VideoTrack,
    Title,
    Chapter,
    DiscMenu,
}

#[derive(Clone, Copy)]
#[repr(i32)]
pub enum DiscAction {
    Activate,
    Up,
    Down,
    Left,
    Right,
    Open,
}

#[derive(Clone, Debug, Default, Eq, PartialEq)]
#[repr(C)]
struct NavigationState {
    generation: u64,
    title: i32,
    interactive: i32,
}

#[derive(Clone, Debug, Default, Eq, PartialEq)]
pub struct Navigation {
    state: NavigationState,
    tracks: [Vec<Track>; 3],
}

#[derive(Clone, Copy, PartialEq)]
#[repr(C)]
pub struct ChromeFrame {
    pub opacity: f32,
    interactive: u32,
    animating: u32,
}

impl Default for ChromeFrame {
    fn default() -> Self {
        Self {
            opacity: 1.0,
            interactive: 1,
            animating: 0,
        }
    }
}

impl ChromeFrame {
    pub fn interactive(self) -> bool {
        self.interactive != 0
    }
    pub fn animating(self) -> bool {
        self.animating != 0
    }
}

#[derive(Clone, Copy, Default, PartialEq)]
#[repr(C)]
pub struct LoopMarkers {
    pub start: f64,
    pub end: f64,
    has_start: u32,
    active: u32,
}

#[derive(Default)]
#[repr(C)]
struct SubtitlePicture {
    serial: u64,
    width: u32,
    height: u32,
}

pub struct CaptionRegion {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
    pub image: Arc<RenderImage>,
}

pub struct CaptionPicture {
    pub serial: u64,
    pub width: u32,
    pub height: u32,
    pub regions: Vec<CaptionRegion>,
}

unsafe extern "C" fn collect_image(
    output: *mut c_void,
    x: u32,
    y: u32,
    width: u32,
    height: u32,
    bytes: *const u8,
    length: usize,
) {
    let output = unsafe { &mut *output.cast::<Vec<CaptionRegion>>() };
    let bytes = unsafe { std::slice::from_raw_parts(bytes, length) };
    if let Some(image) = image::RgbaImage::from_raw(width, height, bytes.to_vec()) {
        output.push(CaptionRegion {
            x,
            y,
            width,
            height,
            image: Arc::new(RenderImage::new(vec![image::Frame::new(image)])),
        });
    }
}

impl LoopMarkers {
    pub fn has_start(self) -> bool {
        self.has_start != 0
    }
    pub fn active(self) -> bool {
        self.active != 0
    }
}

#[derive(Clone, Copy)]
#[repr(u32)]
pub enum LoopAction {
    Poll,
    SetStart,
    SetEnd,
    Clear,
}

#[derive(Clone, Copy, Default)]
#[repr(C)]
pub struct EqualizerConfig {
    pub enabled: i32,
    pub preamp: i32,
    pub bands: [i32; 10],
}

impl Navigation {
    pub fn tracks(&self, kind: NavigationKind) -> &[Track] {
        self.tracks.get(kind as usize).map_or(&[], Vec::as_slice)
    }

    pub fn interactive(&self) -> bool {
        self.has_menu() && self.state.title == self.state.interactive
    }

    pub fn has_menu(&self) -> bool {
        self.state.interactive >= 0
    }
}

#[derive(Debug, Default)]
#[repr(C)]
pub struct TransportLayout {
    pub footer_height: f64,
    pub bottom_inset: f64,
    pub timeline_inset: f64,
    pub clock_width: f64,
    pub title_inset: f64,
    pub title_size: f64,
    pub artwork_width: f64,
    pub play_size: f64,
    pub side_width: f64,
    pub center_width: f64,
    visible: u32,
}

impl TransportLayout {
    pub const TITLE: u32 = 1;
    pub const PROGRESS: u32 = 2;
    pub const SHUFFLE_REPEAT: u32 = 4;
    pub const ADJACENT: u32 = 8;
    pub const SKIP: u32 = 16;
    pub const WINDOW_BUTTONS: u32 = 32;
    pub const VOLUME: u32 = 64;
    pub const INFORMATION: u32 = 128;
    pub const ARTWORK: u32 = 256;
    pub const RIGHT_COMMANDS: u32 = 512;

    pub fn calculate(
        playback: bool,
        video: bool,
        full: bool,
        compact: bool,
        maximized: bool,
        width: f64,
        height: f64,
    ) -> Self {
        let mut layout = Self::default();
        unsafe {
            mp_layout(
                playback,
                video,
                full,
                compact,
                maximized,
                width,
                height,
                &mut layout,
            )
        };
        layout
    }

    pub fn shows(&self, flag: u32) -> bool {
        self.visible & flag != 0
    }
}

unsafe extern "C" {
    fn mp_create(window: *mut c_void, runtime: *const u16, worker: *const u16) -> *mut c_void;
    fn mp_destroy(player: *mut c_void);
    fn mp_open(player: *mut c_void, path: *const u16, engine: *const u16) -> bool;
    fn mp_open_disc(player: *mut c_void, path: *const u16, engine: *const u16) -> bool;
    fn mp_switch(player: *mut c_void, engine: *const u16) -> bool;
    fn mp_poll(player: *mut c_void, snapshot: *mut PlaybackState) -> bool;
    fn mp_action(player: *mut c_void, action: Action, value: f64, path: *const u16) -> bool;
    fn mp_tracks(
        player: *mut c_void,
        audio: bool,
        visit: unsafe extern "C" fn(*mut c_void, i32, *const u16, usize, bool),
        output: *mut c_void,
    );
    fn mp_subtitle(player: *mut c_void, text: *mut u16, capacity: usize) -> usize;
    fn mp_subtitle_picture(
        player: *mut c_void,
        current: u64,
        picture: *mut SubtitlePicture,
        visit: unsafe extern "C" fn(*mut c_void, u32, u32, u32, u32, *const u8, usize),
        output: *mut c_void,
    );
    fn mp_navigation(
        player: *mut c_void,
        state: *mut NavigationState,
        visit: unsafe extern "C" fn(*mut c_void, u32, i32, *const u16, usize, bool),
        output: *mut c_void,
    ) -> bool;
    fn mp_navigate(
        player: *mut c_void,
        generation: u64,
        kind: NavigationKind,
        id: i32,
        title: i32,
    ) -> bool;
    fn mp_chrome(
        player: *mut c_void,
        eligible: bool,
        protect: bool,
        pointer_over: bool,
        activity: bool,
        out: *mut ChromeFrame,
    );
    fn mp_set_window_pin(player: *mut c_void, pinned: bool) -> bool;
    fn mp_apply_equalizer(
        player: *mut c_void,
        generation: u64,
        equalizer: *const EqualizerConfig,
    ) -> bool;
    fn mp_poll_equalizer(player: *mut c_void, generation: u64) -> i32;
    fn mp_recent_media(
        root: *const u16,
        opened: *const u16,
        visit: unsafe extern "C" fn(*mut c_void, *const u16, usize),
        output: *mut c_void,
    ) -> bool;
    fn mp_thumbnail(
        file: *const u16,
        size: u32,
        visit: unsafe extern "C" fn(*mut c_void, u32, u32, u32, u32, *const u8, usize),
        output: *mut c_void,
    ) -> bool;
    fn mp_parse_time(text: *const u16, duration: f64, seconds: *mut f64) -> bool;
    fn mp_loop(player: *mut c_void, action: LoopAction, result: *mut LoopMarkers) -> bool;
    fn mp_shutdown(player: *mut c_void);
    fn mp_trace(player: *mut c_void, path: *const u16);
    fn mp_trace_f11(player: *mut c_void);
    fn mp_ring_palette(state: u32, out: *mut RingPalette);
    fn mp_layout(
        video_surface: bool,
        video_track: bool,
        fullscreen: bool,
        compact: bool,
        maximized: bool,
        width: f64,
        height: f64,
        output: *mut TransportLayout,
    );
}

#[derive(Default)]
#[repr(C)]
pub struct RingPalette {
    pub colors: [u32; 7],
    pub offsets: [f32; 7],
    pub start_y: f32,
    pub end_y: f32,
    pub count: u32,
    pub background: u32,
}

impl RingPalette {
    pub fn reference(state: usize) -> Self {
        let mut palette = Self::default();
        unsafe { mp_ring_palette(state as u32, &mut palette) };
        palette
    }
}

fn wide(value: impl AsRef<OsStr>) -> Vec<u16> {
    value
        .as_ref()
        .encode_wide()
        .chain(std::iter::once(0))
        .collect()
}

pub struct Player {
    handle: NonNull<c_void>,
    // The native message handler and controller belong to GPUI's UI thread.
    _ui_thread: PhantomData<Rc<()>>,
}

impl Player {
    pub fn new(window: usize, runtime: &Path, worker: &Path) -> Result<Self> {
        ensure!(
            runtime.join("runtimes").is_dir(),
            "The playback runtimes are missing"
        );
        let runtime = wide(runtime);
        let worker = wide(worker);
        let handle = unsafe { mp_create(window as *mut c_void, runtime.as_ptr(), worker.as_ptr()) };
        Ok(Self {
            handle: NonNull::new(handle)
                .ok_or_else(|| anyhow::anyhow!("Could not initialize playback"))?,
            _ui_thread: PhantomData,
        })
    }

    pub fn open(&self, path: &Path, engine: Engine) -> bool {
        unsafe {
            mp_open(
                self.handle.as_ptr(),
                wide(path).as_ptr(),
                wide(engine.id()).as_ptr(),
            )
        }
    }

    pub fn open_disc(&self, path: &Path, engine: Engine) -> bool {
        unsafe {
            mp_open_disc(
                self.handle.as_ptr(),
                wide(path).as_ptr(),
                wide(engine.id()).as_ptr(),
            )
        }
    }

    pub fn change_engine(&self, engine: Engine) -> bool {
        unsafe { mp_switch(self.handle.as_ptr(), wide(engine.id()).as_ptr()) }
    }

    pub fn poll(&self) -> Option<PlaybackState> {
        let mut state = PlaybackState::default();
        unsafe { mp_poll(self.handle.as_ptr(), &mut state) }.then_some(state)
    }

    pub fn command(&self, action: Action, value: f64) -> bool {
        unsafe { mp_action(self.handle.as_ptr(), action, value, ptr::null()) }
    }

    pub fn command_with_path(&self, action: Action, path: &Path) -> bool {
        unsafe { mp_action(self.handle.as_ptr(), action, 0.0, wide(path).as_ptr()) }
    }

    pub fn tracks(&self, audio: bool) -> Vec<Track> {
        unsafe extern "C" fn collect(
            output: *mut c_void,
            id: i32,
            text: *const u16,
            len: usize,
            selected: bool,
        ) {
            let (tracks, label) = unsafe {
                (
                    &mut *output.cast::<Vec<Track>>(),
                    std::slice::from_raw_parts(text, len),
                )
            };
            tracks.push(Track {
                id,
                label: String::from_utf16_lossy(label).into(),
                selected,
            });
        }
        let mut tracks = Vec::new();
        unsafe {
            mp_tracks(
                self.handle.as_ptr(),
                audio,
                collect,
                (&raw mut tracks).cast(),
            )
        };
        tracks
    }

    pub fn subtitle(&self) -> SharedString {
        let mut text = [0u16; 4096];
        let length = unsafe { mp_subtitle(self.handle.as_ptr(), text.as_mut_ptr(), text.len()) };
        String::from_utf16_lossy(&text[..length.min(text.len())]).into()
    }

    pub fn bitmap_subtitle(&self, current: u64) -> Option<Option<CaptionPicture>> {
        let mut picture = SubtitlePicture::default();
        let mut regions: Vec<CaptionRegion> = Vec::new();
        unsafe {
            mp_subtitle_picture(
                self.handle.as_ptr(),
                current,
                &mut picture,
                collect_image,
                (&raw mut regions).cast(),
            );
        }
        (picture.serial != current).then(|| {
            (picture.serial != 0 && !regions.is_empty()).then_some(CaptionPicture {
                serial: picture.serial,
                width: picture.width,
                height: picture.height,
                regions,
            })
        })
    }

    pub fn navigation(&self) -> Option<Navigation> {
        unsafe extern "C" fn collect(
            output: *mut c_void,
            group: u32,
            id: i32,
            text: *const u16,
            len: usize,
            selected: bool,
        ) {
            let groups = unsafe { &mut *output.cast::<[Vec<Track>; 3]>() };
            if let Some(tracks) = groups.get_mut(group as usize) {
                let label = unsafe { std::slice::from_raw_parts(text, len) };
                tracks.push(Track {
                    id,
                    label: String::from_utf16_lossy(label).into(),
                    selected,
                });
            }
        }
        let mut choices = Navigation::default();
        unsafe {
            mp_navigation(
                self.handle.as_ptr(),
                &mut choices.state,
                collect,
                (&raw mut choices.tracks).cast(),
            )
        }
        .then_some(choices)
    }

    pub fn navigate(&self, choices: &Navigation, kind: NavigationKind, id: i32) -> bool {
        unsafe {
            mp_navigate(
                self.handle.as_ptr(),
                choices.state.generation,
                kind,
                id,
                choices.state.title,
            )
        }
    }

    pub fn chrome(
        &self,
        eligible: bool,
        protect: bool,
        pointer_over: bool,
        activity: bool,
    ) -> ChromeFrame {
        let mut frame = ChromeFrame::default();
        unsafe {
            mp_chrome(
                self.handle.as_ptr(),
                eligible,
                protect,
                pointer_over,
                activity,
                &mut frame,
            )
        };
        frame
    }

    pub fn request_shutdown(&self) {
        unsafe { mp_shutdown(self.handle.as_ptr()) }
    }

    pub fn set_window_pin(&self, pinned: bool) -> bool {
        unsafe { mp_set_window_pin(self.handle.as_ptr(), pinned) }
    }

    pub fn apply_equalizer(&self, generation: u64, equalizer: &EqualizerConfig) -> bool {
        unsafe { mp_apply_equalizer(self.handle.as_ptr(), generation, equalizer) }
    }

    pub fn equalizer_result(&self, generation: u64) -> Option<bool> {
        match unsafe { mp_poll_equalizer(self.handle.as_ptr(), generation) } {
            0 => None,
            1 => Some(true),
            _ => Some(false),
        }
    }

    pub fn recent_media(root: &Path, opened: Option<&Path>) -> Vec<PathBuf> {
        unsafe extern "C" fn visit(output: *mut c_void, value: *const u16, length: usize) {
            use std::os::windows::ffi::OsStringExt;
            let paths = unsafe { &mut *output.cast::<Vec<PathBuf>>() };
            let value = unsafe { std::slice::from_raw_parts(value, length) };
            paths.push(std::ffi::OsString::from_wide(value).into());
        }
        let root = wide(root);
        let opened = opened.map(wide);
        let mut paths: Vec<PathBuf> = Vec::new();
        unsafe {
            mp_recent_media(
                root.as_ptr(),
                opened.as_ref().map_or(ptr::null(), |path| path.as_ptr()),
                visit,
                (&raw mut paths).cast(),
            );
        }
        paths
    }

    pub fn thumbnail(path: &Path) -> Option<Arc<RenderImage>> {
        let mut images: Vec<CaptionRegion> = Vec::new();
        let path = wide(path);
        unsafe { mp_thumbnail(path.as_ptr(), 224, collect_image, (&raw mut images).cast()) }
            .then(|| images.pop().map(|region| region.image))
            .flatten()
    }

    pub fn loop_action(&self, action: LoopAction, markers: &mut LoopMarkers) -> bool {
        unsafe { mp_loop(self.handle.as_ptr(), action, markers) }
    }

    pub fn parse_time(text: &str, duration: f64) -> Option<f64> {
        let text = wide(OsStr::new(text));
        let mut seconds = 0.0;
        unsafe { mp_parse_time(text.as_ptr(), duration, &mut seconds) }.then_some(seconds)
    }

    pub fn trace(&self, path: &Path) {
        unsafe { mp_trace(self.handle.as_ptr(), wide(path).as_ptr()) }
    }

    pub fn trace_f11(&self) {
        unsafe { mp_trace_f11(self.handle.as_ptr()) }
    }
}

impl Drop for Player {
    fn drop(&mut self) {
        unsafe { mp_destroy(self.handle.as_ptr()) }
    }
}

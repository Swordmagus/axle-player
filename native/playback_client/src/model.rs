use crate::ffi::{mp_compiled_adapters, mp_layout, mp_ring_palette};
use axle_core::{EngineKind, RtxPolicy, RtxStatusFlags, RtxToggleState};
use std::{
    mem::{align_of, offset_of, size_of},
    path::Path,
};

#[cfg(test)]
#[path = "contract_tests.rs"]
mod contract_tests;

/// Bitmask of backend adapters compiled into `MediaPlayer.PlaybackBridge.dll` (`BUG-039 / A11`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct CompiledAdapters(pub u32);

impl CompiledAdapters {
    pub const DIRECTSHOW: u32 = 1 << 0;
    pub const VLC: u32 = 1 << 1;
    pub const MPV: u32 = 1 << 2;
    pub const MPC_COMPAT: u32 = 1 << 3;

    pub const fn directshow(self) -> bool {
        (self.0 & Self::DIRECTSHOW) != 0
    }

    pub const fn vlc(self) -> bool {
        (self.0 & Self::VLC) != 0
    }

    pub const fn mpv(self) -> bool {
        (self.0 & Self::MPV) != 0
    }

    pub const fn mpc_compat(self) -> bool {
        (self.0 & Self::MPC_COMPAT) != 0
    }

    pub const fn contains(self, engine: Engine) -> bool {
        match engine {
            Engine::MpcNative => self.directshow(),
            Engine::Vlc => self.vlc(),
            Engine::Mpv => self.mpv(),
            Engine::Mpc => self.mpc_compat(),
        }
    }
}

/// Query which backend adapters were compiled into the linked bridge DLL.
pub fn compiled_adapters() -> CompiledAdapters {
    // SAFETY: mp_compiled_adapters reads only compile-time constants and takes no pointers.
    CompiledAdapters(unsafe { mp_compiled_adapters() })
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Engine {
    Mpv,
    Vlc,
    Mpc,
    MpcNative,
}

impl From<Engine> for EngineKind {
    fn from(value: Engine) -> Self {
        match value {
            Engine::Mpv => Self::Mpv,
            Engine::Vlc => Self::Vlc,
            Engine::Mpc => Self::MpcCompat,
            Engine::MpcNative => Self::MpcNative,
        }
    }
}

impl From<EngineKind> for Engine {
    fn from(value: EngineKind) -> Self {
        match value {
            EngineKind::Mpv => Self::Mpv,
            EngineKind::Vlc => Self::Vlc,
            EngineKind::MpcCompat => Self::Mpc,
            EngineKind::MpcNative => Self::MpcNative,
        }
    }
}

impl Engine {
    pub const ALL: [Self; 4] = [Self::Mpv, Self::Vlc, Self::MpcNative, Self::Mpc];

    /// The command-line spelling for the in-process graph differs from the controller id.
    pub fn from_cli(id: &str) -> Option<Self> {
        match id {
            "mpv" => Some(Self::Mpv),
            "vlc" => Some(Self::Vlc),
            "mpc-native" => Some(Self::MpcNative),
            "mpc" => Some(Self::Mpc),
            _ => None,
        }
    }

    pub fn available(self, runtime: &Path, worker: &Path) -> bool {
        let runtimes = runtime.join("runtimes");
        let mpc = runtimes.join("mpc-hc-x64");
        match self {
            Self::Mpv => runtimes.join("mpv-x64/libmpv-2.dll").is_file(),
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
            Self::Mpv => "mpv",
            Self::Vlc => "vlc",
            Self::Mpc => "mpc",
            Self::MpcNative => "directshow",
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            Self::Mpv => "libmpv (gpu-next)",
            Self::Vlc => "VLC",
            Self::Mpc => "MPC-HC",
            Self::MpcNative => "MPC (LAV + MPC Video Renderer)",
        }
    }

    pub fn supports_rtx_vsr(self) -> bool {
        RtxPolicy::engine_supported(self.into())
    }
}

#[derive(Clone, Copy, Debug)]
#[repr(u32)]
pub enum Action {
    Play = 0,
    Pause = 1,
    Stop = 2,
    Seek = 3,
    Back10 = 4,
    Forward30 = 5,
    Volume = 6,
    Mute = 7,
    Rate = 8,
    AudioTrack = 9,
    SubtitleTrack = 10,
    SubtitleFile = 11,
    Snapshot = 12,
    NextFrame = 13,
    PreviousChapter = 14,
    NextChapter = 15,
    RendererSettings = 16,
    AudioDelay = 17,
    SubtitleDelay = 18,
    RtxSuperResolution = 19,
}

const _: () = assert!(size_of::<Action>() == 4);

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
    capabilities: u32,
    pub volume: i32,
    muted: i32,
    retired: i32,
    error: [u16; 512],
}

// Compile-time ABI layout checks matching `ui_gpui/bridge.h` (`BUG-005`).
const _: () = {
    assert!(size_of::<PlaybackState>() == 1096);
    assert!(align_of::<PlaybackState>() == 8);
    assert!(offset_of!(PlaybackState, position) == 24);
    assert!(offset_of!(PlaybackState, extent) == 48);
    assert!(offset_of!(PlaybackState, volume) == 60);
    assert!(offset_of!(PlaybackState, error) == 72);
};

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

/// Feature bits returned by mp_poll. Media readiness is a separate condition.
#[derive(Clone, Copy, Debug)]
#[repr(u32)]
pub enum Capability {
    ExternalSubtitles = 1,
    Snapshot = 2,
    FrameStep = 4,
    Chapters = 8,
    TimingDelays = 16,
    RendererSettings = 32,
    Equalizer = 64,
    RtxAvailable = 128,
    RtxRequested = 256,
    RtxConfigured = 512,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DelayTarget {
    Audio,
    Subtitle,
}

impl DelayTarget {
    pub fn available(self, engine: Engine, state: &PlaybackState) -> bool {
        state.ready()
            && !state.retired()
            && state.supports(Capability::TimingDelays)
            && (self == Self::Subtitle || engine != Engine::MpcNative)
    }

    pub(crate) fn action(self) -> Action {
        match self {
            Self::Audio => Action::AudioDelay,
            Self::Subtitle => Action::SubtitleDelay,
        }
    }

    /// Keep the complete signed integer range of the native timing command.
    pub fn parse_ms(input: &str) -> Option<i32> {
        input.trim_matches([' ', '\t', '\r', '\n']).parse().ok()
    }
}

/// Borrowed composition handle and the dimensions for this surface generation.
/// Do not close the handle or retain it after the underlying surface is retired.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Surface {
    pub handle: usize,
    pub generation: u64,
    pub width: u32,
    pub height: u32,
}

impl PlaybackState {
    pub fn supports(&self, feature: Capability) -> bool {
        self.capabilities & feature as u32 != 0
    }

    /// Unified toggle-only RTX VSR state shared by `Mpv`, `MpcNative`, and `Vlc`.
    /// Returns `RtxToggleState::Hidden` whenever unsupported or driver VSR is disabled.
    pub fn rtx_toggle_state(&self, engine: Engine) -> RtxToggleState {
        let flags = RtxStatusFlags((self.capabilities >> 7) & 7);
        let active_video = self.ready()
            && !self.retired()
            && (self.video_source().is_some() || engine == Engine::Mpv);
        RtxPolicy::evaluate(engine.into(), flags, active_video)
    }

    pub fn video_source(&self) -> Option<Surface> {
        let width = self.extent >> 16;
        let height = self.extent & 0xffff;
        ((self.ready() || self.opening())
            && !self.retired()
            && self.surface != 0
            && width != 0
            && height != 0)
            .then_some(Surface {
                handle: self.surface,
                generation: self.surface_generation,
                width,
                height,
            })
    }

    pub fn opening(&self) -> bool {
        self.status == 1
    }

    pub fn playing(&self) -> bool {
        self.status == 2
    }
    pub fn ready(&self) -> bool {
        self.status == 2 || self.status == 3
    }
    pub fn ended(&self) -> bool {
        self.status == 4
    }
    pub fn failed(&self) -> bool {
        self.status == 5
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
    pub label: String,
    pub selected: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum NavigationKind {
    VideoTrack = 0,
    Title = 1,
    Chapter = 2,
    DiscMenu = 3,
}

#[derive(Clone, Copy)]
#[repr(i32)]
pub enum DiscAction {
    Activate = 0,
    Up = 1,
    Down = 2,
    Left = 3,
    Right = 4,
    Open = 5,
    Popup = 6,
}

/// The only live inputs accepted by the native preview boundary.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u32)]
pub enum CaptureSource {
    Camera = 1,
    Screen = 2,
}

#[derive(Clone, Debug, Default, Eq, PartialEq)]
#[repr(C)]
pub(crate) struct NavigationState {
    pub(crate) generation: u64,
    pub(crate) title: i32,
    interactive: i32,
}

const _: () = {
    assert!(size_of::<NavigationState>() == 16);
    assert!(align_of::<NavigationState>() == 8);
    assert!(offset_of!(NavigationState, title) == 8);
};

#[derive(Clone, Debug, Default, Eq, PartialEq)]
pub struct Navigation {
    pub(crate) state: NavigationState,
    pub(crate) tracks: [Vec<Track>; 3],
}

#[derive(Clone, Copy, PartialEq)]
#[repr(C)]
pub struct ChromeFrame {
    pub opacity: f32,
    interactive: u32,
    animating: u32,
}

const _: () = {
    assert!(size_of::<ChromeFrame>() == 12);
    assert!(align_of::<ChromeFrame>() == 4);
    assert!(offset_of!(ChromeFrame, interactive) == 4);
};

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

const _: () = {
    assert!(size_of::<LoopMarkers>() == 24);
    assert!(align_of::<LoopMarkers>() == 8);
    assert!(offset_of!(LoopMarkers, has_start) == 16);
};

#[derive(Default)]
#[repr(C)]
pub(crate) struct SubtitlePicture {
    pub(crate) serial: u64,
    pub(crate) width: u32,
    pub(crate) height: u32,
}

const _: () = {
    assert!(size_of::<SubtitlePicture>() == 16);
    assert!(align_of::<SubtitlePicture>() == 8);
    assert!(offset_of!(SubtitlePicture, width) == 8);
};

/// Native subtitle and thumbnail pixels are tightly packed BGRA.
pub struct BitmapRegion {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
    pub bgra: Vec<u8>,
}

impl BitmapRegion {
    /// Convert in place for renderers that accept RGBA. Alpha stays unchanged.
    pub fn into_rgba(mut self) -> Vec<u8> {
        for pixel in self.bgra.as_chunks_mut::<4>().0 {
            pixel.swap(0, 2);
        }
        self.bgra
    }
}

pub struct BitmapSubtitle {
    pub serial: u64,
    pub width: u32,
    pub height: u32,
    pub regions: Vec<BitmapRegion>,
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
    Poll = 0,
    SetStart = 1,
    SetEnd = 2,
    Clear = 3,
}

#[derive(Clone, Copy, Default)]
#[repr(C)]
pub struct EqualizerConfig {
    pub enabled: i32,
    pub preamp: i32,
    pub bands: [i32; 10],
}

const _: () = {
    assert!(size_of::<EqualizerConfig>() == 48);
    assert!(align_of::<EqualizerConfig>() == 4);
    assert!(offset_of!(EqualizerConfig, bands) == 8);
};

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

const _: () = {
    assert!(size_of::<TransportLayout>() == 88);
    assert!(align_of::<TransportLayout>() == 8);
    assert!(offset_of!(TransportLayout, visible) == 80);
};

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
        // SAFETY: the destination is a live, exclusive repr(C) layout for the
        // duration of this synchronous native calculation. No pointer escapes.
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

const _: () = {
    assert!(size_of::<RingPalette>() == 72);
    assert!(align_of::<RingPalette>() == 4);
    assert!(offset_of!(RingPalette, offsets) == 28);
    assert!(offset_of!(RingPalette, count) == 64);
};

impl RingPalette {
    pub fn reference(state: usize) -> Self {
        let mut palette = Self::default();
        // SAFETY: the native routine writes a single initialized repr(C)
        // palette. State is a bounded palette index, never an address.
        unsafe { mp_ring_palette(state.min(2) as u32, &mut palette) };
        palette
    }
}

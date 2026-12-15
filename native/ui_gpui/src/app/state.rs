//! Application state types, command enum, and MediaApp struct definition.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::{
    cell::RefCell,
    collections::HashMap,
    path::{Path, PathBuf},
    rc::Rc,
    sync::Arc,
    time::{Duration, Instant},
};

use gpui::{Bounds, FocusHandle, Pixels, RenderImage, ScrollHandle, SharedString};
use media_player_client::library::Sort;
use media_player_client::queue::{EndOfItem, PlayQueue, Repeat};
use media_player_client::routing::Route;

use crate::{
    appearance::{Appearance, CaptionStyle, Theme},
    browser::{self, Browser, LibraryCard, PlaylistAction, PlaylistRow, SettingsSection},
    bug_report, controls, dialogs, menu_bar, navigation, open_media, overlay,
    playback::{
        Action, CaptionSlot, ChromeFrame, DelayTarget, Engine, EqualizerConfig, LoopAction,
        LoopMarkers, Navigation, NavigationKind, PlaybackState, Player, Track,
    },
    profile, search,
    source_route::RouteWork,
    thumbnail_cache, timeline_scrub, transport_flyout,
};

use super::{Options, polling::WakeHandle};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(crate) enum Page {
    #[default]
    Home,
    Music,
    Videos,
    Queue,
    Playlists,
    Settings,
}

impl Page {
    pub(crate) fn title(self) -> &'static str {
        match self {
            Self::Home => "Home",
            Self::Music => "Music library",
            Self::Videos => "Video library",
            Self::Queue => "Play queue",
            Self::Playlists => "Playlists",
            Self::Settings => "Settings",
        }
    }

    pub(crate) fn heading(self) -> &'static str {
        match self {
            Self::Music => "Music",
            Self::Videos => "Video",
            _ => self.title(),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub(crate) enum Menu {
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
    pub(crate) fn in_titlebar(self) -> bool {
        menu_bar::heading(self).is_some()
    }
}

#[derive(Clone, Copy)]
pub(crate) struct OpenPane {
    pub(crate) menu: Menu,
    pub(crate) selected: Option<usize>,
    pub(crate) generation: u64,
    pub(crate) opened_at: Instant,
}

#[derive(Clone, Copy)]
pub(crate) struct MenuParent {
    pub(crate) menu: Menu,
    pub(crate) row: usize,
    pub(crate) generation: u64,
    pub(crate) opened_at: Instant,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum Picker {
    Media(open_media::Browse),
    Files,
    Folder,
    Subtitle,
    Dvd,
    LibraryMusic,
    LibraryVideo,
    PlaylistFiles,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum EntryKind {
    Network,
    Time,
    Playlist,
    Delay(DelayTarget),
}

pub(crate) struct Entry {
    pub(crate) kind: EntryKind,
    pub(crate) generation: u64,
    pub(crate) edit: search::SearchEdit,
    pub(crate) error: bool,
}

pub(crate) struct EqualizerPanel {
    pub(crate) generation: u64,
    pub(crate) settings: EqualizerConfig,
    pub(crate) advanced: bool,
    pub(crate) linked: bool,
    pub(crate) preset_open: bool,
    pub(crate) drag_lane: Option<usize>,
    pub(crate) pending: bool,
    pub(crate) error: bool,
}

impl EqualizerPanel {
    pub(crate) fn band_limit(&self) -> i32 {
        if self.advanced || self.settings.bands.iter().any(|gain| gain.abs() > 12) {
            20
        } else {
            12
        }
    }

    pub(crate) fn set_gain(&mut self, lane: usize, gain: i32) {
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
pub(crate) struct FullscreenProbe {
    pub(crate) original: Option<gpui::Size<Pixels>>,
    pub(crate) next: Option<Instant>,
    pub(crate) toggles: usize,
    pub(crate) observations: Vec<String>,
}

#[derive(Clone, Copy)]
pub(crate) enum Command {
    Media(open_media::Action),
    ToggleMenu(Menu),
    ToggleMenuBar,
    Submenu(Menu),
    MenuItem(Menu, usize, u64),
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
    DismissError,
    PlayPause,
    Native(Action, f64),
    Rtx(u64, bool),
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
    RemoveLibraryFolder(bool, browser::LocationRow),
    LibrarySort(Sort),
    VideoFolders(bool),
    ShowFolder(Option<browser::LocationRow>),
    BrowseVideoFolder(LibraryCard),
    UpVideoFolder,
    ToggleSelected(LibraryCard),
    SelectAllVisible,
    ClearSelection,
    PlayLibrary(bool),
    LibraryProperties,
    QueueSelection(bool),
    AddSelectionToPlaylist(PlaylistRow),
    ClearQueue,
    PlayQueueItem(browser::QueueRow),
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
pub(crate) struct ThumbnailRequests {
    pub(crate) visible: Vec<PathBuf>,
    pub(crate) active: Vec<(u64, PathBuf)>,
    pub(crate) epoch: u64,
    pub(crate) deferred: bool,
    pub(crate) started: u64,
    pub(crate) stale: u64,
}

impl ThumbnailRequests {
    pub(crate) const MAX_VISIBLE: usize = 96;
    pub(crate) const MAX_CACHED: usize = 128;

    pub(crate) fn next<'a, V>(&'a self, cache: &HashMap<PathBuf, V>) -> Option<&'a PathBuf> {
        if self.active.len() >= 2 {
            return None;
        }
        self.visible.iter().find(|path| {
            !cache.contains_key(*path) && !self.active.iter().any(|(_, active)| active == *path)
        })
    }

    pub(crate) fn complete(&mut self, epoch: u64, path: &Path) -> bool {
        let Some(slot) = self
            .active
            .iter()
            .position(|(id, active)| *id == epoch && active == path)
        else {
            return false;
        };
        self.active.swap_remove(slot);
        let wanted = self.epoch == epoch && self.visible.iter().any(|wanted| wanted == path);
        if !wanted {
            self.stale = self.stale.saturating_add(1);
        }
        wanted
    }
}

pub(crate) struct VolumeRequest {
    pub(crate) percent: i32,
    pub(crate) generation: u64,
    pub(crate) deadline: Instant,
}

impl VolumeRequest {
    // An asynchronous backend may report the preceding volume during a drag.
    // After release, a missing acknowledgement yields to the actual backend.
    pub(crate) const ACK_TIMEOUT: Duration = Duration::from_secs(1);
}

pub(crate) type MenuAnchors = Rc<RefCell<HashMap<Menu, (gpui::Size<Pixels>, Bounds<Pixels>)>>>;

pub(crate) struct MediaApp {
    pub(crate) wake: WakeHandle,
    pub(crate) backend_wake_active: bool,
    pub(crate) reports: bug_report::Reporter,
    pub(crate) report_folder_focus: FocusHandle,
    pub(crate) options: Arc<Options>,
    pub(crate) player: Option<Player>,
    pub(crate) hwnd: usize,
    pub(crate) state: PlaybackState,
    pub(crate) error: Option<SharedString>,
    pub(crate) engine: Engine,
    pub(crate) pinned_engine: Option<Engine>,
    pub(crate) opening_route: Option<(u64, Route)>,
    pub(crate) pending_open: Option<profile::Opening>,
    pub(crate) profile_writer: profile::Writer,
    pub(crate) subtitle_cursor: u64,
    pub(crate) route_work: RouteWork,
    pub(crate) mpc_runtime_ready: bool,
    pub(crate) current: Option<PathBuf>,
    pub(crate) disc: bool,
    pub(crate) title: SharedString,
    pub(crate) recent: Vec<PathBuf>,
    pub(crate) appearance: Appearance,
    pub(crate) browser: Browser,
    pub(crate) page_animation: u64,
    pub(crate) navigation_motion: Option<navigation::Motion>,
    pub(crate) thumbnails: HashMap<PathBuf, Option<Arc<RenderImage>>>,
    pub(crate) thumbnail_requests: ThumbnailRequests,
    pub(crate) thumbnail_policy: thumbnail_cache::Policy,
    pub(crate) queue: PlayQueue,
    pub(crate) end_of_item: EndOfItem,
    pub(crate) focus: FocusHandle,
    pub(crate) title_focus: FocusHandle,
    pub(crate) transport_focus: FocusHandle,
    pub(crate) menu: Option<Menu>,
    pub(crate) show_menu_bar: bool,
    pub(crate) menu_bar: menu_bar::BarState,
    pub(crate) menu_parents: Vec<MenuParent>,
    pub(crate) transport_windows: transport_flyout::Windows,
    pub(crate) menu_index: Option<usize>,
    pub(crate) menu_generation: u64,
    pub(crate) menu_opened_at: Instant,
    pub(crate) menu_session: u64,
    pub(crate) menu_focus: FocusHandle,
    pub(crate) menu_return_focus: Option<FocusHandle>,
    pub(crate) menu_anchors: MenuAnchors,
    pub(crate) menu_scrolls: RefCell<HashMap<Menu, ScrollHandle>>,
    pub(crate) open_request: u64,
    pub(crate) import_cancel: Option<Arc<std::sync::atomic::AtomicBool>>,
    pub(crate) poll_counts: (Instant, u32, u32),
    pub(crate) format_trace: Option<(u64, Instant, u8)>,
    pub(crate) picker_open: bool,
    pub(crate) menu_tracks: Vec<(bool, Track)>,
    pub(crate) pending_tracks: [Option<transport_flyout::TrackChange>; 2],
    pub(crate) rendered_subtitle: SharedString,
    pub(crate) bitmap_subtitle: CaptionSlot,
    pub(crate) subtitle_delay: Option<i32>,
    pub(crate) audio_delay: Option<i32>,
    pub(crate) pinned: bool,
    pub(crate) volume_grab_offset: Option<f32>,
    pub(crate) volume_request: Option<VolumeRequest>,
    pub(crate) thumb_motion: [controls::ThumbMotion; 2],
    pub(crate) loop_markers: LoopMarkers,
    pub(crate) bookmarks: HashMap<PathBuf, Vec<f64>>,
    pub(crate) entry: Option<Entry>,
    pub(crate) open_media: Option<open_media::Panel>,
    pub(crate) entry_focus: FocusHandle,
    pub(crate) equalizer: Option<EqualizerPanel>,
    pub(crate) equalizer_focus: FocusHandle,
    pub(crate) properties: Option<dialogs::Properties>,
    pub(crate) properties_focus: FocusHandle,
    pub(crate) confirmed_equalizer: Option<(u64, EqualizerConfig)>,
    pub(crate) library_query: String,
    pub(crate) search_edit: search::SearchEdit,
    pub(crate) search_focus: FocusHandle,
    pub(crate) playlist_add_focus: FocusHandle,
    pub(crate) navigation: Option<Navigation>,
    pub(crate) next_navigation: Instant,
    pub(crate) page: Page,
    pub(crate) now_playing: bool,
    pub(crate) compact_restore: Option<gpui::Size<Pixels>>,
    pub(crate) repeat: Repeat,
    pub(crate) sidebar_open: bool,
    pub(crate) closing: bool,
    pub(crate) play_hovered: bool,
    pub(crate) play_pressed: bool,
    pub(crate) scrub: Option<timeline_scrub::Scrub>,
    pub(crate) chrome: ChromeFrame,
    pub(crate) overlay: overlay::Overlay,
    pub(crate) chrome_activity: bool,
    pub(crate) chrome_keyboard: bool,
    pub(crate) chrome_geometry: Option<(gpui::Size<Pixels>, bool)>,
    pub(crate) chrome_protected_until: Instant,
    pub(crate) chrome_trace: Option<(bool, bool, bool, bool, bool)>,
    pub(crate) fullscreen_probe: Option<FullscreenProbe>,
}

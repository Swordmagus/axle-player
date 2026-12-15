//! Single-source-of-truth typed CommandRegistry, generation-checked execution gates,
//! shortcut resolution, and MediaApp command handlers (A01, A02, BUG-034).
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use super::*;
use gpui::{Context, Window, px, size};
use std::time::{Duration, Instant};

pub(crate) const SESSION_CHANGED: &str = "The media changed. Reopen this menu.";

/// Context bitmask flags documenting every UI surface where a command is legal.
pub(crate) mod ctx_flags {
    pub const TITLEBAR: u16 = 1 << 0;
    pub const OVERFLOW: u16 = 1 << 1;
    pub const TRANSPORT: u16 = 1 << 2;
    pub const FLYOUT: u16 = 1 << 3;
    pub const KEYBOARD: u16 = 1 << 4;
    pub const LIBRARY: u16 = 1 << 5;
    pub const DIALOG: u16 = 1 << 6;
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum MenuRole {
    Action,
    Submenu,
    Choice,
    Toggle,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum EngineLegality {
    Any,
    SupportsRtxVsr,
    MpcNativeOnly,
    NonMpcNative,
    RequiresVlc,
    RequiresDvdRoute,
    RequiresCaptureRoute,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum LifecycleGate {
    Always,
    AlwaysBlocked(&'static str),
    PlayPauseRule,
    StopRule,
    RequiresMedia,
    RequiresReadyMedia,
    RequiresReadySeek,
    RequiresReadyVideo,
    RequiresReadyDisc,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub(crate) enum CommandId {
    OpenFiles,
    OpenFolder,
    OpenDvd,
    OpenNetwork,
    OpenMultipleFiles,
    OpenDiscDialog,
    OpenCaptureDialog,
    OpenRecent,
    SavePlaylist,
    Properties,
    CloseProperties,
    BugReports,
    OpenReportFolder,
    DismissError,
    PlayPause,
    Stop,
    Previous,
    Next,
    SkipBack10,
    SkipForward30,
    Seek,
    GoTo,
    NextFrame,
    Rate,
    VolumeDelta,
    Mute,
    PreviousChapter,
    NextChapter,
    RendererSettings,
    RtxSuperResolution,
    SelectTrack,
    CaptionStyle,
    SubtitleFile,
    SaveSnapshot,
    Equalizer,
    EqualizerEdit,
    AudioTimingMenu,
    SubtitleTimingMenu,
    EnterAudioDelay,
    EnterSubtitleDelay,
    TimingAudioDelay,
    TimingSubtitleDelay,
    LoopSet,
    LoopClear,
    AddBookmark,
    SeekBookmark,
    ClearBookmarks,
    Shuffle,
    Repeat,
    NavigateDisc,
    NavigateChapter,
    NavigateVideoTrack,
    Fullscreen,
    Mini,
    Pin,
    ToggleMenuBar,
    ShowPlaying,
    TogglePlaying,
    Page,
    EngineSelect,
    CastUnavailable,
    LaunchOriginalTool,
    ToggleMenu,
    SubmenuSpeed,
    SubmenuBookmarks,
    SubmenuAbRepeat,
    SubmenuAudioTracks,
    SubmenuSubtitleTracks,
    SubmenuSubtitleStyles,
    SubmenuVideoTracks,
    SubmenuDiscTitles,
    SubmenuChapters,
    SubmenuDisc,
    SubmenuGeneric,
    BackMenu,
    MenuItem,
    LibraryAction,
    SettingsAction,
    EntryAction,
    MediaDialogAction,
    SidebarToggle,
    Search,
    ClearSearch,
    Close,
}

#[derive(Clone, Copy, Debug)]
pub(crate) struct CommandSpec {
    #[allow(dead_code)]
    pub id: CommandId,
    pub label: &'static str,
    pub shortcut: &'static str,
    pub open_shortcut: &'static str,
    pub icon: Option<&'static str>,
    pub help: &'static str,
    #[allow(dead_code)]
    pub contexts: u16,
    pub engine_legality: EngineLegality,
    pub capability: Option<Capability>,
    pub lifecycle: LifecycleGate,
    pub generation_gated: bool,
    pub role: MenuRole,
}

/// Complete snapshot of playback and shell state used by CommandRegistry for
/// uniform availability, shortcut resolution, and generation validation.
#[derive(Clone, Copy, Debug)]
pub(crate) struct CommandContext {
    pub generation: u64,
    pub engine: Engine,
    pub has_vlc: bool,
    pub has_dvd_route: bool,
    pub has_capture_route: bool,
    pub media: bool,
    pub queued: bool,
    pub ready: bool,
    pub playing: bool,
    pub opening: bool,
    pub seek: bool,
    pub video: bool,
    pub disc: bool,
    pub bluray: bool,
    pub has_disc_menu: bool,
    pub interactive_disc: bool,
    pub fullscreen: bool,
    pub mini: bool,
    pub muted: bool,
    pub shuffled: bool,
    pub show_menu_bar: bool,
    pub now_playing: bool,
    pub capabilities: u32,
}

impl CommandContext {
    pub(crate) fn from_view(view: &MediaApp, fullscreen: bool) -> Self {
        let state = &view.state;
        Self {
            generation: state.generation,
            engine: view.engine,
            has_vlc: view.options.engines.contains(&Engine::Vlc),
            has_dvd_route: view.route_for(SourceKind::Dvd).is_some(),
            has_capture_route: view.route_for(SourceKind::Capture).is_some(),
            media: view.current.is_some(),
            queued: !view.queue.is_empty(),
            ready: state.ready() && !state.retired(),
            playing: state.playing() && !state.retired(),
            opening: state.opening() && !state.retired(),
            seek: state.can_seek(),
            video: state.extent != 0
                || view.current.as_deref().and_then(media_extension) == Some(true),
            disc: view.disc,
            bluray: view.is_bluray(),
            has_disc_menu: view.navigation.as_ref().is_some_and(Navigation::has_menu),
            interactive_disc: view.disc_keys_enabled(),
            fullscreen,
            mini: view.mini_player(fullscreen),
            muted: state.muted(),
            shuffled: view.queue.shuffled(),
            show_menu_bar: view.show_menu_bar,
            now_playing: view.now_playing,
            capabilities: capability_mask(state),
        }
    }

    pub(crate) fn supports(&self, capability: Capability) -> bool {
        self.capabilities & (capability as u32) != 0
    }
}

pub(crate) fn capability_mask(state: &PlaybackState) -> u32 {
    const ALL: [Capability; 10] = [
        Capability::ExternalSubtitles,
        Capability::Snapshot,
        Capability::FrameStep,
        Capability::Chapters,
        Capability::TimingDelays,
        Capability::RendererSettings,
        Capability::Equalizer,
        Capability::RtxAvailable,
        Capability::RtxRequested,
        Capability::RtxConfigured,
    ];
    let mut bits = 0u32;
    for cap in ALL {
        if state.supports(cap) {
            bits |= cap as u32;
        }
    }
    bits
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(crate) struct ShortcutModifiers {
    pub control: bool,
    pub shift: bool,
    pub alt: bool,
    pub platform: bool,
}

impl From<&gpui::Modifiers> for ShortcutModifiers {
    fn from(m: &gpui::Modifiers) -> Self {
        Self {
            control: m.control,
            shift: m.shift,
            alt: m.alt,
            platform: m.platform,
        }
    }
}

/// Typed static menu item entry (replaces ad-hoc tuple menu providers — A02).
#[derive(Clone, Copy)]
pub(crate) struct MenuSlot {
    pub command: Command,
    pub label: Option<&'static str>,
}

impl MenuSlot {
    pub(crate) const fn standard(command: Command) -> Self {
        Self { command, label: None }
    }

    pub(crate) const fn labeled(command: Command, label: &'static str) -> Self {
        Self { command, label: Some(label) }
    }
}

pub(crate) struct CommandRegistry;

impl CommandRegistry {
    /// NVIDIA RTX Video Super Resolution toggle is supported on all native/modern
    /// playback engines (`Engine::Mpv`, `Engine::MpcNative`, `Engine::Vlc`) and
    /// excluded on the legacy external `Engine::Mpc` wrapper.
    pub(crate) fn engine_supports_rtx_vsr(engine: Engine) -> bool {
        engine.supports_rtx_vsr()
    }

    /// Toggle-only RTX VSR command (quality stays exclusively in NVIDIA App).
    pub(crate) fn vsr_toggle(generation: u64, configured: bool, requested: bool) -> Command {
        Command::Rtx(generation, !(configured || requested))
    }

    pub(crate) fn id_of(command: Command) -> CommandId {
        use crate::open_media::{Action as MediaAction, Tab};
        use Command as C;
        match command {
            C::OpenFiles => CommandId::OpenFiles,
            C::OpenFolder => CommandId::OpenFolder,
            C::OpenDvd => CommandId::OpenDvd,
            C::OpenNetwork => CommandId::OpenNetwork,
            C::Media(MediaAction::Show(Tab::Files)) => CommandId::OpenMultipleFiles,
            C::Media(MediaAction::Show(Tab::Disc)) => CommandId::OpenDiscDialog,
            C::Media(MediaAction::Show(Tab::Capture)) => CommandId::OpenCaptureDialog,
            C::Media(_) => CommandId::MediaDialogAction,
            C::OpenRecent(_) => CommandId::OpenRecent,
            C::SavePlaylist => CommandId::SavePlaylist,
            C::Properties => CommandId::Properties,
            C::CloseProperties => CommandId::CloseProperties,
            C::BugReports => CommandId::BugReports,
            C::OpenReportFolder => CommandId::OpenReportFolder,
            C::DismissError => CommandId::DismissError,
            C::PlayPause => CommandId::PlayPause,
            C::Native(Action::Stop, _) => CommandId::Stop,
            C::Previous => CommandId::Previous,
            C::Next => CommandId::Next,
            C::Native(Action::Back10, _) => CommandId::SkipBack10,
            C::Native(Action::Forward30, _) => CommandId::SkipForward30,
            C::Native(Action::Seek, _) => CommandId::Seek,
            C::GoTo => CommandId::GoTo,
            C::Native(Action::NextFrame, _) => CommandId::NextFrame,
            C::Native(Action::Rate, _) => CommandId::Rate,
            C::VolumeDelta(_) => CommandId::VolumeDelta,
            C::Native(Action::Mute, _) => CommandId::Mute,
            C::Native(Action::PreviousChapter, _) => CommandId::PreviousChapter,
            C::Native(Action::NextChapter, _) => CommandId::NextChapter,
            C::Native(Action::RendererSettings, _) => CommandId::RendererSettings,
            C::Native(..) => CommandId::PlayPause,
            C::Rtx(..) => CommandId::RtxSuperResolution,
            C::SelectTrack(..) => CommandId::SelectTrack,
            C::CaptionStyle(_) => CommandId::CaptionStyle,
            C::SubtitleFile => CommandId::SubtitleFile,
            C::SaveSnapshot => CommandId::SaveSnapshot,
            C::Equalizer => CommandId::Equalizer,
            C::EqToggle | C::EqGain(..) | C::EqLink | C::EqAdvanced | C::EqPreset
            | C::EqReset | C::EqApply | C::EqClose => CommandId::EqualizerEdit,
            C::Submenu(Menu::AudioTiming) => CommandId::AudioTimingMenu,
            C::Submenu(Menu::SubtitleTiming) => CommandId::SubtitleTimingMenu,
            C::Submenu(Menu::Speed) => CommandId::SubmenuSpeed,
            C::Submenu(Menu::Bookmarks) => CommandId::SubmenuBookmarks,
            C::Submenu(Menu::AbRepeat) => CommandId::SubmenuAbRepeat,
            C::Submenu(Menu::AudioTracks) => CommandId::SubmenuAudioTracks,
            C::Submenu(Menu::SubtitleTracks) => CommandId::SubmenuSubtitleTracks,
            C::Submenu(Menu::SubtitleStyles) => CommandId::SubmenuSubtitleStyles,
            C::Submenu(Menu::VideoTracks) => CommandId::SubmenuVideoTracks,
            C::Submenu(Menu::DiscTitles) => CommandId::SubmenuDiscTitles,
            C::Submenu(Menu::Chapters) => CommandId::SubmenuChapters,
            C::Submenu(Menu::Disc) => CommandId::SubmenuDisc,
            C::Submenu(_) => CommandId::SubmenuGeneric,
            C::EnterDelay(DelayTarget::Audio) => CommandId::EnterAudioDelay,
            C::EnterDelay(DelayTarget::Subtitle) => CommandId::EnterSubtitleDelay,
            C::TimingDelay(DelayTarget::Audio, _) => CommandId::TimingAudioDelay,
            C::TimingDelay(DelayTarget::Subtitle, _) => CommandId::TimingSubtitleDelay,
            C::Loop(LoopAction::SetStart | LoopAction::SetEnd) => CommandId::LoopSet,
            C::Loop(_) => CommandId::LoopClear,
            C::AddBookmark => CommandId::AddBookmark,
            C::SeekBookmark(_) => CommandId::SeekBookmark,
            C::ClearBookmarks => CommandId::ClearBookmarks,
            C::Shuffle => CommandId::Shuffle,
            C::Repeat => CommandId::Repeat,
            C::Navigate(NavigationKind::Title | NavigationKind::DiscMenu, _) => {
                CommandId::NavigateDisc
            }
            C::Navigate(NavigationKind::Chapter, _) => CommandId::NavigateChapter,
            C::Navigate(NavigationKind::VideoTrack, _) => CommandId::NavigateVideoTrack,
            C::Fullscreen => CommandId::Fullscreen,
            C::Mini => CommandId::Mini,
            C::Pin => CommandId::Pin,
            C::ToggleMenuBar => CommandId::ToggleMenuBar,
            C::ShowPlaying => CommandId::ShowPlaying,
            C::TogglePlaying => CommandId::TogglePlaying,
            C::Page(_) => CommandId::Page,
            C::Engine(_) => CommandId::EngineSelect,
            C::CastUnavailable => CommandId::CastUnavailable,
            C::LaunchOriginalTool(_) => CommandId::LaunchOriginalTool,
            C::ToggleMenu(_) => CommandId::ToggleMenu,
            C::BackMenu => CommandId::BackMenu,
            C::MenuItem(..) => CommandId::MenuItem,
            C::SubmitEntry | C::CancelEntry => CommandId::EntryAction,
            C::ToggleSidebar => CommandId::SidebarToggle,
            C::Search => CommandId::Search,
            C::ClearSearch => CommandId::ClearSearch,
            C::Theme(_) | C::Accent(_) | C::SettingsSection(_) | C::RefreshLibraries
            | C::RememberRecent | C::LibraryFolder(_) | C::RemoveLibraryFolder(..) => {
                CommandId::SettingsAction
            }
            C::LibrarySort(_) | C::VideoFolders(_) | C::ShowFolder(_) | C::BrowseVideoFolder(_)
            | C::UpVideoFolder | C::ToggleSelected(_) | C::SelectAllVisible | C::ClearSelection
            | C::PlayLibrary(_) | C::LibraryProperties | C::QueueSelection(_)
            | C::AddSelectionToPlaylist(_) | C::ClearQueue | C::PlayQueueItem(_)
            | C::CreatePlaylist(_) | C::Playlist(..) | C::PlayLibraryCard(_)
            | C::QueueLibraryCard(..) => CommandId::LibraryAction,
            C::Close => CommandId::Close,
        }
    }

    pub(crate) const fn spec(id: CommandId) -> CommandSpec {
        use ctx_flags::*;
        use EngineLegality as E;
        use LifecycleGate as L;
        use MenuRole as R;
        #[allow(clippy::too_many_arguments)]
        const fn mk(
            id: CommandId,
            label: &'static str,
            shortcut: &'static str,
            open_shortcut: &'static str,
            icon: Option<&'static str>,
            help: &'static str,
            contexts: u16,
            engine_legality: EngineLegality,
            capability: Option<Capability>,
            lifecycle: LifecycleGate,
            generation_gated: bool,
            role: MenuRole,
        ) -> CommandSpec {
            CommandSpec {
                id,
                label,
                shortcut,
                open_shortcut,
                icon,
                help,
                contexts,
                engine_legality,
                capability,
                lifecycle,
                generation_gated,
                role,
            }
        }
        match id {
            CommandId::OpenFiles => mk(id, "Open file(s)…", "Ctrl+O", "F", Some("\u{e8e5}"), "Browse for local media", TITLEBAR | FLYOUT | KEYBOARD | LIBRARY, E::Any, None, L::Always, false, R::Action),
            CommandId::OpenFolder => mk(id, "Open folder…", "", "O", Some("\u{e8b7}"), "Play media in a folder", TITLEBAR | FLYOUT | LIBRARY, E::Any, None, L::Always, false, R::Action),
            CommandId::OpenDvd => mk(id, "Open DVD folder…", "", "", Some("\u{e958}"), "Browse for a DVD video folder", TITLEBAR | FLYOUT, E::RequiresDvdRoute, None, L::Always, false, R::Action),
            CommandId::OpenNetwork => mk(id, "Open network stream…", "Ctrl+U", "U", Some("\u{e774}"), "Play a stream from an address", TITLEBAR | FLYOUT | KEYBOARD, E::RequiresVlc, None, L::Always, false, R::Action),
            CommandId::OpenMultipleFiles => mk(id, "Open multiple files…", "Ctrl+Shift+O", "", None, "Arrange files and add subtitles", TITLEBAR | FLYOUT | KEYBOARD, E::Any, None, L::Always, false, R::Action),
            CommandId::OpenDiscDialog => mk(id, "Open disc…", "Ctrl+D", "", None, "Blu-ray, DVD, audio CD or video CD", TITLEBAR | FLYOUT | KEYBOARD, E::RequiresDvdRoute, None, L::Always, false, R::Action),
            CommandId::OpenCaptureDialog => mk(id, "Open capture device…", "Ctrl+Shift+C", "", None, "Preview a camera or your desktop", TITLEBAR | FLYOUT | KEYBOARD, E::RequiresCaptureRoute, None, L::Always, false, R::Action),
            CommandId::OpenRecent => mk(id, "Open recent media", "", "", Some("\u{e81c}"), "", TITLEBAR, E::Any, None, L::Always, false, R::Action),
            CommandId::SavePlaylist => mk(id, "Save queue as playlist…", "", "", None, "", TITLEBAR, E::Any, None, L::Always, false, R::Action),
            CommandId::Properties => mk(id, "Media properties", "", "", Some("\u{e946}"), "", TITLEBAR | OVERFLOW, E::Any, None, L::RequiresMedia, true, R::Action),
            CommandId::CloseProperties => mk(id, "Close", "", "", None, "", DIALOG, E::Any, None, L::Always, false, R::Action),
            CommandId::BugReports => mk(id, "Bug reports", "", "", Some("\u{e946}"), "", TITLEBAR | LIBRARY, E::Any, None, L::Always, false, R::Action),
            CommandId::OpenReportFolder => mk(id, "Open report folder", "", "", None, "", DIALOG, E::Any, None, L::Always, false, R::Action),
            CommandId::DismissError => mk(id, "Dismiss error", "", "", None, "", DIALOG, E::Any, None, L::Always, false, R::Action),
            CommandId::PlayPause => mk(id, "Play", "Space", "", Some("\u{e768}"), "", TITLEBAR | TRANSPORT | KEYBOARD, E::Any, None, L::PlayPauseRule, true, R::Action),
            CommandId::Stop => mk(id, "Stop", "", "", Some("\u{e71a}"), "", TITLEBAR | TRANSPORT, E::Any, None, L::StopRule, true, R::Action),
            CommandId::Previous => mk(id, "Previous", "", "", Some("\u{e892}"), "", TITLEBAR | TRANSPORT, E::Any, None, L::Always, true, R::Action),
            CommandId::Next => mk(id, "Next", "", "", Some("\u{e893}"), "", TITLEBAR | TRANSPORT, E::Any, None, L::Always, true, R::Action),
            CommandId::SkipBack10 => mk(id, "Back 10 seconds", "←", "", Some("\u{ed3c}"), "", TITLEBAR | TRANSPORT | KEYBOARD, E::Any, None, L::RequiresReadySeek, true, R::Action),
            CommandId::SkipForward30 => mk(id, "Forward 30 seconds", "→", "", Some("\u{ed3d}"), "", TITLEBAR | TRANSPORT | KEYBOARD, E::Any, None, L::RequiresReadySeek, true, R::Action),
            CommandId::Seek => mk(id, "Seek", "", "", None, "", TRANSPORT, E::Any, None, L::RequiresReadySeek, true, R::Action),
            CommandId::GoTo => mk(id, "Go to time…", "Ctrl+G", "", None, "", TITLEBAR | KEYBOARD, E::Any, None, L::RequiresReadySeek, true, R::Action),
            CommandId::NextFrame => mk(id, "Next frame", "E", "", None, "", TITLEBAR | KEYBOARD, E::Any, Some(Capability::FrameStep), L::RequiresReadyMedia, true, R::Action),
            CommandId::Rate => mk(id, "Speed", "", "", None, "", TITLEBAR | OVERFLOW | FLYOUT, E::Any, None, L::RequiresReadyMedia, true, R::Choice),
            CommandId::VolumeDelta => mk(id, "Volume", "", "", None, "", TITLEBAR | KEYBOARD, E::Any, None, L::RequiresReadyMedia, true, R::Action),
            CommandId::Mute => mk(id, "Mute", "M", "", Some("\u{e74f}"), "", TITLEBAR | TRANSPORT | KEYBOARD, E::Any, None, L::Always, true, R::Action),
            CommandId::PreviousChapter => mk(id, "Previous chapter", "", "", None, "", TITLEBAR, E::Any, Some(Capability::Chapters), L::RequiresReadyMedia, true, R::Action),
            CommandId::NextChapter => mk(id, "Next chapter", "", "", None, "", TITLEBAR, E::Any, Some(Capability::Chapters), L::RequiresReadyMedia, true, R::Action),
            CommandId::RendererSettings => mk(id, "Renderer settings…", "", "", Some("\u{e714}"), "", TITLEBAR | OVERFLOW, E::Any, Some(Capability::RendererSettings), L::RequiresReadyVideo, true, R::Action),
            CommandId::RtxSuperResolution => mk(id, "NVIDIA RTX Video Super Resolution", "", "", None, "", TITLEBAR | TRANSPORT, E::SupportsRtxVsr, Some(Capability::RtxAvailable), L::RequiresReadyMedia, true, R::Toggle),
            CommandId::SelectTrack => mk(id, "Select track", "", "", None, "", TITLEBAR | FLYOUT, E::Any, None, L::RequiresReadyMedia, true, R::Choice),
            CommandId::CaptionStyle => mk(id, "Caption style", "", "", None, "", TITLEBAR, E::MpcNativeOnly, None, L::Always, false, R::Choice),
            CommandId::SubtitleFile => mk(id, "Add subtitle file…", "", "", Some("\u{ed1e}"), "", TITLEBAR | FLYOUT, E::Any, Some(Capability::ExternalSubtitles), L::RequiresReadyMedia, true, R::Action),
            CommandId::SaveSnapshot => mk(id, "Save video snapshot…", "", "", Some("\u{e722}"), "", TITLEBAR, E::Any, Some(Capability::Snapshot), L::RequiresReadyMedia, true, R::Action),
            CommandId::Equalizer => mk(id, "Equalizer", "", "", None, "", TITLEBAR | OVERFLOW, E::Any, Some(Capability::Equalizer), L::RequiresReadyMedia, true, R::Action),
            CommandId::EqualizerEdit => mk(id, "Equalizer edit", "", "", None, "", DIALOG, E::Any, None, L::Always, false, R::Action),
            CommandId::AudioTimingMenu => mk(id, "Synchronization…", "", "", None, "", TITLEBAR, E::NonMpcNative, Some(Capability::TimingDelays), L::RequiresReadyMedia, true, R::Submenu),
            CommandId::SubtitleTimingMenu => mk(id, "Synchronization…", "", "", None, "", TITLEBAR, E::Any, Some(Capability::TimingDelays), L::RequiresReadyMedia, true, R::Submenu),
            CommandId::EnterAudioDelay => mk(id, "Enter delay…", "", "", None, "", TITLEBAR, E::NonMpcNative, Some(Capability::TimingDelays), L::RequiresReadyMedia, true, R::Action),
            CommandId::EnterSubtitleDelay => mk(id, "Enter delay…", "", "", None, "", TITLEBAR, E::Any, Some(Capability::TimingDelays), L::RequiresReadyMedia, true, R::Action),
            CommandId::TimingAudioDelay => mk(id, "Audio timing", "", "", None, "", TITLEBAR, E::NonMpcNative, Some(Capability::TimingDelays), L::RequiresReadyMedia, true, R::Action),
            CommandId::TimingSubtitleDelay => mk(id, "Subtitle timing", "", "", None, "", TITLEBAR, E::Any, Some(Capability::TimingDelays), L::RequiresReadyMedia, true, R::Action),
            CommandId::LoopSet => mk(id, "A–B repeat", "", "", None, "", TITLEBAR, E::Any, None, L::RequiresReadySeek, true, R::Action),
            CommandId::LoopClear => mk(id, "Clear A–B repeat", "", "", None, "", TITLEBAR, E::Any, None, L::Always, true, R::Action),
            CommandId::AddBookmark => mk(id, "Add bookmark", "", "", None, "", TITLEBAR, E::Any, None, L::RequiresReadySeek, true, R::Action),
            CommandId::SeekBookmark => mk(id, "Seek bookmark", "", "", None, "", TITLEBAR, E::Any, None, L::RequiresReadySeek, true, R::Action),
            CommandId::ClearBookmarks => mk(id, "Clear bookmarks", "", "", None, "", TITLEBAR, E::Any, None, L::Always, true, R::Action),
            CommandId::Shuffle => mk(id, "Shuffle", "", "", None, "", TITLEBAR | TRANSPORT, E::Any, None, L::Always, false, R::Action),
            CommandId::Repeat => mk(id, "Cycle repeat mode", "", "", None, "", TITLEBAR | TRANSPORT, E::Any, None, L::Always, false, R::Action),
            CommandId::NavigateDisc => mk(id, "Disc navigation", "", "", None, "", TITLEBAR | TRANSPORT | KEYBOARD, E::Any, None, L::RequiresReadyDisc, true, R::Action),
            CommandId::NavigateChapter => mk(id, "Chapter", "", "", None, "", TITLEBAR, E::Any, Some(Capability::Chapters), L::RequiresReadyMedia, true, R::Choice),
            CommandId::NavigateVideoTrack => mk(id, "Video track", "", "", None, "", TITLEBAR, E::Any, None, L::RequiresReadyMedia, true, R::Choice),
            CommandId::Fullscreen => mk(id, "Fullscreen", "F11", "", Some("\u{e740}"), "", TITLEBAR | TRANSPORT | KEYBOARD, E::Any, None, L::Always, false, R::Action),
            CommandId::Mini => mk(id, "Mini player", "", "", Some("\u{ee49}"), "", TITLEBAR | TRANSPORT | KEYBOARD, E::Any, None, L::Always, false, R::Action),
            CommandId::Pin => mk(id, "Always on top", "", "", None, "", TITLEBAR, E::Any, None, L::Always, false, R::Toggle),
            CommandId::ToggleMenuBar => mk(id, "Hide menu bar", "", "", None, "", TITLEBAR, E::Any, None, L::Always, false, R::Action),
            CommandId::ShowPlaying => mk(id, "Now playing", "", "", None, "", TITLEBAR | TRANSPORT, E::Any, None, L::RequiresMedia, false, R::Action),
            CommandId::TogglePlaying => mk(id, "Back", "", "", None, "", TITLEBAR, E::Any, None, L::Always, false, R::Action),
            CommandId::Page => mk(id, "Page", "", "", None, "", TITLEBAR | LIBRARY, E::Any, None, L::Always, false, R::Action),
            CommandId::EngineSelect => mk(id, "Playback engine", "", "", None, "", TITLEBAR | LIBRARY, E::Any, None, L::Always, false, R::Choice),
            CommandId::CastUnavailable => mk(id, "Cast to device", "", "", Some("\u{ec15}"), "", OVERFLOW, E::Any, None, L::AlwaysBlocked("Casting is unavailable in this build."), false, R::Action),
            CommandId::LaunchOriginalTool => mk(id, "Original tool", "", "", None, "", OVERFLOW | FLYOUT, E::Any, None, L::Always, false, R::Action),
            CommandId::ToggleMenu => mk(id, "Menu", "", "", None, "", TITLEBAR | TRANSPORT | LIBRARY, E::Any, None, L::Always, false, R::Action),
            CommandId::SubmenuSpeed => mk(id, "Speed", "", "", Some("\u{ec57}"), "", TITLEBAR | OVERFLOW, E::Any, None, L::RequiresReadyMedia, true, R::Submenu),
            CommandId::SubmenuBookmarks => mk(id, "Bookmarks", "", "", None, "", TITLEBAR, E::Any, None, L::RequiresReadySeek, true, R::Submenu),
            CommandId::SubmenuAbRepeat => mk(id, "A–B repeat", "", "", None, "", TITLEBAR, E::Any, None, L::Always, true, R::Submenu),
            CommandId::SubmenuAudioTracks => mk(id, "Audio track", "", "", None, "", TITLEBAR | FLYOUT, E::Any, None, L::RequiresReadyMedia, true, R::Submenu),
            CommandId::SubmenuSubtitleTracks => mk(id, "Subtitle track", "", "", Some("\u{ed1e}"), "", TITLEBAR | FLYOUT, E::Any, None, L::RequiresReadyMedia, true, R::Submenu),
            CommandId::SubmenuSubtitleStyles => mk(id, "Subtitle styles (MPC text)", "", "", None, "", TITLEBAR, E::MpcNativeOnly, None, L::Always, false, R::Submenu),
            CommandId::SubmenuVideoTracks => mk(id, "Video track", "", "", None, "", TITLEBAR, E::Any, None, L::RequiresReadyMedia, true, R::Submenu),
            CommandId::SubmenuDiscTitles => mk(id, "Title", "", "", None, "", TITLEBAR, E::Any, None, L::RequiresReadyDisc, true, R::Submenu),
            CommandId::SubmenuChapters => mk(id, "Chapter", "", "", None, "", TITLEBAR, E::Any, Some(Capability::Chapters), L::RequiresReadyMedia, true, R::Submenu),
            CommandId::SubmenuDisc => mk(id, "Disc menu", "", "", None, "", TITLEBAR, E::Any, None, L::RequiresReadyDisc, true, R::Submenu),
            CommandId::SubmenuGeneric => mk(id, "Submenu", "", "", None, "", TITLEBAR | OVERFLOW | FLYOUT, E::Any, None, L::Always, false, R::Submenu),
            CommandId::BackMenu => mk(id, "Back", "", "", None, "", FLYOUT, E::Any, None, L::Always, false, R::Action),
            CommandId::MenuItem => mk(id, "Menu item", "", "", None, "", TITLEBAR | OVERFLOW | FLYOUT, E::Any, None, L::Always, false, R::Action),
            CommandId::LibraryAction => mk(id, "Library", "", "", None, "", LIBRARY | FLYOUT, E::Any, None, L::Always, false, R::Action),
            CommandId::SettingsAction => mk(id, "Settings", "", "", None, "", LIBRARY, E::Any, None, L::Always, false, R::Action),
            CommandId::EntryAction => mk(id, "Dialog entry", "", "", None, "", DIALOG, E::Any, None, L::Always, false, R::Action),
            CommandId::MediaDialogAction => mk(id, "Open media", "", "", None, "", DIALOG, E::Any, None, L::Always, false, R::Action),
            CommandId::SidebarToggle => mk(id, "Navigation", "", "", None, "", LIBRARY, E::Any, None, L::Always, false, R::Action),
            CommandId::Search => mk(id, "Search", "Ctrl+F", "", None, "", LIBRARY | KEYBOARD, E::Any, None, L::Always, false, R::Action),
            CommandId::ClearSearch => mk(id, "Clear search", "", "", None, "", LIBRARY, E::Any, None, L::Always, false, R::Action),
            CommandId::Close => mk(id, "Exit", "", "", None, "", TITLEBAR | DIALOG, E::Any, None, L::Always, false, R::Action),
        }
    }

    pub(crate) fn spec_of(command: Command) -> CommandSpec {
        Self::spec(Self::id_of(command))
    }

    pub(crate) fn role_of(command: Command) -> MenuRole {
        use Command as C;
        match command {
            C::Navigate(NavigationKind::Title, _) => MenuRole::Choice,
            C::LibrarySort(_) | C::ShowFolder(_) => MenuRole::Choice,
            _ => Self::spec_of(command).role,
        }
    }

    pub(crate) fn label_for(command: Command, ctx: &CommandContext) -> &'static str {
        use Command as C;
        match command {
            C::PlayPause => if ctx.playing { "Pause" } else { "Play" },
            C::Native(Action::Mute, _) => if ctx.muted { "Unmute" } else { "Mute" },
            C::Fullscreen => if ctx.fullscreen { "Exit fullscreen" } else { "Fullscreen" },
            C::Mini => if ctx.mini { "Exit mini player" } else { "Mini player" },
            C::Shuffle => if ctx.shuffled { "Shuffle off" } else { "Shuffle on" },
            C::ToggleMenuBar => if ctx.show_menu_bar { "Hide menu bar" } else { "Show menu bar" },
            C::VolumeDelta(d) if d > 0 => "Increase volume",
            C::VolumeDelta(_) => "Decrease volume",
            C::Submenu(Menu::Recent) => "Open recent media",
            C::Submenu(Menu::Advanced) | C::Submenu(Menu::TransportAdvanced) => "Advanced controls",
            C::Submenu(Menu::OriginalTools) => "Original player tools (separate window)",
            C::Submenu(Menu::Engine) => "Playback engine",
            C::Submenu(Menu::Tools) => "Tools",
            C::Page(Page::Queue) => "Play queue",
            C::Page(Page::Settings) => "Settings",
            _ => Self::spec_of(command).label,
        }
    }

    pub(crate) fn shortcut_for(menu: Menu, command: Command) -> &'static str {
        use Command as C;
        match command {
            C::VolumeDelta(d) if d > 0 => "↑",
            C::VolumeDelta(_) => "↓",
            C::Navigate(NavigationKind::DiscMenu, code) => match code {
                x if x == DiscAction::Open as i32 => "Home",
                x if x == DiscAction::Up as i32 => "↑",
                x if x == DiscAction::Down as i32 => "↓",
                x if x == DiscAction::Left as i32 => "←",
                x if x == DiscAction::Right as i32 => "→",
                x if x == DiscAction::Activate as i32 => "Enter",
                x if x == DiscAction::Popup as i32 => "P",
                _ => "",
            },
            _ => {
                let spec = Self::spec_of(command);
                if menu == Menu::Open {
                    spec.open_shortcut
                } else {
                    spec.shortcut
                }
            }
        }
    }

    pub(crate) fn icon_for(menu: Menu, command: Command, playing: bool) -> Option<&'static str> {
        use Command as C;
        match (menu, command) {
            // Media Player icon font bindings from the original native More flyout.
            (Menu::Overflow, C::Equalizer) => return Some("\u{e9e9}"),
            (Menu::Overflow, C::Submenu(Menu::Speed)) => return Some("\u{ec4a}"),
            _ => {}
        }
        Some(match command {
            C::PlayPause if playing => "\u{e769}",
            C::PlayPause | C::PlayLibraryCard(_) => "\u{e768}",
            C::Submenu(Menu::Recent) => "\u{e81c}",
            C::Playlist(_, PlaylistAction::Play) => "\u{e768}",
            C::Playlist(_, PlaylistAction::Enqueue) => "\u{e90b}",
            C::Playlist(_, PlaylistAction::AddFiles) => "\u{e710}",
            C::QueueLibraryCard(_, true) => "\u{e93f}",
            C::QueueLibraryCard(_, false) | C::QueueSelection(false) => "\u{e90b}",
            C::CreatePlaylist(_) => "\u{e710}",
            _ => return Self::spec_of(command).icon,
        })
    }

    pub(crate) fn help_for(command: Command) -> &'static str {
        Self::spec_of(command).help
    }

    /// Evaluates whether a command is currently legal in `ctx` (context, engine,
    /// lifecycle state, and backend capability prerequisites).
    pub(crate) fn blocked(command: Command, ctx: &CommandContext) -> Option<&'static str> {
        use Command as C;
        if let C::Rtx(owner, _) | C::SelectTrack(owner, ..) = command
            && owner != ctx.generation
        {
            return Some(SESSION_CHANGED);
        }
        let spec = Self::spec_of(command);
        // Check engine/route legality first for non-ready-gated or engine-pinned actions.
        match spec.engine_legality {
            EngineLegality::Any => {}
            EngineLegality::RequiresVlc => {
                if !ctx.has_vlc {
                    return Some("Open network streams in the full player with VLC.");
                }
            }
            EngineLegality::RequiresDvdRoute => {
                if !ctx.has_dvd_route {
                    return Some("No compatible DVD engine is available.");
                }
            }
            EngineLegality::RequiresCaptureRoute => {
                if !ctx.has_capture_route {
                    return Some("Live capture requires the isolated VLC engine.");
                }
            }
            EngineLegality::MpcNativeOnly => {
                if ctx.engine != Engine::MpcNative {
                    return Some("Text subtitle styles require the native MPC engine.");
                }
            }
            EngineLegality::NonMpcNative => {
                if ctx.engine == Engine::MpcNative {
                    return Some("This engine cannot adjust audio timing.");
                }
            }
            EngineLegality::SupportsRtxVsr => {
                if !Self::engine_supports_rtx_vsr(ctx.engine) {
                    return Some("RTX Video Super Resolution is not supported by this engine.");
                }
            }
        }
        // Check lifecycle gate.
        match spec.lifecycle {
            LifecycleGate::Always => return None,
            LifecycleGate::AlwaysBlocked(reason) => return Some(reason),
            LifecycleGate::PlayPauseRule => {
                if ctx.opening {
                    return Some("Wait for the current file to finish opening.");
                }
                return (!ctx.media && !ctx.queued)
                    .then_some("Open media or add a queue item.");
            }
            LifecycleGate::StopRule => {
                return (!(ctx.media && (ctx.ready || ctx.opening)))
                    .then_some("Nothing is playing or opening.");
            }
            LifecycleGate::RequiresMedia => {
                return (!ctx.media).then_some("Open media first.");
            }
            LifecycleGate::RequiresReadyMedia => {}
            LifecycleGate::RequiresReadySeek => {
                if !ctx.seek {
                    return Some("This source cannot seek.");
                }
            }
            LifecycleGate::RequiresReadyVideo => {
                if !ctx.video {
                    return Some("Open a video to adjust its renderer.");
                }
            }
            LifecycleGate::RequiresReadyDisc => {
                if !ctx.disc {
                    return Some("Open a disc first.");
                }
            }
        }
        if !ctx.media || !ctx.ready {
            return Some("Wait for media to be playing or paused.");
        }
        spec.capability
            .filter(|&cap| !ctx.supports(cap))
            .map(|_| "The current playback engine or source lacks this feature.")
    }

    /// Unified generation-checked execution gate (A01): rejects ANY stale
    /// generation-gated command (including direct `PlayPause` callbacks) when
    /// the active source generation has changed since the control/menu was bound.
    pub(crate) fn validate_execution(
        command: Command,
        origin_generation: Option<u64>,
        ctx: &CommandContext,
    ) -> Result<(), &'static str> {
        let spec = Self::spec_of(command);
        if spec.generation_gated
            && let Some(origin) = origin_generation
            && origin != ctx.generation
        {
            return Err(SESSION_CHANGED);
        }
        match Self::blocked(command, ctx) {
            None => Ok(()),
            Some(reason) => Err(reason),
        }
    }

    pub(crate) fn available(command: Command, ctx: &CommandContext) -> bool {
        Self::blocked(command, ctx).is_none()
    }

    /// Single-source-of-truth global keyboard shortcut resolver (A02).
    pub(crate) fn resolve_shortcut(
        key: &str,
        mods: ShortcutModifiers,
        is_held: bool,
        ctx: &CommandContext,
    ) -> Option<Command> {
        use crate::open_media::{Action as MediaAction, Tab};
        use Command as C;
        let command = match key {
            "f11" if !is_held => C::Fullscreen,
            "escape" if ctx.fullscreen && !is_held => C::Fullscreen,
            "escape" if ctx.mini => C::Mini,
            "space" if !is_held => C::PlayPause,
            "o" if mods.control && mods.shift => C::Media(MediaAction::Show(Tab::Files)),
            "d" if mods.control => C::Media(MediaAction::Show(Tab::Disc)),
            "c" if mods.control && mods.shift => C::Media(MediaAction::Show(Tab::Capture)),
            "o" if mods.control => C::OpenFiles,
            "f" if mods.control && !ctx.mini => C::Search,
            "u" if mods.control => C::OpenNetwork,
            "g" if mods.control => C::GoTo,
            "left" => C::Native(Action::Back10, 0.0),
            "right" => C::Native(Action::Forward30, 0.0),
            "up" => C::VolumeDelta(5),
            "down" => C::VolumeDelta(-5),
            "m" if !is_held => C::Native(Action::Mute, f64::from(!ctx.muted)),
            "e" => C::Native(Action::NextFrame, 0.0),
            _ => return None,
        };
        Self::available(command, ctx).then_some(command)
    }

    /// Canonical typed menu templates for static menus (eliminates ad-hoc tuples).
    pub(crate) const MEDIA_OPEN_SLOTS: &'static [MenuSlot] = &[
        MenuSlot::standard(Command::OpenFiles),
        MenuSlot::standard(Command::OpenFolder),
        MenuSlot::standard(Command::OpenNetwork),
        MenuSlot::standard(Command::OpenDvd),
        MenuSlot::standard(Command::Media(open_media::Action::Show(open_media::Tab::Files))),
        MenuSlot::standard(Command::Media(open_media::Action::Show(open_media::Tab::Disc))),
        MenuSlot::standard(Command::Media(open_media::Action::Show(open_media::Tab::Capture))),
    ];

    pub(crate) const AUDIO_SLOTS: &'static [MenuSlot] = &[
        MenuSlot::standard(Command::Submenu(Menu::AudioTracks)),
        MenuSlot::standard(Command::Equalizer),
        MenuSlot::standard(Command::Submenu(Menu::AudioTiming)),
        MenuSlot::standard(Command::VolumeDelta(5)),
        MenuSlot::standard(Command::VolumeDelta(-5)),
    ];

    pub(crate) const VIDEO_BASE_SLOTS: &'static [MenuSlot] = &[
        MenuSlot::standard(Command::Submenu(Menu::VideoTracks)),
        MenuSlot::standard(Command::Fullscreen),
        MenuSlot::standard(Command::SaveSnapshot),
        MenuSlot::standard(Command::Native(Action::RendererSettings, 0.0)),
    ];

    pub(crate) const SUBTITLE_SLOTS: &'static [MenuSlot] = &[
        MenuSlot::standard(Command::SubtitleFile),
        MenuSlot::standard(Command::Submenu(Menu::SubtitleTracks)),
        MenuSlot::standard(Command::Submenu(Menu::SubtitleTiming)),
        MenuSlot::standard(Command::Submenu(Menu::SubtitleStyles)),
    ];

    pub(crate) const TOOLS_SLOTS: &'static [MenuSlot] = &[
        MenuSlot::standard(Command::Equalizer),
        MenuSlot::labeled(Command::Submenu(Menu::AudioTiming), "Audio synchronization"),
        MenuSlot::labeled(Command::Submenu(Menu::SubtitleTiming), "Subtitle synchronization"),
        MenuSlot::standard(Command::Properties),
        MenuSlot::standard(Command::Page(Page::Settings)),
    ];

    pub(crate) const OVERFLOW_SLOTS: &'static [MenuSlot] = &[
        MenuSlot::labeled(Command::Properties, "Properties"),
        MenuSlot::standard(Command::Equalizer),
        MenuSlot::standard(Command::Submenu(Menu::Speed)),
        MenuSlot::standard(Command::CastUnavailable),
        MenuSlot::labeled(Command::Native(Action::RendererSettings, 0.0), "Video settings"),
        MenuSlot::standard(Command::Submenu(Menu::TransportAdvanced)),
    ];

    pub(crate) const ADVANCED_SLOTS: &'static [MenuSlot] = &[
        MenuSlot::standard(Command::Submenu(Menu::VideoTracks)),
        MenuSlot::standard(Command::Submenu(Menu::DiscTitles)),
        MenuSlot::standard(Command::Submenu(Menu::Chapters)),
        MenuSlot::standard(Command::Submenu(Menu::Disc)),
        MenuSlot::standard(Command::OpenDvd),
    ];

    /// Exhaustive list of representative commands for registry matrix testing.
    #[cfg(test)]
    pub(crate) fn canonical_commands(generation: u64) -> Vec<Command> {
        use crate::open_media::{Action as MediaAction, Tab};
        use Command as C;
        vec![
            C::OpenFiles,
            C::OpenFolder,
            C::OpenDvd,
            C::OpenNetwork,
            C::Media(MediaAction::Show(Tab::Files)),
            C::Media(MediaAction::Show(Tab::Disc)),
            C::Media(MediaAction::Show(Tab::Capture)),
            C::SavePlaylist,
            C::Properties,
            C::BugReports,
            C::PlayPause,
            C::Native(Action::Stop, 0.0),
            C::Previous,
            C::Next,
            C::Native(Action::Back10, 0.0),
            C::Native(Action::Forward30, 0.0),
            C::GoTo,
            C::Native(Action::NextFrame, 0.0),
            C::Native(Action::Rate, 1.5),
            C::VolumeDelta(5),
            C::VolumeDelta(-5),
            C::Native(Action::Mute, 1.0),
            C::Native(Action::PreviousChapter, 0.0),
            C::Native(Action::NextChapter, 0.0),
            C::Native(Action::RendererSettings, 0.0),
            C::Rtx(generation, true),
            C::SelectTrack(generation, Action::AudioTrack, 1),
            C::CaptionStyle(CaptionStyle::Yellow),
            C::SubtitleFile,
            C::SaveSnapshot,
            C::Equalizer,
            C::Submenu(Menu::Speed),
            C::Submenu(Menu::Bookmarks),
            C::Submenu(Menu::AbRepeat),
            C::Submenu(Menu::AudioTracks),
            C::Submenu(Menu::SubtitleTracks),
            C::Submenu(Menu::SubtitleStyles),
            C::Submenu(Menu::AudioTiming),
            C::Submenu(Menu::SubtitleTiming),
            C::Submenu(Menu::VideoTracks),
            C::Submenu(Menu::DiscTitles),
            C::Submenu(Menu::Chapters),
            C::Submenu(Menu::Disc),
            C::EnterDelay(DelayTarget::Audio),
            C::EnterDelay(DelayTarget::Subtitle),
            C::TimingDelay(DelayTarget::Audio, 50),
            C::TimingDelay(DelayTarget::Subtitle, -50),
            C::Loop(LoopAction::SetStart),
            C::Loop(LoopAction::Clear),
            C::AddBookmark,
            C::SeekBookmark(12.0),
            C::ClearBookmarks,
            C::Shuffle,
            C::Repeat,
            C::Navigate(NavigationKind::DiscMenu, DiscAction::Open as i32),
            C::Navigate(NavigationKind::Chapter, 1),
            C::Navigate(NavigationKind::VideoTrack, 1),
            C::Fullscreen,
            C::Mini,
            C::Pin,
            C::ToggleMenuBar,
            C::ShowPlaying,
            C::CastUnavailable,
            C::Search,
            C::Close,
        ]
    }
}

pub(crate) fn modal_allows(command: Command, properties: bool, open_media: bool) -> bool {
    (!properties || matches!(command, Command::CloseProperties | Command::OpenReportFolder))
        && (!open_media || matches!(command, Command::Media(..) | Command::Close))
}

pub(crate) fn keeps_menu(previous: Option<Menu>, command: Command) -> bool {
    matches!(
        command,
        Command::ToggleMenu(_)
            | Command::Submenu(_)
            | Command::BackMenu
            | Command::TimingDelay(..)
            | Command::Loop(_)
            | Command::AddBookmark
            | Command::ClearBookmarks
    ) || matches!((previous, command), (Some(Menu::Volume), Command::Native(Action::Mute, _)))
}

impl MediaApp {
    pub(crate) fn change_page(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if let Command::Page(page) = command {
            self.cancel_scrub(cx);
            self.restore_mini(window);
            if self.page != page {
                self.navigation_motion = navigation::Motion::retarget(
                    self.navigation_motion.as_ref(),
                    self.page,
                    Instant::now(),
                    cx.reduce_motion(),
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
    }

    pub(crate) fn update_setting(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match command {
            Command::Theme(theme) => {
                if self
                    .appearance
                    .set_theme(self.options.profile.as_deref(), theme)
                    .is_err()
                {
                    self.error = Some(self.reports.issue(
                        "settings",
                        "MediaApp::command",
                        "Could not save the app theme.",
                    ));
                }
            }
            Command::Accent(system) => {
                self.appearance.update_system(window.appearance());
                if self
                    .appearance
                    .set_accent(self.options.profile.as_deref(), system)
                    .is_err()
                {
                    self.error = Some(self.reports.issue(
                        "settings",
                        "MediaApp::command",
                        "Could not save the accent color.",
                    ));
                }
            }
            Command::SettingsSection(section) => {
                if !self.browser.settings.remove(&section) {
                    self.browser.settings.insert(section);
                }
            }
            Command::RefreshLibraries => {
                self.route_work.invalidate_files();
                self.refresh_libraries(cx);
            }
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
            Command::RemoveLibraryFolder(audio, row) => {
                if let Some(folder) = self.browser.location_path(audio, row).cloned() {
                    self.change_folder(audio, folder, false, cx);
                }
            }
            _ => {}
        }
    }

    pub(crate) fn act_on_library(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match command {
            Command::LibrarySort(order) => self.sort_library(order),
            Command::VideoFolders(folders) => {
                if self.browser.folders != folders {
                    self.browser.folders = folders;
                    self.browser.folder = None;
                    self.browser.selected.clear();
                    self.browser.invalidate_gallery();
                }
            }
            Command::ShowFolder(row) => self.browser.show_folder(row),
            Command::BrowseVideoFolder(card) => {
                if let Some(path) = self.browser.card_path(self.page, card) {
                    self.browser.folder = Some(path.to_owned());
                    self.browser.selected.clear();
                    self.browser.invalidate_gallery();
                }
            }
            Command::UpVideoFolder => {
                self.browser.folder = self.browser.parent_folder();
                self.browser.selected.clear();
                self.browser.invalidate_gallery();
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
                self.open_request = self.open_request.wrapping_add(1);
                self.picker_open = false;
                self.clear_queue_profile();
            }
            Command::PlayQueueItem(row) => {
                if let Some(index) = self.browser.queue_slot(row) {
                    self.open_slot(index, cx);
                }
            }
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
            _ => {}
        }
    }

    pub(crate) fn toggle_menu(
        &mut self,
        menu: Menu,
        previous_anchor: Option<Menu>,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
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

    pub(crate) fn enter_submenu(&mut self, menu: Menu, previous_menu: Option<Menu>) {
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

    pub(crate) fn select_track(&mut self, generation: u64, action: Action, id: i32) {
        let accepted = self
            .player
            .as_ref()
            .is_some_and(|player| player.session_command(generation, action, id.into()));
        self.options
            .record(&format!("command {action:?} {id} accepted {accepted}"));
        if accepted {
            self.watch_track_change(generation, action, id);
        } else {
            self.error = Some(self.reports.issue(
                "playback",
                "MediaApp::select_track",
                "That track is no longer available.",
            ));
        }
    }

    pub(crate) fn set_caption_style(&mut self, style: CaptionStyle) {
        if self
            .appearance
            .set_captions(self.options.profile.as_deref(), style)
            .is_err()
        {
            self.error = Some(self.reports.issue(
                "playback",
                "MediaApp::set_caption_style",
                "Could not save the subtitle style.",
            ));
        }
    }

    pub(crate) fn open_properties(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if let Some(path) = &self.current {
            let mut fields = vec![
                ("Location", path.display().to_string()),
                ("Duration", controls::clock(self.state.duration)),
            ];
            if self.state.extent != 0 {
                fields.push((
                    "Resolution",
                    format!("{} × {}", self.state.extent >> 16, self.state.extent & 0xffff),
                ));
            }
            if let Some(explanation) = self.route_work.explanation(self.engine) {
                fields.push(("Playback route", explanation));
            }
            if let Some(video_standard) = self.route_work.video_standard_summary() {
                fields.push(("Video & HDR standard", video_standard));
            }
            if let Some(audio_standard) = self.describe_active_audio() {
                fields.push(("Audio stream", audio_standard));
            }
            if let Some((output, presentation)) = self.describe_presentation() {
                fields.push(("Current Windows display", output));
                fields.push(("Source presentation", presentation));
            }
            if self.state.supports(Capability::RtxAvailable)
                && CommandRegistry::engine_supports_rtx_vsr(self.engine)
            {
                let message = if self.state.supports(Capability::RtxConfigured) {
                    "Enabled in the renderer. The NVIDIA app controls quality and reports driver activity."
                } else if self.state.supports(Capability::RtxRequested) {
                    "Requested. The renderer has not confirmed Super Resolution."
                } else if self.engine == Engine::Vlc {
                    "Available. VLC reloads this file at the current position when you switch VSR."
                } else {
                    "Available for this video. Turn it on with the VSR button."
                };
                fields.push(("RTX Video Super Resolution", message.to_owned()));
            }
            if self.is_bluray() && self.navigation.as_ref().is_some_and(Navigation::has_menu) {
                fields.push((
                    "Disc menu",
                    "Home opens the top menu. P opens the pop-up. Use the arrows and Enter to select."
                        .to_owned(),
                ));
            }
            self.show_properties("Media properties", fields, window, cx);
        }
    }

    pub(crate) fn open_equalizer(&mut self, window: &mut Window, cx: &mut Context<Self>) {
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

    pub(crate) fn edit_equalizer(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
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

    pub(crate) fn toggle_playing_page(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        self.cancel_scrub(cx);
        if self.current.is_some() {
            self.now_playing = matches!(command, Command::ShowPlaying) || !self.now_playing;
            if self.now_playing {
                self.drop_library_thumbnails(cx);
            } else {
                self.restore_mini(window);
            }
            window.focus(&self.focus, cx);
        }
    }

    pub(crate) fn request_fullscreen(&mut self, window: &mut Window, cx: &mut Context<Self>) {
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

    pub(crate) fn toggle_mini(&mut self, window: &mut Window, cx: &mut Context<Self>) {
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

    pub(crate) fn toggle_pin(&mut self) {
        let pinned = !self.pinned;
        if self
            .player
            .as_ref()
            .is_some_and(|player| player.set_window_pin(pinned))
        {
            self.pinned = pinned;
        }
    }

    pub(crate) fn invoke_navigation(&mut self, kind: NavigationKind, id: i32) {
        if let (Some(player), Some(choices)) = (&self.player, &self.navigation) {
            let accepted = player.navigate(choices, kind, id);
            if !accepted {
                self.error = Some(self.reports.issue(
                    "playback",
                    "MediaApp::invoke_navigation",
                    "That navigation choice is no longer available",
                ));
            }
            self.options
                .record(&format!("navigation {kind:?} {id} accepted {accepted}"));
            self.next_navigation = Instant::now();
        }
    }

    pub(crate) fn transport_command(&mut self, command: Command, cx: &mut Context<Self>) {
        match command {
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
            _ => {}
        }
    }

    pub(crate) fn timeline_command(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match command {
            Command::EnterDelay(target) => {
                if self.menu_session == self.state.generation
                    && target.available(self.engine, &self.state)
                {
                    self.show_entry(EntryKind::Delay(target), window, cx);
                }
            }
            Command::TimingDelay(target, delay) => {
                if !self.request_delay(target, self.menu_session, delay) {
                    self.error = Some(self.reports.issue(
                        "playback",
                        "MediaApp::command",
                        "The player could not submit this timing change.",
                    ));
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
            _ => {}
        }
    }

    pub(crate) fn file_command_action(
        &mut self,
        command: Command,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        match command {
            Command::OpenFiles => self.open_picker(Picker::Files, window, cx),
            Command::OpenFolder => self.open_picker(Picker::Folder, window, cx),
            Command::OpenDvd => self.open_picker(Picker::Dvd, window, cx),
            Command::OpenNetwork if self.options.engines.contains(&Engine::Vlc) => {
                self.media_action(open_media::Action::Show(open_media::Tab::Network), window, cx)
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
            _ => {}
        }
    }
}

#[cfg(test)]
mod command_tests {
    use super::*;

    fn ctx_with(
        engine: Engine,
        media: bool,
        queued: bool,
        ready: bool,
        playing: bool,
        opening: bool,
        capabilities: u32,
    ) -> CommandContext {
        CommandContext {
            generation: 12,
            engine,
            has_vlc: true,
            has_dvd_route: true,
            has_capture_route: true,
            media,
            queued,
            ready,
            playing,
            opening,
            seek: ready,
            video: media,
            disc: false,
            bluray: false,
            has_disc_menu: false,
            interactive_disc: false,
            fullscreen: false,
            mini: false,
            muted: false,
            shuffled: false,
            show_menu_bar: true,
            now_playing: media,
            capabilities,
        }
    }

    #[test]
    fn owner_and_modal_commands_use_the_same_permissions() {
        use Command as C;
        for (command, properties, media) in [
            (C::OpenReportFolder, true, false),
            (C::CloseProperties, true, false),
            (C::Close, false, true),
            (C::Media(open_media::Action::Show(open_media::Tab::Network)), false, true),
            (C::PlayPause, false, false),
            (C::Rtx(3, true), false, false),
            (C::OpenFiles, false, false),
            (C::MenuItem(Menu::Playback, 1, 4), false, false),
        ] {
            assert!(modal_allows(command, false, false));
            assert_eq!(modal_allows(command, true, false), properties);
            assert_eq!(modal_allows(command, false, true), media);
        }
    }

    #[test]
    fn menu_retention_is_explicit_and_anchor_dependent() {
        use Command as C;
        let mute = C::Native(Action::Mute, 0.0);
        assert!(keeps_menu(Some(Menu::Volume), mute));
        assert!(!keeps_menu(Some(Menu::Audio), mute));
        for action in [
            C::ToggleMenu(Menu::Video),
            C::Submenu(Menu::SubtitleTracks),
            C::BackMenu,
            C::AddBookmark,
            C::ClearBookmarks,
        ] {
            assert!(keeps_menu(Some(Menu::Playback), action));
        }
        for action in [
            C::PlayPause,
            C::OpenFiles,
            C::Next,
            C::Rtx(1, true),
            C::Mini,
            C::Fullscreen,
        ] {
            assert!(!keeps_menu(Some(Menu::Playback), action));
        }
    }

    #[test]
    fn stale_generation_callbacks_including_play_pause_are_rejected() {
        let active = ctx_with(Engine::Vlc, true, false, true, true, false, u32::MAX);
        // A01 regression proof: even a direct PlayPause callback bound to a stale
        // source generation (11) cannot mutate newly opened media (generation 12).
        for cmd in [
            Command::PlayPause,
            Command::Native(Action::Stop, 0.0),
            Command::Native(Action::Back10, 0.0),
            Command::Native(Action::Forward30, 0.0),
            Command::Native(Action::Mute, 1.0),
            Command::VolumeDelta(5),
            Command::Equalizer,
            Command::SaveSnapshot,
            Command::SubtitleFile,
            Command::GoTo,
            Command::Properties,
            Command::Rtx(12, true),
            Command::SelectTrack(12, Action::AudioTrack, 1),
        ] {
            assert!(
                CommandRegistry::validate_execution(cmd, Some(12), &active).is_ok(),
                "current generation must allow {:?}",
                CommandRegistry::id_of(cmd)
            );
            assert_eq!(
                CommandRegistry::validate_execution(cmd, Some(11), &active),
                Err(SESSION_CHANGED),
                "stale generation must reject {:?}",
                CommandRegistry::id_of(cmd)
            );
        }
        // Non-session global UI commands remain allowed even across generations.
        assert!(CommandRegistry::validate_execution(Command::OpenFiles, Some(11), &active).is_ok());
        assert!(CommandRegistry::validate_execution(Command::Fullscreen, Some(11), &active).is_ok());
        // Live keyboard Space passes origin_generation = None and executes on current media.
        assert!(CommandRegistry::validate_execution(Command::PlayPause, None, &active).is_ok());
    }

    #[test]
    fn exhaustive_command_matrix_across_lifecycle_states_and_engines() {
        let all_caps = u32::MAX;
        let states = [
            ("no-file", ctx_with(Engine::Vlc, false, false, false, false, false, all_caps)),
            ("opening", ctx_with(Engine::Vlc, true, false, false, false, true, all_caps)),
            ("playing", ctx_with(Engine::Vlc, true, false, true, true, false, all_caps)),
            ("paused", ctx_with(Engine::Vlc, true, false, true, false, false, all_caps)),
            ("retiring", ctx_with(Engine::Vlc, true, false, false, false, false, all_caps)),
        ];
        for (name, ctx) in states {
            for cmd in CommandRegistry::canonical_commands(ctx.generation) {
                let spec = CommandRegistry::spec_of(cmd);
                let avail = CommandRegistry::available(cmd, &ctx);
                let exec_ok =
                    CommandRegistry::validate_execution(cmd, Some(ctx.generation), &ctx).is_ok();
                assert_eq!(
                    avail, exec_ok,
                    "availability and execution gate disagreed in {name} for {:?}",
                    spec.id
                );
                assert!(
                    spec.contexts != 0 && !spec.label.is_empty(),
                    "incomplete spec metadata for {:?}",
                    spec.id
                );
            }
            // Playing and paused share identical command availability across the entire registry.
            if name == "playing" {
                let paused = states[3].1;
                for cmd in CommandRegistry::canonical_commands(ctx.generation) {
                    assert_eq!(
                        CommandRegistry::available(cmd, &ctx),
                        CommandRegistry::available(cmd, &paused),
                        "playing vs paused mismatch for {:?}",
                        CommandRegistry::id_of(cmd)
                    );
                }
            }
        }
        // No-file rejects PlayPause without queue, opening rejects PlayPause and accepts Stop,
        // retiring rejects Stop and ready-only commands while keeping replay PlayPause.
        assert!(!CommandRegistry::available(Command::PlayPause, &states[0].1));
        assert!(!CommandRegistry::available(Command::PlayPause, &states[1].1));
        assert!(CommandRegistry::available(Command::Native(Action::Stop, 0.0), &states[1].1));
        assert!(CommandRegistry::available(Command::PlayPause, &states[4].1));
        assert!(!CommandRegistry::available(Command::Native(Action::Stop, 0.0), &states[4].1));
        assert!(!CommandRegistry::available(Command::Equalizer, &states[4].1));
    }

    #[test]
    fn shortcuts_and_menu_slots_agree_with_command_registry() {
        let playing = ctx_with(Engine::MpcNative, true, false, true, true, false, u32::MAX);
        let no_file = ctx_with(Engine::MpcNative, false, false, false, false, false, 0);
        let ctrl = ShortcutModifiers { control: true, ..Default::default() };
        let none = ShortcutModifiers::default();
        assert!(CommandRegistry::resolve_shortcut("space", none, false, &playing).is_some());
        assert!(CommandRegistry::resolve_shortcut("space", none, false, &no_file).is_none());
        assert!(CommandRegistry::resolve_shortcut("g", ctrl, false, &playing).is_some());
        assert!(CommandRegistry::resolve_shortcut("g", ctrl, false, &no_file).is_none());
        assert!(CommandRegistry::resolve_shortcut("left", none, false, &playing).is_some());
        assert!(CommandRegistry::resolve_shortcut("left", none, false, &no_file).is_none());
        assert!(CommandRegistry::resolve_shortcut("e", none, false, &playing).is_some());
        assert!(CommandRegistry::resolve_shortcut("e", none, false, &no_file).is_none());
        // RTX VSR enabled for all supported engines when RtxAvailable is set, hidden otherwise.
        for engine in Engine::ALL {
            let with_rtx = ctx_with(engine, true, false, true, true, false, Capability::RtxAvailable as u32);
            let without_rtx = ctx_with(engine, true, false, true, true, false, 0);
            let cmd = CommandRegistry::vsr_toggle(12, false, false);
            assert_eq!(
                CommandRegistry::available(cmd, &with_rtx),
                CommandRegistry::engine_supports_rtx_vsr(engine)
            );
            assert!(!CommandRegistry::available(cmd, &without_rtx));
        }
    }
}

#![windows_subsystem = "windows"]
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

mod app;
mod appearance;
mod browser;
mod bug_report;
mod commands;
mod controls;
mod diagnostics;
mod dialogs;
mod import;
mod library_ui;
mod menu_bar;
mod navigation;
mod open_media;
mod overlay;
mod playback;
mod profile;
mod search;
mod source_route;
mod thumbnail_cache;
mod timeline_scrub;
mod transport_flyout;

use std::path::Path;

use gpui::SharedString;
use media_player_client::library;

// Crate-wide re-exports preserving flat internal imports across UI modules.
pub(crate) use app::{
    Command, Entry, EntryKind, EqualizerPanel, MediaApp, Menu, MenuParent, OpenPane, Options, Page,
    Picker, ThumbnailRequests, VolumeRequest,
};
pub(crate) use appearance::CaptionStyle;
pub(crate) use browser::{LibraryCard, PlaylistAction};
pub(crate) use media_player_client::queue::{PlayQueue, Repeat, Step};
pub(crate) use media_player_client::routing::{self, Route, SourceKind};
pub(crate) use playback::{
    Action, Capability, DelayTarget, DiscAction, Engine, EqualizerConfig, LoopAction, LoopMarkers,
    Navigation, NavigationKind, PlaybackState,
};
pub(crate) use source_route::OpenQueue;

pub(crate) const ICON_FAMILY: &str = "Media Player Fluent Icons";
pub(crate) const TITLE_HEIGHT: f32 = 32.0;

pub(crate) fn media_title(path: &Path) -> SharedString {
    library::media_title(path).into()
}

pub(crate) fn media_extension(path: &Path) -> Option<bool> {
    import::classify(path)
}

fn main() {
    if app::run().is_err() {
        eprintln!(
            "The player could not start. Check the launch options, runtime and profile diagnostics."
        );
        std::process::exit(1);
    }
}

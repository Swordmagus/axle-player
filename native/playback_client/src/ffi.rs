// Private declarations of the x64 C interface in ui_gpui/bridge.h.
// Native visitors run synchronously and their buffers live only during the call.
use crate::{library::Source, model::*};
use std::{
    ffi::{OsStr, c_void},
    os::windows::ffi::OsStrExt,
};

/// Native strings end at the first NUL. Never submit a shortened path or command.
pub(crate) fn wide(value: impl AsRef<OsStr>) -> Result<Vec<u16>, &'static str> {
    let mut units: Vec<u16> = value.as_ref().encode_wide().collect();
    if units.contains(&0) {
        return Err("The input contains a null character.");
    }
    units.push(0);
    Ok(units)
}

unsafe extern "C" {
    pub(crate) fn mp_create(
        window: *mut c_void,
        runtime: *const u16,
        worker: *const u16,
    ) -> *mut c_void;
    pub(crate) fn mp_destroy(player: *mut c_void);
    pub(crate) fn mp_native_diagnostic(
        player: *mut c_void,
        current: bool,
        after: u64,
        record: *mut crate::native_diagnostic::Raw,
    ) -> bool;
    pub(crate) fn mp_set_mpc_runtime(player: *mut c_void, directory: *const u16) -> bool;
    pub(crate) fn mp_open(player: *mut c_void, path: *const u16, engine: *const u16) -> bool;
    pub(crate) fn mp_open_disc(player: *mut c_void, path: *const u16, engine: *const u16) -> bool;
    pub(crate) fn mp_preview_capture(player: *mut c_void, kind: u32) -> bool;
    pub(crate) fn mp_switch(player: *mut c_void, engine: *const u16) -> bool;
    pub(crate) fn mp_poll(player: *mut c_void, snapshot: *mut PlaybackState) -> bool;
    pub(crate) fn mp_action(
        player: *mut c_void,
        action: Action,
        value: f64,
        path: *const u16,
    ) -> bool;
    pub(crate) fn mp_finish_scrub(
        player: *mut c_void,
        generation: u64,
        target: f64,
        resume: bool,
    ) -> i32;
    pub(crate) fn mp_host_startup_failed(player: *mut c_void, generation: u64) -> bool;
    pub(crate) fn mp_scrub(
        player: *mut c_void,
        generation: u64,
        seconds: f64,
        final_target: bool,
    ) -> bool;
    pub(crate) fn mp_refine_scrub(player: *mut c_void, generation: u64, seconds: f64) -> bool;
    pub(crate) fn mp_seek_pending(player: *mut c_void, generation: u64) -> bool;
    pub(crate) fn mp_session_action(
        player: *mut c_void,
        generation: u64,
        action: Action,
        value: f64,
        path: *const u16,
    ) -> bool;
    pub(crate) fn mp_active_formats(
        player: *mut c_void,
        generation: u64,
        out: *mut crate::session::RawFormats,
    ) -> bool;
    pub(crate) fn mp_tracks(
        player: *mut c_void,
        audio: bool,
        visit: unsafe extern "C" fn(*mut c_void, i32, *const u16, usize, bool),
        output: *mut c_void,
    );
    pub(crate) fn mp_subtitle_update(
        player: *mut c_void,
        cursor: *mut u64,
        text: *mut u16,
        capacity: usize,
        length: *mut usize,
    ) -> bool;
    pub(crate) fn mp_subtitle(player: *mut c_void, text: *mut u16, capacity: usize) -> usize;
    pub(crate) fn mp_subtitle_picture(
        player: *mut c_void,
        current: u64,
        picture: *mut SubtitlePicture,
        visit: unsafe extern "C" fn(*mut c_void, u32, u32, u32, u32, *const u8, usize),
        output: *mut c_void,
    );
    pub(crate) fn mp_navigation(
        player: *mut c_void,
        state: *mut NavigationState,
        visit: unsafe extern "C" fn(*mut c_void, u32, i32, *const u16, usize, bool),
        output: *mut c_void,
    ) -> bool;
    pub(crate) fn mp_navigate(
        player: *mut c_void,
        generation: u64,
        kind: NavigationKind,
        id: i32,
        title: i32,
    ) -> bool;
    pub(crate) fn mp_chrome(
        player: *mut c_void,
        eligible: bool,
        protect: bool,
        pointer_over: bool,
        activity: bool,
        out: *mut ChromeFrame,
    );
    pub(crate) fn mp_set_window_pin(player: *mut c_void, pinned: bool) -> bool;
    pub(crate) fn mp_apply_equalizer(
        player: *mut c_void,
        generation: u64,
        equalizer: *const EqualizerConfig,
    ) -> bool;
    pub(crate) fn mp_poll_equalizer(player: *mut c_void, generation: u64) -> i32;
    pub(crate) fn mp_recent_media(
        root: *const u16,
        opened: *const u16,
        visit: unsafe extern "C" fn(*mut c_void, *const u16, usize),
        output: *mut c_void,
    ) -> bool;
    pub(crate) fn mp_thumbnail(
        file: *const u16,
        size: u32,
        visit: unsafe extern "C" fn(*mut c_void, u32, u32, u32, u32, *const u8, usize),
        output: *mut c_void,
    ) -> bool;
    pub(crate) fn mp_parse_time(text: *const u16, duration: f64, seconds: *mut f64) -> bool;
    pub(crate) fn mp_loop(
        player: *mut c_void,
        action: LoopAction,
        result: *mut LoopMarkers,
    ) -> bool;
    pub(crate) fn mp_shutdown(player: *mut c_void);
    pub(crate) fn mp_trace(player: *mut c_void, path: *const u16);
    pub(crate) fn mp_trace_f11(player: *mut c_void);
    pub(crate) fn mp_ring_palette(state: u32, out: *mut RingPalette);
    pub(crate) fn mp_layout(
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

pub(crate) type Visitor = unsafe extern "C" fn(*mut c_void, *const u16, usize);

unsafe extern "C" {
    pub(crate) fn mp_file_duration(runtime: *const u16, path: *const u16) -> u64;
    pub(crate) fn mp_probe_source(
        runtime: *const u16,
        path: *const u16,
        out: *mut crate::source_evidence::SourceProbe,
    );
    pub(crate) fn mp_probe_open_source(
        runtime: *const u16,
        path: *const u16,
        file: *mut c_void,
        out: *mut crate::source_evidence::SourceProbe,
    );
    pub(crate) fn mp_library_list(
        root: *const u16,
        source: Source,
        visit: Visitor,
        output: *mut c_void,
    ) -> bool;
    pub(crate) fn mp_library_folder(
        root: *const u16,
        audio: bool,
        add: bool,
        path: *const u16,
    ) -> bool;
    pub(crate) fn mp_commit_playback(
        root: *const u16,
        opened: *const u16,
        replace: bool,
        entries: *const *const u16,
        count: usize,
        remembered: *mut bool,
    ) -> bool;
    pub(crate) fn mp_library_snapshot_v2(
        root: *const u16,
        visit: unsafe extern "C" fn(*mut c_void, u32, *const u16, usize, u64),
        output: *mut c_void,
        unavailable: *mut usize,
        truncated: *mut bool,
    ) -> bool;
    pub(crate) fn mp_write_queue(
        root: *const u16,
        entries: *const *const u16,
        count: usize,
    ) -> bool;
    pub(crate) fn mp_remember_recent(root: *const u16, enabled: i32) -> i32;
    pub(crate) fn mp_read_playlist(path: *const u16, visit: Visitor, output: *mut c_void) -> bool;
    pub(crate) fn mp_create_playlist(
        root: *const u16,
        title: *const u16,
        visit: Visitor,
        output: *mut c_void,
    ) -> bool;
    pub(crate) fn mp_edit_playlist(
        root: *const u16,
        path: *const u16,
        entries: *const *const u16,
        count: usize,
        visit: Visitor,
        output: *mut c_void,
    ) -> bool;
}

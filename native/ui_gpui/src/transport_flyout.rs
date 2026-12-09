use std::{
    env, fs,
    io::{self, Write},
    path::{Path, PathBuf},
    process::Command as Process,
    sync::atomic::{AtomicU64, Ordering},
};

use gpui::{Context, SharedString, Window, prelude::*};

use crate::{Action, Capability, Command, MediaApp, Menu, Options, media_extension};

type Row = (SharedString, &'static str, Command, bool);

#[derive(Clone, Copy, Debug)]
pub(super) enum Tool {
    Vlc,
    Mpc,
}

impl Tool {
    fn binary(self, options: &Options) -> PathBuf {
        options.runtime.join("runtimes").join(match self {
            Self::Vlc => "vlc-x64/vlc.exe",
            Self::Mpc => "mpc-hc-x64/mpc-hc64.exe",
        })
    }

    fn profile(self, options: &Options) -> Option<PathBuf> {
        let root = profile_root(options)?;
        Some(root.join("userdata/tools").join(match self {
            Self::Vlc => "vlc",
            Self::Mpc => "mpc",
        }))
    }

    fn available(self, options: &Options) -> bool {
        self.binary(options).is_file() && self.profile(options).is_some()
    }

    fn launch(self, options: &Options) -> io::Result<()> {
        let source = self.binary(options);
        let settings = self
            .profile(options)
            .ok_or_else(|| io::Error::other("No private tools profile is available"))?;
        let roaming = settings.join("roaming");
        let local = settings.join("local");
        fs::create_dir_all(&roaming)?;
        fs::create_dir_all(&local)?;
        let mut program = match self {
            Self::Vlc => {
                let mut p = Process::new(&source);
                p.current_dir(source.parent().unwrap())
                    .args([
                        "--no-one-instance",
                        "--no-qt-privacy-ask",
                        "--no-qt-updates-notif",
                        "--config",
                    ])
                    .arg(settings.join("vlc.conf"));
                p
            }
            Self::Mpc => {
                // MPC uses an INI beside its executable. Its private portable tree
                // keeps original-tool changes separate from the active player runtime.
                let portable = settings.join("portable");
                private_runtime(source.parent().unwrap(), &portable)?;
                let ini = portable.join("mpc-hc64.ini");
                match fs::OpenOptions::new()
                    .write(true)
                    .create_new(true)
                    .open(ini)
                {
                    Ok(mut new) => {
                        new.write_all(b"\xff\xfe[\0S\0e\0t\0t\0i\0n\0g\0s\0]\0\r\0\n\0")?
                    }
                    Err(error) if error.kind() == io::ErrorKind::AlreadyExists => (),
                    Err(error) => return Err(error),
                }
                let mut p = Process::new(portable.join("mpc-hc64.exe"));
                p.current_dir(&portable).arg("/new");
                p
            }
        };
        program
            .env("APPDATA", roaming)
            .env("LOCALAPPDATA", local)
            .spawn()
            .map(|_| ())
    }
}

fn profile_root(options: &Options) -> Option<PathBuf> {
    options.profile.clone().or_else(|| {
        env::var_os("LOCALAPPDATA").map(|path| PathBuf::from(path).join("MediaPlayer.GPUI"))
    })
}

pub(super) fn controlled_mpc_runtime(options: &Options) -> io::Result<PathBuf> {
    let source = options.runtime.join("runtimes/mpc-hc-x64");
    let root = profile_root(options).ok_or_else(|| io::Error::other("No private player profile is available"))?;
    let dest = std::path::absolute(root.join("userdata/mpc-compatibility/portable"))?;
    let ancestor = dest.ancestors().find(|directory| directory.exists())
        .ok_or_else(|| io::Error::other("The player profile directory is unavailable"))?;
    if fs::canonicalize(ancestor)?.starts_with(fs::canonicalize(&source)?) {
        return Err(io::Error::other("The player profile must be outside the MPC-HC runtime"));
    }
    // The controller seeds its renderer and audio settings in this directory.
    // A blank tool INI would bypass those controlled-playback defaults.
    private_runtime(&source, &dest)?;
    Ok(dest)
}

fn private_runtime(source: &Path, dest: &Path) -> io::Result<()> {
    fs::create_dir_all(dest)?;
    for entry in fs::read_dir(source)? {
        let entry = entry?;
        let kind = entry.file_type()?;
        let path = entry.path();
        let target = dest.join(entry.file_name());
        if kind.is_dir() {
            private_runtime(&path, &target)?;
        } else if kind.is_file() {
            // Do not import player preferences, histories, or playlists from the runtime.
            let extension = path.extension().and_then(|e| e.to_str()).unwrap_or("");
            if !["exe", "dll", "ax", "hlsl", "cso", "txt", "manifest"]
                .iter()
                .any(|e| extension.eq_ignore_ascii_case(e))
            {
                continue;
            }
            let current = entry.metadata()?;
            if fs::metadata(&target).is_ok_and(|old| {
                old.len() == current.len() && old.modified().ok() == current.modified().ok()
            }) {
                continue;
            }
            // Code modules are read-only inputs. Editable shaders and text files
            // always get independent copies in the original tool's own profile.
            let executable = ["exe", "dll", "ax", "cso"]
                .iter()
                .any(|e| extension.eq_ignore_ascii_case(e));
            if !executable && target.exists() {
                continue;
            }
            static NEXT: AtomicU64 = AtomicU64::new(0);
            loop {
                let unique = NEXT.fetch_add(1, Ordering::Relaxed);
                let temporary =
                    target.with_added_extension(format!("{}.{}.tmp", std::process::id(), unique));
                let linked = if executable {
                    match fs::hard_link(&path, &temporary) {
                        Ok(()) => true,
                        Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                        Err(_) => false,
                    }
                } else {
                    false
                };
                if !linked {
                    let mut out = match fs::OpenOptions::new()
                        .write(true)
                        .create_new(true)
                        .open(&temporary)
                    {
                        Ok(file) => file,
                        Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
                        Err(e) => return Err(e),
                    };
                    let copy = fs::File::open(&path)
                        .and_then(|mut input| io::copy(&mut input, &mut out))
                        .and_then(|_| {
                            out.set_times(fs::FileTimes::new().set_modified(current.modified()?))
                        });
                    drop(out);
                    if let Err(e) = copy {
                        let _ = fs::remove_file(&temporary);
                        return Err(e);
                    }
                }
                let publish = fs::rename(&temporary, &target);
                if let Err(e) = publish {
                    let _ = fs::remove_file(&temporary);
                    return Err(e);
                }
                break;
            }
        }
    }
    Ok(())
}

pub(super) fn rows(view: &MediaApp, menu: Menu, full: bool) -> Vec<Row> {
    let row = |label: &'static str, key, command, enabled| (label.into(), key, command, enabled);
    let ready = view.state.ready() && view.menu_session == view.state.generation;
    let has_media = view.current.is_some();
    let supports = |capability| view.state.supports(capability);
    match menu {
        Menu::Languages => {
            let has = |audio| ready && view.menu_tracks.iter().any(|(kind, _)| *kind == audio);
            let mut rows = vec![
                row(
                    "Audio track",
                    "›",
                    Command::Submenu(Menu::AudioTracks),
                    has(true),
                ),
                row(
                    "Subtitles",
                    "›",
                    Command::Submenu(Menu::SubtitleTracks),
                    has(false),
                ),
            ];
            if supports(Capability::ExternalSubtitles) {
                rows.push(row("Open subtitle file…", "", Command::SubtitleFile, ready));
            }
            rows
        }
        Menu::AudioTracks | Menu::SubtitleTracks => {
            let audio = menu == Menu::AudioTracks;
            let action = if audio {
                Action::AudioTrack
            } else {
                Action::SubtitleTrack
            };
            view.menu_tracks
                .iter()
                .filter(|(kind, _)| *kind == audio)
                .map(|(_, track)| {
                    let label: SharedString = if !audio && track.id == -1 && track.label.is_empty()
                    {
                        "Off".into()
                    } else {
                        track.label.clone().into()
                    };
                    (
                        label,
                        if track.selected { "✓" } else { "" },
                        Command::SelectTrack(view.menu_session, action, track.id),
                        ready,
                    )
                })
                .collect()
        }
        Menu::Overflow => {
            let video = view.state.extent != 0
                || view.current.as_deref().and_then(media_extension) == Some(true);
            let mut rows = vec![
                row("Properties", "", Command::Properties, has_media),
                row(
                    "Equalizer",
                    "",
                    Command::Equalizer,
                    ready && supports(Capability::Equalizer),
                ),
                row(
                    "Speed",
                    "›",
                    Command::Submenu(Menu::Speed),
                    has_media && ready,
                ),
                row("Cast to device", "", Command::CastUnavailable, false),
                row(
                    "Video settings",
                    "",
                    Command::Native(Action::RendererSettings, 0.0),
                    video && ready && supports(Capability::RendererSettings),
                ),
                row(
                    "Advanced controls",
                    "›",
                    Command::Submenu(Menu::TransportAdvanced),
                    true,
                ),
            ];
            if full && view.now_playing {
                rows.push(row(
                    "Menus",
                    "›",
                    Command::Submenu(Menu::TitleOverflow),
                    true,
                ));
            }
            rows
        }
        Menu::TransportAdvanced => vec![row(
            "Original player tools (separate window)",
            "›",
            Command::Submenu(Menu::OriginalTools),
            true,
        )],
        Menu::OriginalTools => vec![
            row(
                "VLC tools",
                "",
                Command::LaunchOriginalTool(Tool::Vlc),
                Tool::Vlc.available(&view.options),
            ),
            row(
                "MPC-HC tools",
                "",
                Command::LaunchOriginalTool(Tool::Mpc),
                Tool::Mpc.available(&view.options),
            ),
        ],
        _ => Vec::new(),
    }
}

pub(super) fn is_root(menu: Menu) -> bool {
    matches!(menu, Menu::Overflow | Menu::Languages)
}

pub(super) fn width(view: &MediaApp, menu: Menu, window: &Window) -> f32 {
    match menu {
        Menu::Overflow => 208.0,
        Menu::Languages => 146.0,
        Menu::TransportAdvanced => 308.0,
        Menu::OriginalTools => 160.0,
        Menu::Speed => 120.0,
        Menu::AudioTracks | Menu::SubtitleTracks => {
            let audio = menu == Menu::AudioTracks;
            let style = window.text_style();
            let mut width = 146.0_f32;
            for (_, track) in view.menu_tracks.iter().filter(|(kind, _)| *kind == audio) {
                let label: SharedString = track.label.clone().into();
                let run = gpui::TextRun {
                    len: label.len(),
                    font: gpui::font("Segoe UI"),
                    color: style.color,
                    background_color: None,
                    underline: None,
                    strikethrough: None,
                };
                let line = window
                    .text_system()
                    .shape_line(label, gpui::px(14.0), &[run], None);
                width = width.max(f32::from(line.width) + 58.0);
            }
            width.ceil()
        }
        _ => 250.0,
    }
}

pub(super) fn hover(
    view: &mut MediaApp,
    menu: Menu,
    row: usize,
    generation: u64,
    branch: bool,
    window: &mut Window,
    cx: &mut Context<MediaApp>,
) {
    if view.menu_bar.hot_row == Some((menu, row)) {
        return;
    }
    view.menu_bar.clear_row_hover();
    view.menu_bar.hot_row = Some((menu, row));
    if view.options.trace.is_some() {
        let p = window.mouse_position();
        view.options.record(&format!("menu-pointer enter {menu:?} {row} generation {generation} at {:.1},{:.1} dpi {:.2}",
            f32::from(p.x), f32::from(p.y), window.scale_factor()));
    }
    if view.menu == Some(menu) {
        view.menu_index = Some(row);
    }
    cx.notify();
    if view
        .menu_parents
        .iter()
        .any(|p| p.menu == menu && p.row == row)
    {
        return;
    }
    if !branch && view.menu == Some(menu) {
        return;
    }
    let Some(owner) = view
        .transport_windows
        .owner_for(window)
        .or_else(|| Window::window_handle(window).downcast::<MediaApp>())
    else {
        return;
    };
    // Respect the user's Windows submenu delay. The task belongs to this
    // uninterrupted hover and is cancelled on exit, keyboard input or dismissal.
    let mut milliseconds = 400u32;
    unsafe { SystemParametersInfoW(0x006a, 0, &mut milliseconds, 0); }
    view.menu_bar.hover_timer = Some(cx.spawn(async move |_, cx| {
        cx.background_executor().timer(std::time::Duration::from_millis(milliseconds.into())).await;
        let _ = owner.update(cx, |view, window, cx| {
            if !view.menu_instance(menu, generation) || view.menu_bar.hot_row != Some((menu, row)) {
                return;
            }
            if view.options.trace.is_some() {
                view.options.record(&format!("menu-pointer dwell {menu:?} {row} generation {generation}"));
            }
            if branch {
                view.activate_menu_item(menu, row, window, cx);
            } else if let Some(depth) = view.menu_parents.iter().position(|p| p.menu == menu) {
                view.menu_parents.truncate(depth + 1);
                view.back_menu();
                view.menu_index = Some(row);
                view.sync_menu_focus(window, cx);
                cx.notify();
            }
        });
    }));
}

pub(super) fn pointer_left(view: &mut MediaApp, group: Option<Menu>, cx: &mut Context<MediaApp>) {
    if let Some((menu, row)) = view.menu_bar.hot_row
        && group.is_none_or(|group| group == menu) {
        if view.options.trace.is_some() {
            view.options.record(&format!("menu-pointer leave {menu:?} {row}"));
        }
        view.menu_bar.clear_row_hover();
        cx.notify();
    }
}

impl MediaApp {
    pub(super) fn launch_original_tool(
        &mut self,
        tool: Tool,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if !tool.available(&self.options) || self.closing {
            return;
        }
        if self.state.playing() {
            self.native(Action::Pause, 0.0);
        }
        let options = self.options.clone();
        cx.spawn_in(window, async move |view, cx| {
            let result = cx
                .background_executor()
                .spawn(async move { tool.launch(&options) })
                .await;
            if let Err(error) = result {
                let _ = view.update(cx, |view, cx| {
                    view.error = Some(view.reports.ui_error("tools", "MediaApp::launch_original_tool", "The original player tools could not be opened.", format!("The original player tools could not be opened. {error}").into()));
                    cx.notify();
                });
            }
        })
        .detach();
    }
}

use gpui::{
    App, Bounds, Render, WeakEntity, WindowBackgroundAppearance, WindowHandle, WindowKind,
    WindowOptions, div, point, px, size,
};
use raw_window_handle::{HasWindowHandle, RawWindowHandle};
use std::time::Instant;

#[derive(Clone, Copy, PartialEq)]
pub(super) struct Panel {
    pub group: Menu,
    pub depth: usize,
    pub selected: Option<usize>,
    pub generation: u64,
    pub opened_at: Instant,
    pub below: bool,
    pub back: bool,
    pub full: bool,
}

struct Pane {
    view: WeakEntity<MediaApp>,
    spec: Panel,
    ready: bool,
    shown: bool,
    first_paint: Option<Instant>,
    extent: gpui::Size<gpui::Pixels>,
    reported_viewport: Option<gpui::Size<gpui::Pixels>>,
}
impl Render for Pane {
    fn render(&mut self, window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        // open_window draws its root immediately while the owner is being updated.
        // Its first real frame is scheduled after attachment to the verified owner.
        if !self.ready {
            return div().into_any_element();
        }
        let Some(owner) = self.view.upgrade() else {
            return div().into_any_element();
        };
        let mut spec = self.spec;
        let extent = self.extent;
        let state = owner.read(cx);
        if !state.menu_instance(spec.group, spec.generation) {
            // Returning to a parent renews its command generation, while its
            // opening timestamp identifies the same visibly open menu.
            if state.menu == Some(spec.group) && state.menu_opened_at == spec.opened_at {
                spec.generation = state.menu_generation;
                spec.selected = state.menu_index;
            } else if let Some(parent) = state.menu_parents.iter().find(|parent|
                parent.menu == spec.group && parent.opened_at == spec.opened_at) {
                spec.generation = parent.generation;
                spec.selected = Some(parent.row);
            } else {
                if self.shown && let Some(id) = hwnd(window) {
                    unsafe { ShowWindow(id, 0); }
                    self.shown = false;
                }
                return div().into_any_element();
            }
        }
        let key = (spec.group, spec.generation);
        spec.opened_at = *self.first_paint.get_or_insert_with(Instant::now);
        if !self.shown
            && let Some(handle) = Window::window_handle(window).downcast::<Pane>()
        {
            // The native paint callback submits this scene before it releases
            // the App and drains deferred effects. Never expose an empty swap chain.
            cx.defer(move |cx| {
                let _ = handle.update(cx, |pane, popup, cx| {
                    let Some(id) = hwnd(popup) else { return };
                    let Some(owner) = pane.view.upgrade() else { return };
                    if (pane.spec.group, pane.spec.generation) != key || pane.shown
                        || !owner.read(cx).menu_instance(key.0, key.1) {
                        return;
                    }
                    pane.shown = true;
                    unsafe { ShowWindow(id, 4); } // SW_SHOWNOACTIVATE
                    if owner.read(cx).options.trace.is_some() {
                        owner.read(cx).options.record(&format!(
                            "transport-popup-show {} hwnd {id:x} generation {} request-us {}",
                            pane.spec.depth, key.1, pane.spec.opened_at.elapsed().as_micros()
                        ));
                    }
                });
            });
        }
        let viewport = window.viewport_size();
        let report = self.reported_viewport.replace(viewport) != Some(viewport);
        owner.update(cx, |view, cx| {
            if report && view.options.trace.is_some() {
                view.options.record(&format!(
                    "transport-popup-layout {} viewport {}x{} panel {}x{}",
                    spec.depth,
                    f32::from(viewport.width),
                    f32::from(viewport.height),
                    f32::from(extent.width),
                    f32::from(extent.height)
                ));
            }
            let rect = Bounds::new(point(px(0.0), px(0.0)), extent);
            let palette = view.palette();
            div()
                .w(extent.width)
                .h(extent.height)
                .font_family("Segoe UI")
                .text_color(gpui::rgb(palette.text))
                .child(crate::controls::paint_flyout_panel(
                    view, &spec, rect, false, window, cx,
                ))
                .into_any_element()
        })
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default, Debug, PartialEq, Eq)]
struct Rect {
    left: i32,
    top: i32,
    right: i32,
    bottom: i32,
}
#[repr(C)]
#[derive(Default)]
struct Point {
    x: i32,
    y: i32,
}
#[repr(C)]
#[derive(Default)]
struct MonitorInfo {
    bytes: u32,
    monitor: Rect,
    work: Rect,
    flags: u32,
}
#[link(name = "user32")]
unsafe extern "system" {
    fn SystemParametersInfoW(action: u32, parameter: u32, value: *mut u32, flags: u32) -> i32;
    fn GetForegroundWindow() -> isize;
    fn PostMessageW(hwnd: isize, message: u32, w: usize, l: isize) -> i32;
    fn ClientToScreen(hwnd: isize, point: *mut Point) -> i32;
    fn MonitorFromRect(rect: *const Rect, flags: u32) -> isize;
    fn GetMonitorInfoW(monitor: isize, info: *mut MonitorInfo) -> i32;
    fn SetWindowLongPtrW(hwnd: isize, index: i32, value: isize) -> isize;
    fn GetWindowLongPtrW(hwnd: isize, index: i32) -> isize;
    fn SetWindowPos(hwnd: isize, after: isize, x: i32, y: i32, cx: i32, cy: i32, flags: u32)
    -> i32;
    fn GetWindow(hwnd: isize, which: u32) -> isize;
    fn ShowWindow(hwnd: isize, show: i32) -> i32;
}
fn hwnd(window: &Window) -> Option<isize> {
    match HasWindowHandle::window_handle(window).ok()?.as_raw() {
        RawWindowHandle::Win32(raw) => Some(raw.hwnd.get()),
        _ => None,
    }
}

fn client_to_monitor(
    hwnd: usize,
    trigger: Bounds<gpui::Pixels>,
    scale: f32,
) -> Option<(Point, Rect)> {
    let mut origin = Point::default();
    if hwnd == 0 || scale <= 0.0 || !scale.is_finite()
        || unsafe { ClientToScreen(hwnd as isize, &mut origin) } == 0
    {
        return None;
    }
    let device = |value: gpui::Pixels| (f32::from(value) * scale).round() as i32;
    let rect = Rect {
        left: origin.x + device(trigger.left()),
        top: origin.y + device(trigger.top()),
        right: origin.x + device(trigger.right()),
        bottom: origin.y + device(trigger.bottom()),
    };
    Some((origin, rect))
}

pub(super) fn client_work_area(
    hwnd: usize,
    trigger: Bounds<gpui::Pixels>,
    window: &Window,
) -> Option<Bounds<gpui::Pixels>> {
    let scale = window.scale_factor();
    let (origin, anchor) = client_to_monitor(hwnd, trigger, scale)?;
    let work = anchor.work_for()?;
    let dip = |value: i32| px(value as f32 / scale);
    Some(Bounds::new(
        point(dip(work.left - origin.x), dip(work.top - origin.y)),
        size(dip(work.right - work.left), dip(work.bottom - work.top)),
    ))
}

impl Rect {
    fn work_for(self) -> Option<Rect> {
        let mut info = MonitorInfo {
            bytes: std::mem::size_of::<MonitorInfo>() as u32,
            ..Default::default()
        };
        unsafe { (GetMonitorInfoW(MonitorFromRect(&self, 2), &mut info) != 0).then_some(info.work) }
    }
    fn place(self, window: isize, initial_owner_topmost: Option<bool>) -> bool {
        // Set the owner's z-band once. Moving an open pane must preserve focus
        // and the stacking order of all its siblings and its owner.
        let (after, flags) = if let Some(topmost) = initial_owner_topmost {
            (if topmost { -1 } else { -2 }, 0x10 | 0x20 | 0x200)
        } else {
            (0, 0x10 | 0x4 | 0x200) // NOACTIVATE | NOZORDER | NOOWNERZORDER
        };
        unsafe {
            SetWindowPos(
                window,
                after,
                self.left,
                self.top,
                self.right - self.left,
                self.bottom - self.top,
                flags,
            ) != 0
        }
    }
}
// Windows validates a reentrant WM_PAINT without drawing, and the normal
// display-link invalidation cannot wake a hidden popup. Keep this single
// outstanding presentation request alive until the first populated frame,
// replacement, closure or explicit in-client fallback.
fn await_first_paint(
    handle: WindowHandle<Pane>,
    spec: Panel,
    owner: WindowHandle<MediaApp>,
    cx: &mut Context<MediaApp>,
) {
    cx.spawn(async move |_, cx| {
        for retry in 0..=24 {
            cx.background_executor()
                .timer(std::time::Duration::from_millis(16))
                .await;
            let pending = handle.update(cx, |pane, popup, cx| {
                if pane.shown || !pane.ready
                    || (pane.spec.group, pane.spec.opened_at) != (spec.group, spec.opened_at)
                {
                    return None;
                }
                let hwnd = hwnd(popup)?;
                if retry == 0 && let Some(view) = pane.view.upgrade()
                    && view.read(cx).options.trace.is_some()
                {
                    view.read(cx).options.record(&format!(
                        "transport-popup-prime {} hwnd {hwnd:x} generation {}", spec.depth, pane.spec.generation
                    ));
                }
                popup.refresh();
                Some(retry < 24 && unsafe { PostMessageW(hwnd, 0x000f, 0, 0) } != 0)
            });
            match pending {
                Ok(Some(true)) => {}
                Ok(Some(false)) => {
                    let _ = owner.update(cx, |view, _, cx| {
                        if view.transport_windows.panes.get(spec.depth).is_some_and(|p|
                            p.handle == handle && p.spec.group == spec.group && p.spec.opened_at == spec.opened_at)
                        {
                            view.options.record("transport-popup native first frame unavailable; using in-client menus");
                            view.fallback_transport_windows(cx);
                        }
                    });
                    return;
                }
                _ => return,
            }
        }
    }).detach();
}

fn attach_popup(pane: isize, owner: isize, rect: Rect) -> bool {
    // The toolkit's generic PopUp is a global topmost window. Establish its
    // native owner and make it nonactivating before showing it for the first time.
    let owner_topmost = unsafe {
        let topmost = GetWindowLongPtrW(owner, -20) & 8 != 0; // WS_EX_TOPMOST
        SetWindowLongPtrW(pane, -8, owner); // GWLP_HWNDPARENT, top-level owner
        if GetWindow(pane, 4) != owner {
            return false;
        }
        let style = GetWindowLongPtrW(pane, -16);
        SetWindowLongPtrW(pane, -16, (style & !0x00cf0000) | 0x80000000u32 as isize);
        let extended = GetWindowLongPtrW(pane, -20);
        SetWindowLongPtrW(pane, -20, (extended & !0x00040000) | 0x08000080);
        // This HWND stays at its final bounds during the reveal. A DWM
        // outline or shadow would expose that rectangle ahead of the menu.
        // GPUI paints the themed outline, rounded surface and rows together.
        let disable_nonclient = 1u32; // DWMNCRP_DISABLED
        let no_border = 0xffff_fffeu32; // DWMWA_COLOR_NONE on Windows 11
        let _ = DwmSetWindowAttribute(pane, 2, &disable_nonclient, 4);
        let _ = DwmSetWindowAttribute(pane, 34, &no_border, 4);
        topmost
    };
    rect.place(pane, Some(owner_topmost))
}

#[link(name = "dwmapi")]
unsafe extern "system" {
    fn DwmSetWindowAttribute(hwnd: isize, attribute: u32, data: *const u32, len: u32) -> i32;
}

struct Hosted {
    handle: WindowHandle<Pane>,
    hwnd: isize,
    rect: Rect,
    spec: Panel,
    hot: Option<(Menu, usize)>,
}
#[derive(Default)]
pub(super) struct Windows {
    panes: Vec<Hosted>,
    owner: Option<WindowHandle<MediaApp>>,
    owner_was_active: bool,
    failed: Option<u64>,
    measured: Option<(u64, Menu, f32)>,
}
impl Windows {
    pub(super) fn is_empty(&self) -> bool {
        self.panes.is_empty()
    }
    pub(super) fn owner_for(&self, window: &Window) -> Option<WindowHandle<MediaApp>> {
        (window.window_handle().downcast::<Pane>().is_some())
            .then_some(self.owner)
            .flatten()
    }
    fn truncate(&mut self, count: usize, cx: &mut App) {
        for pane in self.panes.drain(count..).rev() {
            gpui_windows::set_video_scene(pane.hwnd as usize, None);
            unsafe {
                ShowWindow(pane.hwnd, 0);
            }
            let _ = pane
                .handle
                .update(cx, |_, window, _| window.remove_window());
        }
    }
    pub(super) fn close(&mut self, cx: &mut App) {
        self.truncate(0, cx);
        self.owner = None;
        self.owner_was_active = false;
        self.measured = None;
    }
    pub(super) fn lost_activation(&mut self, owner: isize) -> bool {
        let front = unsafe { GetForegroundWindow() };
        if front == owner || self.panes.iter().any(|pane| pane.hwnd == front) {
            self.owner_was_active = true;
            false
        } else {
            self.owner_was_active && front != 0
        }
    }
}

impl MediaApp {
    fn transport_root_generation(&self) -> u64 {
        self.menu_parents.first().map_or(self.menu_generation, |p| p.generation)
    }

    pub(super) fn transport_fallback_required(&self) -> bool {
        self.transport_windows.failed == Some(self.transport_root_generation())
    }

    fn fallback_transport_windows(&mut self, cx: &mut Context<Self>) {
        self.transport_windows.failed = Some(self.transport_root_generation());
        self.transport_windows.close(cx);
        cx.notify();
    }

    pub(super) fn sync_transport_windows(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        let Some(root) = self.menu_anchor().filter(|root| is_root(*root)) else {
            self.transport_windows.close(cx);
            return;
        };
        let Some(group) = self.menu else {
            return;
        };
        if self.closing {
            self.transport_windows.close(cx);
            return;
        }
        if self.transport_fallback_required() {
            return;
        }
        let Some(trigger) = crate::controls::menu_anchor_bounds(self, root, window) else {
            self.fallback_transport_windows(cx);
            return;
        };
        let Some(owner) = Window::window_handle(window).downcast::<MediaApp>() else {
            return;
        };
        let scale = window.scale_factor();
        let dp = |dip: f32| (dip * scale).round() as i32;
        let Some((_, anchor)) = client_to_monitor(self.hwnd, trigger, scale) else {
            self.fallback_transport_windows(cx);
            return;
        };
        let Some(mut work) = anchor.work_for() else {
            self.fallback_transport_windows(cx);
            return;
        };
        let gap = dp(4.0).max(1);
        work.left += gap;
        work.right -= gap;
        work.top += gap;
        work.bottom -= gap;
        if work.right <= work.left || work.bottom <= work.top {
            self.fallback_transport_windows(cx);
            return;
        }
        let stack: Vec<_> = self
            .menu_parents
            .iter()
            .map(|p| (p.menu, Some(p.row), p.generation, p.opened_at))
            .chain(std::iter::once((
                group,
                self.menu_index,
                self.menu_generation,
                self.menu_opened_at,
            )))
            .collect();
        self.transport_windows.owner = Some(owner);
        if self.transport_windows.lost_activation(self.hwnd as isize) {
            self.dismiss_menu();
            self.transport_windows.close(cx);
            self.sync_menu_focus(window, cx);
            cx.notify();
            return;
        }
        let mut previous = anchor;
        let mut row_top = anchor.top;
        let mut prefer_right = true;
        let mut changed = false;
        for (depth, (current, selected, generation, opened_at)) in stack.iter().copied().enumerate()
        {
            let track = matches!(current, Menu::AudioTracks | Menu::SubtitleTracks);
            // Layout needs only the number of tracks. Avoid formatting every
            // label in a long list on the owner window's playback updates.
            let rows = if track { Vec::new() } else {
                crate::controls::menu_rows(self, current, window.is_fullscreen())
            };
            let row_count = if track {
                self.menu_tracks.iter().filter(|(audio, _)| *audio == (current == Menu::AudioTracks)).count()
            } else { rows.len() };
            let measured = self
                .transport_windows
                .measured
                .filter(|&(g, m, _)| track && g == generation && m == current);
            let width_dip = measured
                .map(|(_, _, w)| w)
                .unwrap_or_else(|| width(self, current, window));
            if track {
                self.transport_windows.measured = Some((generation, current, width_dip));
            }
            let w = dp(width_dip).clamp(1, work.right - work.left);
            let count_dividers = |n: usize| {
                rows.iter()
                    .take(n)
                    .filter(|(_, _, c, _)| crate::controls::menu_separator(current, *c))
                    .count()
            };
            let h =
                dp(4.0 + row_count.max(1) as f32 * 32.0 + count_dividers(rows.len()) as f32 * 3.0)
                    .clamp(1, work.bottom - work.top);
            let (x, y, below) = if depth == 0 {
                let above = anchor.top - gap - h;
                let below = anchor.bottom + gap;
                let opens_below = above < work.top && work.bottom - below > anchor.top - work.top;
                (
                    (anchor.left + anchor.right - w) / 2,
                    if opens_below { below } else { above },
                    opens_below,
                )
            } else {
                let right = previous.right;
                let left = previous.left - w;
                let fits_right = right + w <= work.right;
                let fits_left = left >= work.left;
                if (prefer_right && !fits_right && fits_left)
                    || (!prefer_right && !fits_left && fits_right)
                {
                    prefer_right = !prefer_right;
                }
                if !fits_right && !fits_left {
                    prefer_right = work.right - previous.right >= previous.left - work.left;
                }
                (if prefer_right { right } else { left }, row_top, true)
            };
            let x = x.clamp(work.left, work.right - w);
            let y = y.clamp(work.top, work.bottom - h);
            // A long track list can grow above its selected row at the bottom
            // of the monitor. Keep the stationary reveal edge nearest that row.
            let below = if depth == 0 { below } else { y + h / 2 >= row_top + dp(16.0) };
            let rect = Rect {
                left: x,
                top: y,
                right: x + w,
                bottom: y + h,
            };
            let spec = Panel {
                group: current,
                depth,
                selected,
                generation,
                opened_at,
                below,
                back: false,
                full: window.is_fullscreen(),
            };
            previous = rect;
            let selected = selected.unwrap_or(0);
            row_top = (y + dp(2.0
                + selected as f32 * 32.0
                + count_dividers(selected + 1) as f32 * 3.0
                + f32::from(self.menu_scroll(current).offset().y)))
            .clamp(y, (y + h - dp(32.0)).max(y));
            let extent = size(px(w as f32 / scale), px(h as f32 / scale));
            let hot = self.menu_bar.hot_row.filter(|(menu, _)| *menu == current);
            if let Some(pane) = self.transport_windows.panes.get_mut(depth) {
                let moved = pane.rect != rect;
                let replacing = (pane.spec.group, pane.spec.opened_at) != (spec.group, spec.opened_at);
                if replacing && moved {
                    unsafe { ShowWindow(pane.hwnd, 0); }
                }
                if moved {
                    rect.place(pane.hwnd, None);
                    pane.rect = rect;
                }
                if moved || pane.spec != spec || pane.hot != hot {
                    pane.spec = spec;
                    pane.hot = hot;
                    let _ = pane.handle.update(cx, |pane, popup, cx| {
                        pane.spec = spec;
                        pane.extent = extent;
                        if replacing {
                            pane.first_paint = None;
                            if moved {
                                pane.shown = false;
                            }
                        }
                        if moved {
                            popup.bounds_changed(cx);
                        }
                        cx.notify();
                    });
                    if replacing {
                        if self.options.trace.is_some() {
                            self.options.record(&format!(
                                "transport-popup-reuse {depth} hwnd {:x} generation {generation}",
                                pane.hwnd
                            ));
                        }
                        unsafe { PostMessageW(pane.hwnd, 0x000f, 0, 0); } // WM_PAINT
                        await_first_paint(pane.handle, spec, owner, cx);
                    }
                }
            } else {
                let app = cx.weak_entity();
                let options = WindowOptions {
                    kind: WindowKind::PopUp,
                    // An owned nonactivating menu is always "inactive" to GPUI.
                    // Let its brief reveal and hover follow the display clock.
                    inactive_frame_interval: None,
                    show: false,
                    focus: false,
                    is_movable: false,
                    is_resizable: false,
                    is_minimizable: false,
                    display_id: window.display(cx).map(|d| d.id()),
                    window_background: WindowBackgroundAppearance::Transparent,
                    window_bounds: Some(gpui::WindowBounds::Windowed(Bounds::new(
                        point(px(0.), px(0.)),
                        size(px(w as f32 / scale), px(h as f32 / scale)),
                    ))),
                    ..Default::default()
                };
                let creation = Instant::now();
                let pane = cx.open_window(options, |_, cx| {
                    cx.new(|_| Pane {
                        view: app,
                        spec,
                        ready: false,
                        shown: false,
                        first_paint: None,
                        extent,
                        reported_viewport: None,
                    })
                });
                let attached = pane.ok().and_then(|handle| {
                    let result = handle.update(cx, |pane, popup, cx| {
                        let id = hwnd(popup)?;
                        if !attach_popup(id, self.hwnd as isize, rect) {
                            return None;
                        }
                        // Only the rounded exterior is transparent. The shared
                        // palette supplies an opaque interior on SDR, HDR and HC.
                        gpui_windows::set_video_scene(id as usize, Some(gpui_windows::VideoScene::transparent_popup()));
                        // Placement sends WM_SIZE while the popup root is being
                        // updated. Synchronize its GPUI viewport after Win32 returns.
                        popup.bounds_changed(cx);
                        pane.ready = true;
                        cx.notify();
                        let posted = unsafe { PostMessageW(id, 0x000f, 0, 0) }; // WM_PAINT
                        if posted == 0 {
                            gpui_windows::set_video_scene(id as usize, None);
                        }
                        (posted != 0).then_some(id)
                    });
                    if let Ok(Some(id)) = result {
                        Some((handle, id))
                    } else {
                        let _ = handle.update(cx, |_, w, _| w.remove_window());
                        None
                    }
                });
                let Some((handle, id)) = attached else {
                    self.options
                        .record("transport-popup native attachment failed; using in-client menus");
                    self.fallback_transport_windows(cx);
                    return;
                };
                self.options.record(&format!(
                    "transport-popup {depth} hwnd {id:x} owner {:x}",
                    self.hwnd
                ));
                if self.options.trace.is_some() {
                    self.options.record(&format!(
                        "transport-popup-create {depth} hwnd {id:x} generation {generation} create-attach-us {}",
                        creation.elapsed().as_micros()
                    ));
                }
                await_first_paint(handle, spec, owner, cx);
                self.transport_windows.panes.push(Hosted {
                    handle,
                    hwnd: id,
                    rect,
                    spec,
                    hot,
                });
                changed = true;
            }
        }
        if self.transport_windows.panes.len() > stack.len() {
            self.transport_windows.truncate(stack.len(), cx);
        }
        if changed {
            cx.notify();
        }
    }
}

#[derive(Clone, Copy)]
pub(super) struct TrackChange {
    media: u64,
    id: i32,
    next: Instant,
    expires: Instant,
    navigated_menu: Option<u64>,
}

impl MediaApp {
    pub(super) fn watch_track_change(&mut self, generation: u64, action: Action, id: i32) {
        let index = match action {
            Action::AudioTrack => 0,
            Action::SubtitleTrack => 1,
            _ => return,
        };
        let now = Instant::now();
        self.pending_tracks[index] = Some(TrackChange {
            media: generation,
            id,
            next: now + std::time::Duration::from_millis(150),
            expires: now + std::time::Duration::from_secs(5),
            navigated_menu: None,
        });
    }

    pub(super) fn track_menu_navigated(&mut self, menu: Menu) {
        let index = match menu {
            Menu::AudioTracks => 0,
            Menu::SubtitleTracks => 1,
            _ => return,
        };
        if let Some(change) = &mut self.pending_tracks[index] {
            change.navigated_menu = Some(self.menu_generation);
        }
    }

    pub(super) fn refresh_track_acknowledgements(&mut self, cx: &mut Context<Self>) {
        let now = Instant::now();
        for (slot, menu) in [Menu::AudioTracks, Menu::SubtitleTracks]
            .into_iter()
            .enumerate()
        {
            let Some(change) = self.pending_tracks[slot] else {
                continue;
            };
            if self.closing || self.state.generation != change.media || now >= change.expires {
                self.pending_tracks[slot] = None;
                continue;
            }
            if self.menu != Some(menu) || self.menu_session != change.media || now < change.next {
                continue;
            }
            let audio = slot == 0;
            let current = || {
                self.menu_tracks
                    .iter()
                    .filter(|(kind, _)| *kind == audio)
                    .map(|(_, track)| track)
            };
            if current().any(|track| track.id == change.id && track.selected) {
                self.pending_tracks[slot] = None;
                continue;
            }
            let old_focus = self
                .menu_index
                .and_then(|index| current().nth(index))
                .map(|track| track.id);
            // mp_poll contains no stream IDs. The same bridge enumeration used
            // when opening this menu carries the worker's confirmed selection.
            let Some(player) = &self.player else { continue };
            let tracks = player.tracks(audio);
            let Some(confirmed) = tracks
                .iter()
                .position(|track| track.id == change.id && track.selected)
            else {
                self.pending_tracks[slot] = Some(TrackChange {
                    next: now + std::time::Duration::from_millis(220),
                    ..change
                });
                continue;
            };
            if change.navigated_menu == Some(self.menu_generation) {
                // A user may already have navigated elsewhere. Preserve their
                // focused stream by ID and leave the manual scroll offset alone.
                self.menu_index =
                    old_focus.and_then(|id| tracks.iter().position(|track| track.id == id));
            } else {
                self.menu_index = Some(confirmed);
                self.menu_scroll(menu).scroll_to_item(confirmed);
            }
            self.menu_tracks.retain(|(kind, _)| *kind != audio);
            self.menu_tracks
                .extend(tracks.into_iter().map(|track| (audio, track)));
            self.pending_tracks[slot] = None;
            self.transport_windows.measured = None;
            if let Some(pane) = self
                .transport_windows
                .panes
                .iter()
                .find(|p| p.spec.group == menu)
            {
                let _ = pane.handle.update(cx, |_, _, cx| cx.notify());
            }
            if self.options.trace.is_some() {
                self.options.record(&format!(
                    "track-confirmed {menu:?} {} generation {} menu {}",
                    change.id, change.media, self.menu_generation
                ));
            }
            cx.notify();
        }
    }
}

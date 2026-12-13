//! One draft shared by the four tabs. No file opens or device access happens
//! until Play or Preview. Dropping the draft discards every pending selection.
#![forbid(unsafe_code)]

use super::{
    Command, Context, Engine, Entry, EntryKind, KeyDownEvent, MediaApp, OpenQueue, Path, PathBuf,
    Picker, PlayQueue, SharedString, SourceKind, Window, controls::ui_button, dialogs, import,
    search, source_route,
};
use gpui::{Div, FontWeight, Role, Stateful, div, prelude::*, px, rgb, rgba};
use media_player_client::CaptureSource;

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub(super) enum Tab {
    #[default]
    Files,
    Disc,
    Network,
    Capture,
}

const TABS: [(Tab, &str); 4] = [
    (Tab::Files, "File"),
    (Tab::Disc, "Disc"),
    (Tab::Network, "Network"),
    (Tab::Capture, "Capture device"),
];

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub(super) enum Disc {
    #[default]
    BluRay,
    Dvd,
    Audio,
    Video,
}

#[derive(Clone, Copy, Eq, PartialEq)]
pub(super) enum Browse {
    Files,
    Folder,
    Subtitle,
}

impl Browse {
    pub(super) fn label(self) -> &'static str {
        match self {
            Self::Files => "Add media files",
            Self::Folder => "Choose disc folder",
            Self::Subtitle => "Choose subtitle file",
        }
    }
}

#[derive(Clone, Copy)]
pub(super) enum Action {
    Show(Tab),
    Browse(Browse),
    Select(usize),
    Move(bool),
    Remove,
    ClearSubtitle,
    Disc(Disc),
    Drive(u8),
    Track(bool),
    Device(CaptureSource),
    Submit,
    Cancel,
}

#[derive(Default)]
pub(super) struct Panel {
    tab: Tab,
    files: Vec<PathBuf>,
    selected: usize,
    subtitle: Option<PathBuf>,
    disc: Disc,
    folders: [Option<PathBuf>; 2],
    drives: Vec<u8>,
    drive: Option<u8>,
    track: u8,
    device: Option<CaptureSource>,
    address: Option<Entry>,
    problem: Option<&'static str>,
}

pub(super) fn bluray_path(mut path: PathBuf) -> PathBuf {
    if !path
        .file_name()
        .is_some_and(|s| s.eq_ignore_ascii_case("BDMV") || s.eq_ignore_ascii_case("index.bdmv"))
    {
        path.push("BDMV");
    }
    path
}

pub(super) fn rejection(kind: SourceKind) -> &'static str {
    match kind {
        SourceKind::BluRay => "Choose a Blu-ray folder containing BDMV and index.bdmv.",
        SourceKind::AudioCd | SourceKind::Vcd => {
            "Insert a readable disc in the selected optical drive."
        }
        _ => "Choose a DVD folder containing VIDEO_TS.",
    }
}

pub(super) fn source_title(path: &Path, disc: bool) -> Option<SharedString> {
    match SourceKind::of(path, disc) {
        SourceKind::Address => Some("Network stream".into()),
        SourceKind::BluRay => {
            let folder = if path.file_name()?.eq_ignore_ascii_case("index.bdmv") {
                path.parent()?
            } else {
                path
            };
            Some(folder.parent().and_then(Path::file_name).map_or_else(
                || "Blu-ray".into(),
                |f| f.to_string_lossy().into_owned().into(),
            ))
        }
        SourceKind::AudioCd => Some("Audio CD".into()),
        SourceKind::Vcd => Some("Video CD".into()),
        SourceKind::Capture => Some(
            if path == Path::new("axle-preview:desktop") {
                "Desktop preview"
            } else {
                "Camera preview"
            }
            .into(),
        ),
        _ => None,
    }
}

impl Panel {
    pub(super) fn picked(&mut self, kind: Browse, paths: Vec<PathBuf>) {
        self.problem = None;
        match kind {
            Browse::Files => {
                if !import::droppable(&paths) {
                    self.problem =
                        Some("Choose audio, video or M3U playlists. No files were added.");
                } else if let Err(problem) =
                    PlayQueue::check_size(self.files.len().saturating_add(paths.len()))
                {
                    self.problem = Some(problem);
                } else if self.subtitle.is_some() {
                    self.problem = Some("Remove the subtitle before adding a second file.");
                } else {
                    self.selected = self.files.len();
                    self.files.extend(paths);
                }
            }
            Browse::Folder => {
                self.folders[usize::from(self.disc == Disc::Dvd)] = paths.into_iter().next()
            }
            Browse::Subtitle => {
                if let Some(path) = paths.into_iter().next() {
                    if path.extension().and_then(|s| s.to_str()).is_some_and(|e| {
                        ["srt", "ass", "ssa", "vtt", "sub", "idx", "smi", "sup"]
                            .iter()
                            .any(|s| e.eq_ignore_ascii_case(s))
                    }) {
                        self.subtitle = Some(path);
                    } else {
                        self.problem = Some("Choose a subtitle file such as SRT, ASS or VTT.");
                    }
                }
            }
        }
    }

    fn edit(&mut self, action: Action) {
        self.problem = None;
        let i = self.selected;
        match action {
            Action::Select(index) if index < self.files.len() => self.selected = index,
            Action::Move(down) if i < self.files.len() => {
                let to = if down { i + 1 } else { i.saturating_sub(1) };
                if to < self.files.len() {
                    self.files.swap(i, to);
                    self.selected = to;
                }
            }
            Action::Remove if i < self.files.len() => {
                self.files.remove(i);
                self.selected = i.min(self.files.len().saturating_sub(1));
                self.subtitle = None;
            }
            Action::ClearSubtitle => self.subtitle = None,
            Action::Disc(kind) => {
                self.disc = kind;
                if matches!(kind, Disc::Audio | Disc::Video) {
                    self.drives = source_route::optical_drives();
                    self.drive = self.drives.first().copied();
                    self.track = 1;
                }
            }
            Action::Drive(letter) if self.drives.contains(&letter) => self.drive = Some(letter),
            Action::Track(next) => {
                self.track = if next {
                    (self.track + 1).min(99)
                } else {
                    self.track.saturating_sub(1).max(1)
                }
            }
            Action::Device(kind) => self.device = Some(kind),
            _ => {}
        }
    }

    fn disc_path(&self) -> Option<PathBuf> {
        match self.disc {
            Disc::BluRay => self.folders[0].clone().map(bluray_path),
            Disc::Dvd => self.folders[1].clone(),
            Disc::Video => Some(format!("vcd:///{}:/", char::from(self.drive?)).into()),
            Disc::Audio => {
                Some(format!("cdda:///{}:/?track={}", char::from(self.drive?), self.track).into())
            }
        }
    }
}

impl MediaApp {
    pub(super) fn is_bluray(&self) -> bool {
        self.disc && self.current_source() == SourceKind::BluRay
    }

    pub(super) fn disc_keys_enabled(&self) -> bool {
        self.navigation
            .as_ref()
            .is_some_and(|n| n.interactive() || (self.is_bluray() && n.has_menu()))
    }

    pub(super) fn media_key(
        &mut self,
        event: &KeyDownEvent,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        let Some(panel) = &self.open_media else {
            return;
        };
        let key = event.keystroke.key.as_str();
        let modifiers = &event.keystroke.modifiers;
        let tab = panel.tab;
        let i = panel.selected;
        let action = match key {
            "tab" if modifiers.control => {
                let current = TABS.iter().position(|(t, _)| *t == tab).unwrap_or_default();
                Some(Action::Show(
                    TABS[(current + if modifiers.shift { 3 } else { 1 }) % TABS.len()].0,
                ))
            }
            "tab" => {
                if modifiers.shift {
                    window.focus_prev(cx);
                } else {
                    window.focus_next(cx);
                }
                None
            }
            // The editor owns Enter and Escape during IME composition.
            _ if self.entry_focus.is_focused(window) && tab == Tab::Network => {
                self.entry_key(event, window, cx);
                None
            }
            "escape" => Some(Action::Cancel),
            "enter" if !event.is_held && tab != Tab::Capture => Some(Action::Submit),
            "up" if tab == Tab::Files => Some(Action::Select(i.saturating_sub(1))),
            "down" if tab == Tab::Files => Some(Action::Select(i + 1)),
            "delete" if tab == Tab::Files => Some(Action::Remove),
            _ => None,
        };
        if let Some(action) = action {
            self.media_action(action, window, cx);
        }
        cx.stop_propagation();
    }

    pub(super) fn media_action(
        &mut self,
        action: Action,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) {
        if self.picker_open {
            return;
        }
        if let Action::Show(tab) = action {
            self.transport_windows.close(cx);
            let draft = self.open_media.get_or_insert_with(Panel::default);
            if draft.tab == Tab::Network {
                draft.address = self.entry.take();
            }
            draft.tab = tab;
            draft.problem = None;
            if tab == Tab::Network {
                self.entry = draft.address.take().or_else(|| {
                    Some(Entry {
                        kind: EntryKind::Network,
                        generation: self.state.generation,
                        edit: search::SearchEdit::selected(String::new()),
                        error: false,
                    })
                });
                window.focus(&self.entry_focus, cx);
            } else {
                window.focus(&self.focus, cx);
            }
            self.options.record(match tab {
                Tab::Files => "open media files",
                Tab::Disc => "open media disc",
                Tab::Capture => "open media capture",
                Tab::Network => "open media network",
            });
            cx.notify();
            return;
        }
        let Some(mut panel) = self.open_media.take() else {
            return;
        };
        match action {
            Action::Submit => {
                match panel.tab {
                    Tab::Files => {
                        if panel.files.is_empty() {
                            panel.problem = Some("Add at least one file to play.");
                        } else if let Some(subtitle) = panel.subtitle.take() {
                            if panel.files.len() == 1
                                && super::media_extension(&panel.files[0]).is_some()
                            {
                                self.request_open(
                                    panel.files.remove(0),
                                    false,
                                    OpenQueue::WithSubtitle(subtitle),
                                    cx,
                                );
                            } else {
                                panel.subtitle = Some(subtitle);
                                panel.problem =
                                    Some("Choose a single media file to use a subtitle.");
                            }
                        } else {
                            self.import_files(std::mem::take(&mut panel.files), false, cx);
                        }
                    }
                    Tab::Disc => {
                        if let Some(path) = panel.disc_path() {
                            self.open_source(path, true, cx);
                        } else {
                            panel.problem = Some("Choose a disc folder or optical drive first.");
                        }
                    }
                    Tab::Network => {
                        self.submit_entry(window, cx);
                        if self.entry.is_some() {
                            panel.problem = Some(
                                "Enter a supported stream address, for example https://host/video.",
                            );
                        }
                    }
                    Tab::Capture => {
                        if let Some(kind) = panel.device {
                            let label = match kind {
                                CaptureSource::Camera => "axle-preview:camera",
                                CaptureSource::Screen => "axle-preview:desktop",
                            };
                            self.request_open(label.into(), false, OpenQueue::Preview(kind), cx);
                        } else {
                            panel.problem = Some("Select a device to preview.");
                        }
                    }
                }
                if panel.problem.is_some() {
                    self.open_media = Some(panel);
                }
            }
            Action::Cancel => {
                self.entry = None;
                self.options.record("open media cancelled");
            }
            Action::Browse(kind) => {
                self.open_media = Some(panel);
                self.open_picker(Picker::Media(kind), window, cx);
            }
            other => {
                panel.edit(other);
                self.open_media = Some(panel);
            }
        }
        if self.open_media.is_none() {
            window.focus(&self.focus, cx);
        }
        cx.notify();
    }
}

fn row() -> Div {
    div().flex().flex_wrap().items_center().gap(px(6.0))
}

pub(super) fn render(
    view: &MediaApp,
    panel: &Panel,
    height: f32,
    width: f32,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let p = view.palette();
    let control =
        |id: &'static str, label: &'static str, action: Action, enabled: bool, on: bool| {
            ui_button(id, label, Command::Media(action), enabled, cx)
                .px(px(10.0))
                .flex_none()
                .text_size(px(13.0))
                .bg(if on { rgb(p.accent) } else { rgba(p.surface) })
                .text_color(rgb(if on { p.accent_ink } else { p.text }))
                .border_1()
                .border_color(rgba(p.border))
                .when(on, |button| {
                    button
                        .hover(move |s| s.bg(rgb(p.accent)))
                        .active(move |s| s.bg(rgb(p.accent)))
                })
                .child(label)
        };
    let mut tabs = row();
    for (tab, label) in TABS {
        let active = panel.tab == tab;
        tabs = tabs.child(
            ui_button(label, label, Command::Media(Action::Show(tab)), true, cx)
                .px(px(9.0))
                .flex_none()
                .flex_col()
                .gap(px(3.0))
                .text_color(rgb(if active { p.text } else { p.muted }))
                .when(active, |b| {
                    b.font_weight(FontWeight::SEMIBOLD).bg(rgba(p.surface))
                })
                .child(label)
                .child(
                    div()
                        .w(px(22.0))
                        .h(px(3.0))
                        .rounded(px(2.0))
                        .when(active, |bar| bar.bg(rgb(p.accent))),
                ),
        );
    }
    let mut body = div().flex().flex_col().gap(px(10.0)).min_w(px(0.0));
    let mut ready = true;
    match panel.tab {
        Tab::Files => {
            let len = panel.files.len();
            let selected = panel.selected;
            let start = selected / 5 * 5;
            let mut list = div()
                .flex()
                .flex_col()
                .bg(rgba(p.surface))
                .rounded(px(5.0))
                .border_1()
                .border_color(rgba(p.border))
                .p(px(4.0));
            if len == 0 {
                list = list.child(
                    div()
                        .p(px(14.0))
                        .text_color(rgb(p.muted))
                        .child("Add files or playlists in the order you want to play them."),
                );
            }
            for (i, path) in panel.files.iter().enumerate().skip(start).take(5) {
                let label: SharedString = path.to_string_lossy().into_owned().into();
                list = list.child(
                    ui_button(
                        ("open-media-row", i),
                        label.clone(),
                        Command::Media(Action::Select(i)),
                        true,
                        cx,
                    )
                    .px(px(8.0))
                    .justify_start()
                    .overflow_hidden()
                    .when(i == selected, |item| {
                        item.bg(rgb(p.popup))
                            .border_l_2()
                            .border_color(rgb(p.accent))
                    })
                    .child(div().text_ellipsis().overflow_hidden().child(label)),
                );
            }
            body = body.child(list).child(
                row()
                    .child(control(
                        "add-files",
                        "Add files…",
                        Action::Browse(Browse::Files),
                        panel.subtitle.is_none(),
                        false,
                    ))
                    .child(control(
                        "remove-media",
                        "Remove",
                        Action::Remove,
                        len > 0,
                        false,
                    ))
                    .child(control(
                        "media-up",
                        "Move up",
                        Action::Move(false),
                        selected > 0,
                        false,
                    ))
                    .child(control(
                        "media-down",
                        "Move down",
                        Action::Move(true),
                        selected + 1 < len,
                        false,
                    ))
                    .when(len > 5, |r| {
                        r.child(format!("{} of {len}", selected + 1))
                            .child(control(
                                "page-prev",
                                "Previous",
                                Action::Select(start.saturating_sub(5)),
                                start > 0,
                                false,
                            ))
                            .child(control(
                                "page-next",
                                "Next",
                                Action::Select(start + 5),
                                start + 5 < len,
                                false,
                            ))
                    }),
            );
            if let Some(sub) = &panel.subtitle {
                body = body.child(
                    row()
                        .child(control(
                            "remove-sidecar",
                            "Remove subtitle",
                            Action::ClearSubtitle,
                            true,
                            false,
                        ))
                        .child(
                            sub.file_name()
                                .unwrap_or_default()
                                .to_string_lossy()
                                .into_owned(),
                        ),
                );
            } else {
                body = body.child(
                    row()
                        .child(control(
                            "choose-sidecar",
                            "Add subtitle…",
                            Action::Browse(Browse::Subtitle),
                            len == 1 && super::media_extension(&panel.files[0]).is_some(),
                            false,
                        ))
                        .child(
                            div()
                                .text_color(rgb(p.muted))
                                .child("Available for one media file"),
                        ),
                );
            }
            ready = len > 0;
        }
        Tab::Disc => {
            let mut choices = row();
            for (disc, label) in [
                (Disc::BluRay, "Blu-ray"),
                (Disc::Dvd, "DVD"),
                (Disc::Audio, "Audio CD"),
                (Disc::Video, "SVCD / VCD"),
            ] {
                choices = choices.child(control(
                    label,
                    label,
                    Action::Disc(disc),
                    true,
                    panel.disc == disc,
                ));
            }
            body = body.child(choices);
            match panel.disc {
                Disc::BluRay | Disc::Dvd => {
                    let folder = &panel.folders[usize::from(panel.disc == Disc::Dvd)];
                    body = body.child(if panel.disc==Disc::BluRay {
                        "Choose the disc root or BDMV folder. Authored menus require a compatible disc and runtime."
                    } else { "Choose the disc root or VIDEO_TS folder." })
                    .child(div().rounded(px(5.0)).bg(rgba(p.surface)).px(px(10.0)).py(px(9.0)).overflow_hidden().text_ellipsis()
                        .child(folder.as_ref().map_or_else(|| "No folder selected".to_owned(),|path| path.to_string_lossy().into_owned())))
                    .child(row().child(control("choose-disc","Browse…",Action::Browse(Browse::Folder),true,false)));
                    ready = folder.is_some();
                    if panel.disc == Disc::BluRay {
                        body = body.child(div().text_color(rgb(p.muted)).child("Home opens the top menu. Use P for the pop-up, arrow keys to move and Enter to select."));
                    }
                }
                Disc::Audio | Disc::Video => {
                    let mut drives = row();
                    for &letter in &panel.drives {
                        let name: SharedString = format!("{}:", char::from(letter)).into();
                        drives = drives.child(
                            ui_button(
                                ("disc-drive", usize::from(letter)),
                                name.clone(),
                                Command::Media(Action::Drive(letter)),
                                true,
                                cx,
                            )
                            .px(px(10.0))
                            .when(panel.drive == Some(letter), |b| {
                                b.bg(rgb(p.accent)).text_color(rgb(p.accent_ink))
                            })
                            .child(name),
                        );
                    }
                    if panel.drives.is_empty() {
                        drives = drives.child("No optical drive found.");
                    }
                    body = body.child(drives.child(control(
                        "drives-refresh",
                        "Refresh",
                        Action::Disc(panel.disc),
                        true,
                        false,
                    )));
                    if panel.disc == Disc::Audio {
                        body = body.child(
                            row()
                                .child("Track")
                                .child(control(
                                    "track-minus",
                                    "−",
                                    Action::Track(false),
                                    panel.track > 1,
                                    false,
                                ))
                                .child(format!("{}", panel.track))
                                .child(control(
                                    "track-plus",
                                    "+",
                                    Action::Track(true),
                                    panel.track < 99,
                                    false,
                                )),
                        );
                    }
                    ready = panel.drive.is_some();
                }
            }
            body = body.child(div().text_size(px(12.0)).text_color(rgb(p.muted)).child(
                if panel.disc == Disc::Dvd {
                    "DVD navigation uses the selected compatible engine."
                } else {
                    "Uses the VLC engine for this disc only."
                },
            ));
        }
        Tab::Network => {
            body = body
                .child("Stream address")
                .child(search::entry_field(view, "Stream address", cx))
                .child(
                    div()
                        .text_color(rgb(p.muted))
                        .child("HTTP, HTTPS, RTSP, RTMP or MMS"),
                );
            if !view.options.engines.contains(&Engine::Vlc) {
                ready = false;
                body = body.child("Network playback requires the VLC component.");
            } else if view.route_for(SourceKind::Address).is_none() {
                body = body.child("Uses VLC for this stream only. Your file playback preference stays the same.");
            }
        }
        Tab::Capture => {
            body = body.child("Choose a live source")
                .child(row().child(control("device-camera","Default camera",Action::Device(CaptureSource::Camera),true,
                    panel.device==Some(CaptureSource::Camera)))
                    .child(control("device-desktop","Desktop",Action::Device(CaptureSource::Screen),true,
                        panel.device==Some(CaptureSource::Screen))))
                .child("Preview displays live video in this window. Camera audio is off. Nothing is recorded or added to history.")
                .child(div().text_color(rgb(p.muted)).child("Press Stop to end the preview."));
            ready = panel.device.is_some() && view.options.engines.contains(&Engine::Vlc);
        }
    }
    let preview = panel.tab == Tab::Capture;
    let submit = if preview { "Start preview" } else { "Play" };
    let margin = if width < 500.0 || height < 400.0 {
        12.0
    } else {
        22.0
    };
    let mut surface = dialogs::surface("open-media", "Open media", 558.0, height, p)
        .tab_group()
        .overflow_y_scroll()
        .p(px(margin))
        .gap(px(13.0))
        .text_size(px(14.0))
        .child(
            div()
                .text_size(px(20.0))
                .font_weight(FontWeight::SEMIBOLD)
                .child("Open media"),
        )
        .child(tabs)
        .child(body);
    if let Some(problem) = panel.problem {
        surface = surface.child(
            div()
                .id("media-validation")
                .role(Role::Alert)
                .aria_label(problem)
                .text_color(rgb(if p.high_contrast {
                    p.text
                } else if p.light {
                    0x981d24
                } else {
                    0xffb4aa
                }))
                .child(problem),
        );
    }
    dialogs::layer("open-media-layer").child(
        surface.child(
            row()
                .justify_end()
                .child(control("media-play", submit, Action::Submit, ready, true).min_w(px(96.0)))
                .child(
                    control("media-cancel", "Cancel", Action::Cancel, true, false).min_w(px(96.0)),
                ),
        ),
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn disc_root_and_index_are_lossless() {
        assert_eq!(
            bluray_path("D:/Movie".into()),
            PathBuf::from("D:/Movie/BDMV")
        );
        for path in ["D:/Movie/bdmv", "D:/Movie/BDMV/INDEX.BDMV"] {
            assert_eq!(bluray_path(path.into()), Path::new(path));
        }
    }
    #[test]
    fn draft_has_atomic_add_order_remove_and_sidecar_lifetime() {
        let mut panel = Panel::default();
        panel.picked(Browse::Files, vec!["a.mkv".into(), "b.mp4".into()]);
        panel.picked(Browse::Files, vec!["c.wav".into(), "bad.exe".into()]);
        assert!(panel.problem.is_some());
        assert_eq!(panel.files.len(), 2);
        panel.edit(Action::Move(true));
        assert_eq!(panel.files[0], Path::new("b.mp4"));
        panel.edit(Action::Remove);
        panel.picked(Browse::Subtitle, vec!["b.srt".into()]);
        panel.picked(Browse::Files, vec!["d.wav".into()]);
        assert_eq!(panel.files.len(), 1);
        panel.edit(Action::Remove);
        assert!(panel.subtitle.is_none() && panel.files.is_empty());
    }
    #[test]
    fn disc_selections_do_not_leak_between_formats() {
        let mut panel = Panel::default();
        panel.picked(Browse::Folder, vec!["D:/Movie".into()]);
        panel.edit(Action::Disc(Disc::Dvd));
        assert!(panel.disc_path().is_none());
        panel.edit(Action::Disc(Disc::BluRay));
        assert_eq!(panel.disc_path().unwrap(), Path::new("D:/Movie/BDMV"));
    }
}

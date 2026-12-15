//! Unified CommandRegistry-backed menu builder, popup layout, and flyout panel painter.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use gpui::{AnyElement, Bounds, Context, Role, SharedString, Window, div, point, prelude::*, px, rgb, size};

use crate::{
    Command, MediaApp, Menu, Page, TITLE_HEIGHT,
    appearance::CaptionStyle,
    commands::{CommandContext, CommandRegistry, MenuRole, MenuSlot, SESSION_CHANGED},
    library::Sort,
    media_title, menu_bar,
    playback::{
        Action, Capability, DelayTarget, DiscAction, LoopAction, NavigationKind, TransportLayout,
    },
};

use super::{
    clock,
    theme::{
        button, dark_linear_transport, flyout_surface, glyph, menu_control, submenu_toggle,
        system_glyph,
    },
    transport::volume_popup,
};

pub(super) const MENU_INSET: f32 = 8.0;
const MENU_ROW: f32 = 32.0;
const OPEN_MENU_ROW: f32 = 49.0;
const MENU_SEPARATOR: f32 = 7.0;

/// The pane revision rejects events from a dismissed menu. The media owner
/// independently rejects commands captured before the current playback session.
pub(crate) struct MenuEntry {
    pub label: SharedString,
    pub shortcut: &'static str,
    pub action: Command,
    pub separator: bool,
    checked: bool,
    role: MenuRole,
    owner: Option<u64>,
    disabled: Option<&'static str>,
}

impl MenuEntry {
    pub(crate) fn new(
        menu: Menu,
        label: impl Into<SharedString>,
        shortcut: &'static str,
        action: Command,
        enabled: bool,
    ) -> Self {
        let role = CommandRegistry::role_of(action);
        Self {
            label: label.into(),
            shortcut,
            action,
            role,
            checked: false,
            separator: menu_separator(menu, action),
            owner: match action {
                Command::Rtx(generation, _) | Command::SelectTrack(generation, ..) => {
                    Some(generation)
                }
                _ => None,
            },
            disabled: (!enabled).then_some(match action {
                Command::OpenNetwork => "Open network streams in the full player with VLC.",
                Command::SelectTrack(..)
                | Command::Submenu(Menu::AudioTracks | Menu::SubtitleTracks) => {
                    "No matching tracks are available."
                }
                _ => "Unavailable for the current source or player.",
            }),
        }
    }

    /// Construct a menu row directly from CommandRegistry metadata (A02).
    pub(crate) fn from_registry(
        menu: Menu,
        action: Command,
        ctx: &CommandContext,
        extra_enabled: bool,
    ) -> Self {
        let label = CommandRegistry::label_for(action, ctx);
        let shortcut = CommandRegistry::shortcut_for(menu, action);
        Self::new(menu, label, shortcut, action, extra_enabled)
    }

    /// Construct a menu row from a typed static `MenuSlot` (eliminates ad-hoc tuples).
    pub(crate) fn from_slot(
        menu: Menu,
        slot: MenuSlot,
        ctx: &CommandContext,
        extra_enabled: bool,
    ) -> Self {
        let label = slot
            .label
            .unwrap_or_else(|| CommandRegistry::label_for(slot.command, ctx));
        let shortcut = CommandRegistry::shortcut_for(menu, slot.command);
        Self::new(menu, label, shortcut, slot.command, extra_enabled)
    }

    pub(crate) fn checked(mut self, value: bool) -> Self {
        self.checked = value;
        self
    }

    fn bind(&mut self, session: u64, ctx: &CommandContext) {
        if CommandRegistry::spec_of(self.action).generation_gated {
            self.owner.get_or_insert(session);
            if session != ctx.generation {
                self.disabled = Some(SESSION_CHANGED);
                return;
            }
        }
        self.disabled = CommandRegistry::blocked(self.action, ctx).or(self.disabled);
    }

    pub fn enabled(&self) -> bool {
        self.disabled.is_none()
    }

    pub fn invocation(&self, generation: u64) -> Option<Command> {
        if self.owner.is_some_and(|owner| owner != generation) {
            return None;
        }
        self.enabled().then_some(self.action)
    }
}

pub(crate) fn menu_rows(view: &MediaApp, menu: Menu, full: bool) -> Vec<MenuEntry> {
    let ctx = CommandContext::from_view(view, full);
    let mut rows = build_menu(view, menu, full, &ctx);
    for row in &mut rows {
        row.bind(view.menu_session, &ctx);
    }
    rows
}

fn build_menu(view: &MediaApp, menu: Menu, full: bool, ctx: &CommandContext) -> Vec<MenuEntry> {
    use Command as C;
    let has_media = ctx.media;
    let can_play = has_media || ctx.queued;
    let reg = |action: Command, enabled: bool| MenuEntry::from_registry(menu, action, ctx, enabled);
    let custom = |label: &'static str, keys, action, enabled| {
        MenuEntry::new(menu, label, keys, action, enabled)
    };
    let tracks = |kind| {
        view.navigation
            .as_ref()
            .map_or_else(Vec::new, |navigation| {
                navigation
                    .tracks(kind)
                    .iter()
                    .map(|track| {
                        MenuEntry::new(
                            menu,
                            track.label.clone(),
                            "",
                            C::Navigate(kind, track.id),
                            true,
                        )
                        .checked(track.selected)
                    })
                    .collect()
            })
    };
    let dvd = |action: DiscAction| C::Navigate(NavigationKind::DiscMenu, action as i32);
    match menu {
        Menu::Media | Menu::Open => {
            let mut rows: Vec<MenuEntry> = CommandRegistry::MEDIA_OPEN_SLOTS
                .iter()
                .copied()
                .map(|slot| MenuEntry::from_slot(menu, slot, ctx, true))
                .collect();
            if menu == Menu::Media {
                rows.extend([
                    reg(C::Submenu(Menu::Recent), !view.recent.is_empty()),
                    reg(C::SavePlaylist, !view.queue.is_empty()),
                    reg(C::Properties, true),
                    reg(C::Close, true),
                ]);
            }
            rows
        }
        Menu::Recent => view
            .recent
            .iter()
            .take(20)
            .enumerate()
            .map(|(index, path)| {
                MenuEntry::new(menu, media_title(path), "", C::OpenRecent(index), true)
            })
            .collect(),
        Menu::Playback => vec![
            reg(C::PlayPause, true),
            reg(C::Native(Action::Stop, 0.0), true),
            reg(C::Previous, view.can_previous()),
            reg(C::Next, view.can_next()),
            reg(C::Native(Action::Back10, 0.0), true),
            reg(C::Native(Action::Forward30, 0.0), true),
            reg(C::GoTo, true),
            reg(C::Native(Action::NextFrame, 0.0), true),
            reg(C::Submenu(Menu::Speed), true),
            reg(C::Submenu(Menu::Bookmarks), true),
            reg(
                C::Submenu(Menu::AbRepeat),
                view.state.can_seek() || view.loop_markers.has_start(),
            ),
            reg(C::Submenu(Menu::DiscTitles), true),
            reg(C::Submenu(Menu::Chapters), true),
            reg(C::Submenu(Menu::Disc), true),
            reg(C::Native(Action::PreviousChapter, 0.0), true),
            reg(C::Native(Action::NextChapter, 0.0), true),
            reg(C::Shuffle, can_play),
            reg(C::Repeat, can_play),
            reg(C::Submenu(Menu::Advanced), has_media),
        ],
        Menu::Bookmarks => {
            let bookmarks = view
                .current
                .as_ref()
                .and_then(|path| view.bookmarks.get(path));
            let mut rows = vec![reg(C::AddBookmark, true)];
            if let Some(bookmarks) = bookmarks {
                rows.extend(bookmarks.iter().map(|seconds| {
                    MenuEntry::new(menu, clock(*seconds), "", C::SeekBookmark(*seconds), true)
                }));
                rows.push(reg(C::ClearBookmarks, !bookmarks.is_empty()));
            }
            rows
        }
        Menu::AbRepeat => {
            let markers = view.loop_markers;
            vec![
                MenuEntry::new(
                    menu,
                    if markers.has_start() {
                        format!("Set A  {}", clock(markers.start))
                    } else {
                        "Set A".into()
                    },
                    "",
                    C::Loop(LoopAction::SetStart),
                    true,
                ),
                MenuEntry::new(
                    menu,
                    if markers.active() {
                        format!("Set B  {}", clock(markers.end))
                    } else {
                        "Set B".into()
                    },
                    "",
                    C::Loop(LoopAction::SetEnd),
                    markers.has_start() && view.state.position > markers.start,
                ),
                reg(C::Loop(LoopAction::Clear), markers.has_start()),
            ]
        }
        Menu::Audio => {
            let has_audio = view.menu_tracks.iter().any(|(audio, _)| *audio);
            let mut rows: Vec<MenuEntry> = CommandRegistry::AUDIO_SLOTS
                .iter()
                .copied()
                .map(|slot| {
                    let enabled = !matches!(slot.command, C::Submenu(Menu::AudioTracks))
                        || has_audio;
                    MenuEntry::from_slot(menu, slot, ctx, enabled)
                })
                .collect();
            let mute = C::Native(Action::Mute, f64::from(!ctx.muted));
            rows.push(reg(mute, true));
            rows
        }
        Menu::Video => {
            let mut rows: Vec<MenuEntry> = CommandRegistry::VIDEO_BASE_SLOTS
                .iter()
                .copied()
                .map(|slot| MenuEntry::from_slot(menu, slot, ctx, true))
                .collect();
            let configured = ctx.supports(Capability::RtxConfigured);
            let toggle = CommandRegistry::vsr_toggle(
                view.menu_session,
                configured,
                ctx.supports(Capability::RtxRequested),
            );
            // Strictly hidden whenever active engine is unsupported, driver VSR is off,
            // or GPU is not RTX.
            if CommandRegistry::available(toggle, ctx) {
                rows.push(reg(toggle, true).checked(configured));
            }
            rows
        }
        Menu::Subtitle => {
            let has_subs = view.menu_tracks.iter().any(|(audio, _)| !audio);
            CommandRegistry::SUBTITLE_SLOTS
                .iter()
                .copied()
                .map(|slot| {
                    let enabled = !matches!(slot.command, C::Submenu(Menu::SubtitleTracks))
                        || has_subs;
                    MenuEntry::from_slot(menu, slot, ctx, enabled)
                })
                .collect()
        }
        Menu::SubtitleStyles => CaptionStyle::ALL
            .into_iter()
            .map(|style| {
                custom(style.label(), "", C::CaptionStyle(style), true)
                    .checked(style == view.appearance.captions)
            })
            .collect(),
        Menu::SubtitleTiming | Menu::AudioTiming => {
            let audio = menu == Menu::AudioTiming;
            let target = if audio {
                DelayTarget::Audio
            } else {
                DelayTarget::Subtitle
            };
            let requested = if audio {
                view.audio_delay
            } else {
                view.subtitle_delay
            };
            let delay = requested.unwrap_or(0);
            let adjust = |next| C::TimingDelay(target, next);
            vec![
                MenuEntry::new(
                    menu,
                    requested.map_or_else(
                        || "No delay requested".to_string(),
                        |ms| format!("Last requested  {ms} ms"),
                    ),
                    "",
                    adjust(0),
                    false,
                ),
                custom(
                    "50 ms earlier",
                    "",
                    adjust(delay.saturating_sub(50)),
                    delay.checked_sub(50).is_some(),
                ),
                custom(
                    "50 ms later",
                    "",
                    adjust(delay.saturating_add(50)),
                    delay.checked_add(50).is_some(),
                ),
                custom("Reset timing", "", adjust(0), true),
                reg(C::EnterDelay(target), true),
            ]
        }
        Menu::Tools => CommandRegistry::TOOLS_SLOTS
            .iter()
            .copied()
            .map(|slot| MenuEntry::from_slot(menu, slot, ctx, true))
            .collect(),
        Menu::View => vec![
            reg(C::Page(Page::Queue), true),
            reg(C::ShowPlaying, true),
            reg(C::Mini, has_media && !full),
            reg(C::Pin, !full).checked(view.pinned),
            reg(C::Submenu(Menu::Engine), true),
            reg(C::Submenu(Menu::Tools), true),
            reg(C::BugReports, true),
            reg(C::ToggleMenuBar, !full),
            reg(C::Page(Page::Settings), true),
        ],
        Menu::Volume => Vec::new(),
        Menu::Speed => [0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0, 3.0, 4.0]
            .into_iter()
            .map(|rate| {
                MenuEntry::new(menu, format!("{rate}×"), "", C::Native(Action::Rate, rate), true)
                    .checked(rate == view.state.rate)
            })
            .collect(),
        Menu::Engine => {
            let source = view.current_source();
            let mut rows = vec![custom(
                "Automatic",
                "",
                C::Engine(None),
                view.automatic_for_current().is_some(),
            )
            .checked(view.pinned_engine.is_none())];
            rows.extend(view.options.engines.iter().copied().map(|engine| {
                custom(
                    engine.label(),
                    "",
                    C::Engine(Some(engine)),
                    source.accepts(engine),
                )
                .checked(view.pinned_engine == Some(engine))
            }));
            rows
        }
        Menu::LibrarySort => Sort::ALL
            .into_iter()
            .map(|sort| {
                custom(sort.label(), "", C::LibrarySort(sort), true)
                    .checked(sort == view.browser.sort)
            })
            .collect(),
        Menu::LibraryFolders => std::iter::once(
            custom("All folders", "", C::ShowFolder(None), true)
                .checked(view.browser.folder.is_none()),
        )
        .chain(
            view.browser.data.locations[1]
                .iter()
                .enumerate()
                .map(|(index, path)| {
                    MenuEntry::new(
                        menu,
                        path.to_string_lossy().into_owned(),
                        "",
                        C::ShowFolder(Some(view.browser.location_row(false, index))),
                        true,
                    )
                    .checked(view.browser.folder.as_ref() == Some(path))
                }),
        )
        .collect(),
        Menu::LibraryAddTo => [
            custom("Play queue", "", C::QueueSelection(false), true),
            custom("New playlist…", "", C::CreatePlaylist(false), true),
        ]
        .into_iter()
        .chain(
            view.browser
                .data
                .playlists
                .iter()
                .enumerate()
                .map(|(index, path)| {
                    MenuEntry::new(
                        menu,
                        media_title(path),
                        "",
                        C::AddSelectionToPlaylist(view.browser.playlist_row(index)),
                        true,
                    )
                }),
        )
        .collect(),
        Menu::Playlist(target) => {
            use crate::PlaylistAction::{AddFiles, Enqueue, Play};
            let selected = view.browser.playlist_selection(target);
            let playable = selected.is_some_and(|s| s.playable());
            vec![
                custom("Play", "", C::Playlist(target, Play), playable),
                custom("Add to play queue", "", C::Playlist(target, Enqueue), playable),
                custom(
                    "Add files",
                    "",
                    C::Playlist(target, AddFiles),
                    selected.is_some(),
                ),
            ]
        }
        Menu::LibraryCard(card) => {
            let playable = view.browser.card_has_media(view.page, card);
            vec![
                custom("Play", "", C::PlayLibraryCard(card), playable),
                custom("Play next", "", C::QueueLibraryCard(card, true), playable),
                custom(
                    "Add to play queue",
                    "",
                    C::QueueLibraryCard(card, false),
                    playable,
                ),
            ]
        }
        Menu::Languages
        | Menu::AudioTracks
        | Menu::SubtitleTracks
        | Menu::Overflow
        | Menu::TransportAdvanced
        | Menu::OriginalTools => crate::transport_flyout::rows(view, menu, full, ctx),
        Menu::TitleOverflow => menu_bar::HEADINGS
            .iter()
            .map(|h| custom(h.label, "", C::Submenu(h.menu), true))
            .chain([reg(C::ToggleMenuBar, !full)])
            .collect(),
        Menu::Advanced => CommandRegistry::ADVANCED_SLOTS
            .iter()
            .copied()
            .map(|slot| MenuEntry::from_slot(menu, slot, ctx, true))
            .collect(),
        Menu::VideoTracks => tracks(NavigationKind::VideoTrack),
        Menu::DiscTitles => tracks(NavigationKind::Title),
        Menu::Chapters => tracks(NavigationKind::Chapter),
        Menu::Disc => {
            let mut rows = vec![
                custom(
                    "Open menu",
                    CommandRegistry::shortcut_for(menu, dvd(DiscAction::Open)),
                    dvd(DiscAction::Open),
                    ctx.has_disc_menu,
                ),
                custom(
                    "Move up",
                    CommandRegistry::shortcut_for(menu, dvd(DiscAction::Up)),
                    dvd(DiscAction::Up),
                    ctx.interactive_disc,
                ),
                custom(
                    "Move down",
                    CommandRegistry::shortcut_for(menu, dvd(DiscAction::Down)),
                    dvd(DiscAction::Down),
                    ctx.interactive_disc,
                ),
                custom(
                    "Move left",
                    CommandRegistry::shortcut_for(menu, dvd(DiscAction::Left)),
                    dvd(DiscAction::Left),
                    ctx.interactive_disc,
                ),
                custom(
                    "Move right",
                    CommandRegistry::shortcut_for(menu, dvd(DiscAction::Right)),
                    dvd(DiscAction::Right),
                    ctx.interactive_disc,
                ),
                custom(
                    "Activate selection",
                    CommandRegistry::shortcut_for(menu, dvd(DiscAction::Activate)),
                    dvd(DiscAction::Activate),
                    ctx.interactive_disc,
                ),
            ];
            if ctx.bluray {
                rows.push(custom(
                    "Pop-up menu",
                    CommandRegistry::shortcut_for(menu, dvd(DiscAction::Popup)),
                    dvd(DiscAction::Popup),
                    ctx.has_disc_menu,
                ));
            }
            rows
        }
    }
}

pub(crate) fn menu_anchor_bounds(
    view: &MediaApp,
    menu: Menu,
    window: &Window,
) -> Option<Bounds<gpui::Pixels>> {
    view.menu_anchors
        .borrow()
        .get(&menu)
        .filter(|(viewport, _)| *viewport == window.viewport_size())
        .map(|(_, bounds)| *bounds)
}

pub(crate) fn menu_separator(menu: Menu, command: Command) -> bool {
    matches!(
        (menu, command),
        (Menu::Languages, Command::SubtitleFile)
            | (
                Menu::Overflow,
                Command::Equalizer | Command::Submenu(Menu::TransportAdvanced)
            )
            | (Menu::Media, Command::SavePlaylist | Command::Close)
            | (
                Menu::Playback,
                Command::Native(Action::Back10, _) | Command::Shuffle
            )
            | (Menu::Audio, Command::VolumeDelta(5))
            | (Menu::Tools, Command::Properties | Command::Page(Page::Settings))
    )
}

pub(super) fn menu_popups(
    view: &MediaApp,
    layout: &TransportLayout,
    width: f32,
    height: f32,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Vec<AnyElement> {
    let Some(menu) = view.menu else {
        return Vec::new();
    };
    if menu == Menu::Volume {
        return vec![volume_popup(view, layout, width, height, window, cx).into_any_element()];
    }
    let anchor = view.menu_anchor().unwrap_or(menu);
    if crate::transport_flyout::is_root(anchor) && !view.transport_fallback_required() {
        return vec![
            div()
                .id("owned-flyout-focus")
                .track_focus(&view.menu_focus)
                .absolute()
                .size(px(0.0))
                .into_any_element(),
        ];
    }
    let title_menu = anchor.in_titlebar() || anchor == Menu::TitleOverflow;
    let expanded = view.expanded_menu_bar(window);
    let bottom_anchor = title_menu && view.mini_player(window.is_fullscreen());
    let prefers_below = (title_menu && !bottom_anchor)
        || matches!(
            anchor,
            Menu::Open
                | Menu::Engine
                | Menu::LibrarySort
                | Menu::LibraryFolders
                | Menu::LibraryAddTo
        );
    let transport = crate::transport_flyout::is_root(anchor);
    let vertical_inset = if transport { 2.0 } else { 5.0 };
    let divider_height = if transport { 3.0 } else { MENU_SEPARATOR };
    let title_x = if expanded && anchor.in_titlebar() {
        menu_bar::HEADINGS
            .iter()
            .take_while(|h| h.menu != anchor)
            .fold(menu_bar::FIRST_HEADING_X, |x, h| x + h.width)
    } else {
        MENU_INSET
    };
    let trigger = if title_menu && !expanded {
        menu_anchor_bounds(view, Menu::TitleOverflow, window)
    } else {
        menu_anchor_bounds(view, anchor, window)
    };
    let card = matches!(anchor, Menu::LibraryCard(_) | Menu::Playlist(_));
    let viewport = Bounds::new(point(px(0.0), px(0.0)), size(px(width), px(height)));
    let work = if card {
        let Some(trigger) = trigger else {
            return Vec::new();
        };
        crate::transport_flyout::client_work_area(view.hwnd, trigger, window)
            .map_or(viewport, |work| viewport.intersect(&work))
    } else {
        viewport
    };
    let x_min = f32::from(work.left()) + MENU_INSET;
    let x_max = f32::from(work.right()) - MENU_INSET;
    let y_min = f32::from(work.top()) + MENU_INSET;
    let y_max = f32::from(work.bottom()) - MENU_INSET;
    let full_width = (x_max - x_min).max(0.0);
    let full_height = (y_max - y_min).max(0.0);
    let preferred_width = if card {
        218.0
    } else if transport {
        crate::transport_flyout::width(view, anchor, window)
    } else {
        250.0
    };
    let menu_width = preferred_width.min(full_width);
    if menu_width == 0.0 || full_height == 0.0 {
        return Vec::new();
    }
    let gap = if card { 4.0 } else { 3.0 };
    let below = trigger.map_or(
        if title_menu { TITLE_HEIGHT } else { 92.0 },
        |bounds| f32::from(bounds.bottom()) + gap,
    );
    let above = trigger.map_or(
        height - layout.footer_height as f32,
        |bounds| f32::from(bounds.top()) - gap,
    );
    let stack: Vec<_> = view.open_panes().collect();
    let right_edge = x_max - menu_width;
    let mut left = trigger
        .map_or(if title_menu { title_x } else { right_edge }, |bounds| {
            if title_menu {
                f32::from(bounds.left())
            } else if card || transport {
                f32::from(bounds.left()) + (f32::from(bounds.size.width) - menu_width) / 2.0
            } else {
                f32::from(bounds.right()) - menu_width
            }
        })
        .max(x_min)
        .min(right_edge);
    let mut top = y_min;
    let mut used_left = left;
    let mut used_right = left + menu_width;
    let mut previous_row_top = 0.0;
    let mut panels = Vec::with_capacity(stack.len());
    for (depth, pane) in stack.into_iter().enumerate() {
        let crate::OpenPane {
            menu: group,
            selected,
            generation,
            opened_at,
        } = pane;
        let menu_width = if transport {
            crate::transport_flyout::width(view, group, window).min(full_width)
        } else {
            menu_width
        };
        let right_edge = x_max - menu_width;
        let rows = menu_rows(view, group, window.is_fullscreen());
        let row_height = if group == Menu::Open {
            OPEN_MENU_ROW
        } else {
            MENU_ROW
        };
        let divider_count = rows.iter().filter(|item| item.separator).count();
        let requested = rows.len().max(1) as f32 * row_height
            + divider_count as f32 * divider_height
            + 2.0 * vertical_inset;
        let panel_height;
        let below_anchor;
        let mut has_back_button = false;
        if depth == 0 {
            let available_above = (above - y_min).clamp(0.0, full_height);
            let available_below = (y_max - below).clamp(0.0, full_height);
            let show_below = if prefers_below {
                requested <= available_below || available_below >= available_above
            } else {
                requested > available_above && available_below > available_above
            };
            below_anchor = show_below;
            let space = if show_below {
                available_below
            } else {
                available_above
            };
            panel_height = requested.min(if space >= row_height + 2.0 * vertical_inset {
                space
            } else {
                full_height
            });
            let preferred_top = if show_below {
                below
            } else {
                above - panel_height
            };
            top = preferred_top.clamp(y_min, (y_max - panel_height).max(y_min));
        } else {
            let next_left = used_left - menu_width - 4.0;
            let next_right = used_right + 4.0;
            if next_right <= right_edge {
                left = next_right;
                used_right = left + menu_width;
            } else if next_left >= x_min {
                left = next_left;
                used_left = left;
            } else {
                panels.clear();
                left = left.clamp(x_min, right_edge.max(x_min));
                used_left = left;
                used_right = left + menu_width;
            }
            has_back_button = panels.is_empty();
            panel_height =
                (requested + if has_back_button { MENU_ROW } else { 0.0 }).min(full_height);
            let row_top = top + previous_row_top;
            top = row_top.clamp(y_min, (y_max - panel_height).max(y_min));
            below_anchor = top + panel_height * 0.5 >= row_top + MENU_ROW * 0.5;
        }
        let scroll = view.menu_scroll(group);
        let selected_row = selected.unwrap_or(0);
        let dividers_before = rows
            .iter()
            .take(selected_row + 1)
            .filter(|item| item.separator)
            .count();
        previous_row_top = (vertical_inset
            + selected_row as f32 * row_height
            + dividers_before as f32 * divider_height
            + f32::from(scroll.offset().y)
            + if has_back_button { MENU_ROW } else { 0.0 })
        .clamp(0.0, (panel_height - row_height).max(0.0));
        let rect = Bounds::new(
            point(px(left), px(top)),
            size(px(menu_width), px(panel_height)),
        );
        let spec = crate::transport_flyout::Panel {
            group,
            depth,
            generation,
            media_generation: view.menu_session,
            selected,
            opened_at,
            below: below_anchor,
            back: has_back_button,
            full: window.is_fullscreen(),
        };
        panels.push(paint_flyout_panel(view, &spec, rect, false, window, cx));
    }
    panels
}

pub(crate) fn paint_flyout_panel(
    view: &MediaApp,
    spec: &crate::transport_flyout::Panel,
    rect: Bounds<gpui::Pixels>,
    _backdrop: bool,
    window: &Window,
    cx: &Context<MediaApp>,
) -> AnyElement {
    let group = spec.group;
    let transport = view
        .menu_anchor()
        .is_some_and(crate::transport_flyout::is_root);
    let depth = spec.depth;
    let generation = spec.generation;
    let selected = spec.selected;
    let has_back_button = spec.back;
    let menu = view.menu.unwrap_or(group);
    let palette = view.palette();
    let material = menu_bar::Material::for_view(view, palette);
    let dark_transport = transport && dark_linear_transport(view, palette);
    let rows = menu_rows(view, group, spec.full);
    let playing = view.state.playing();
    let icon_for = |command| CommandRegistry::icon_for(group, command, playing);
    let icon_column = group != Menu::Languages
        && rows
            .iter()
            .any(|item| item.checked || icon_for(item.action).is_some());
    let row_height = if group == Menu::Open {
        OPEN_MENU_ROW
    } else {
        MENU_ROW
    };
    let scroll = view.menu_scroll(group);
    let menu_width = f32::from(rect.size.width);
    let panel_height = f32::from(rect.size.height);
    let menu_name = if depth > 0 {
        let Some(parent) = view.menu_parents.get(depth - 1) else {
            return div().into_any_element();
        };
        menu_rows(view, parent.menu, spec.full)
            .get(parent.row)
            .map(|r| r.label.clone())
    } else {
        match group {
            Menu::Overflow => Some("More options".into()),
            Menu::Languages => Some("Languages and subtitles".into()),
            _ => menu_bar::heading(group).map(|i| menu_bar::HEADINGS[i].label.into()),
        }
    };
    let panel = flyout_surface(
        div()
            .id(("popup", depth))
            .role(Role::Menu)
            .when_some(menu_name, |panel, name| panel.aria_label(name))
            .when(group == menu, |panel| panel.track_focus(&view.menu_focus))
            .block_mouse_except_scroll()
            .on_mouse_move(cx.listener(move |app, _, _, cx| {
                crate::transport_flyout::pointer_left(app, None, cx);
                cx.stop_propagation();
            }))
            .on_mouse_exit(cx.listener(move |app, _, _, cx| {
                crate::transport_flyout::pointer_left(app, Some(group), cx);
            }))
            .absolute()
            .w(px(menu_width))
            .h(px(panel_height))
            .px(px(4.0))
            .py(px(if transport { 1.0 } else { 4.0 }))
            .flex()
            .flex_col()
            .text_size(px(14.0))
            .when(palette.high_contrast, |panel| {
                panel.text_color(rgb(palette.menu_text))
            })
            .when(has_back_button, |popup| {
                popup.child(
                    menu_control("back-menu", "Back", Command::BackMenu, view, cx)
                        .w_full()
                        .flex_none()
                        .px(px(10.0))
                        .justify_start()
                        .gap(px(8.0))
                        .child(glyph("\u{e72b}", 12.0))
                        .child("Back"),
                )
            })
            .when(rows.is_empty(), |popup| {
                popup.child(
                    div()
                        .p(px(8.0))
                        .text_color(rgb(if palette.high_contrast {
                            palette.menu_text
                        } else {
                            palette.muted
                        }))
                        .child("No available tracks"),
                )
            })
            .child(
                div()
                    .id("menu-rows")
                    .min_h_0()
                    .flex_1()
                    .overflow_y_scroll()
                    .track_scroll(&scroll)
                    .when(
                        matches!(group, Menu::AudioTracks | Menu::SubtitleTracks),
                        |list| {
                            list.on_scroll(cx.listener(move |view, _, _, _| {
                                view.track_menu_navigated(group)
                            }))
                        },
                    )
                    .flex()
                    .flex_col()
                    .children(rows.into_iter().enumerate().map(|(index, item)| {
                        let enabled = item.enabled();
                        let MenuEntry {
                            label,
                            shortcut: keys,
                            action: command,
                            separator: has_separator,
                            checked,
                            role,
                            disabled,
                            ..
                        } = item;
                        let opens_submenu = role == MenuRole::Submenu;
                        let choice = matches!(
                            command,
                            Command::SelectTrack(..) | Command::CaptionStyle(_)
                        );
                        let icon = if checked
                            && (!choice
                                || matches!(group, Menu::AudioTracks | Menu::SubtitleTracks))
                        {
                            Some("\u{e73e}")
                        } else {
                            icon_for(command)
                        };
                        let description = (group == Menu::Open)
                            .then(|| CommandRegistry::help_for(command));
                        let hovered_in_group =
                            view.menu_bar.hot_row.filter(|(menu, _)| *menu == group);
                        let highlighted = hovered_in_group
                            .map_or(selected == Some(index), |(_, row)| row == index);
                        let filled =
                            highlighted || (group == Menu::Languages && checked && choice);
                        let row_ink = if !enabled {
                            palette.disabled_text
                        } else if filled {
                            palette.accent_ink
                        } else {
                            palette.menu_text
                        };
                        let detail_ink = if palette.high_contrast {
                            row_ink
                        } else {
                            palette.muted
                        };
                        let mark_ink = if palette.high_contrast {
                            row_ink
                        } else {
                            palette.accent
                        };
                        div()
                            .flex_none()
                            .when(has_separator, |row| {
                                row.child(
                                    div()
                                        .mx(px(6.0))
                                        .my(px(if transport { 1.0 } else { 3.0 }))
                                        .h(px(1.0))
                                        .bg(material.divider),
                                )
                            })
                            .child(
                                button(
                                    ("menu-command", index),
                                    label.clone(),
                                    Command::MenuItem(group, index, generation),
                                    enabled,
                                    cx,
                                )
                                .role(Role::MenuItem)
                                .when(!enabled && dark_transport, |item| {
                                    item.opacity(1.0).text_color(rgb(0x7b7b7b))
                                })
                                .when(palette.high_contrast, |item| {
                                    item.opacity(1.0).text_color(rgb(row_ink))
                                })
                                .when(group == menu && selected == Some(index), |row| {
                                    row.aria_active_descendant()
                                })
                                .when(role == MenuRole::Choice, |item| {
                                    item.role(Role::MenuItemRadio)
                                })
                                .when(matches!(role, MenuRole::Choice | MenuRole::Toggle), |item| {
                                    item.aria_toggled(if checked {
                                        gpui::Toggled::True
                                    } else {
                                        gpui::Toggled::False
                                    })
                                })
                                .h(px(row_height))
                                .relative()
                                .w_full()
                                .px(px(10.0))
                                .gap(px(10.0))
                                .justify_between()
                                .when(enabled, |row| {
                                    row.on_mouse_move(cx.listener(move |app, _, window, cx| {
                                        if app.menu_instance(group, generation) {
                                            crate::transport_flyout::hover(
                                                app,
                                                group,
                                                index,
                                                generation,
                                                opens_submenu,
                                                window,
                                                cx,
                                            );
                                            cx.stop_propagation();
                                        }
                                    }))
                                    .active(move |style| style.text_color(rgb(detail_ink)))
                                    .focus_visible(move |style| {
                                        style.border_1().border_color(rgb(if palette.high_contrast
                                        {
                                            row_ink
                                        } else {
                                            palette.text
                                        }))
                                    })
                                })
                                .when(filled, |row| {
                                    row.child(menu_bar::highlight(palette, material, cx))
                                })
                                .when(group == Menu::Languages && checked && choice, |row| {
                                    row.child(
                                        div()
                                            .absolute()
                                            .left(px(0.0))
                                            .top(px(8.0))
                                            .w(px(3.0))
                                            .h(px(16.0))
                                            .rounded(px(2.0))
                                            .bg(rgb(mark_ink)),
                                    )
                                })
                                .when(opens_submenu && enabled, |row| {
                                    submenu_toggle(row, view, group, index, generation, cx)
                                })
                                .when_some(disabled.or(description), |button, text| {
                                    button.aria_description(text)
                                })
                                .when(icon_column, |row| {
                                    row.child(
                                        div()
                                            .w(px(16.0))
                                            .flex_none()
                                            .when(
                                                checked
                                                    && choice
                                                    && !matches!(
                                                        group,
                                                        Menu::AudioTracks | Menu::SubtitleTracks
                                                    ),
                                                |column| {
                                                    column.child(
                                                        div()
                                                            .w(px(3.0))
                                                            .h(px(16.0))
                                                            .rounded(px(2.0))
                                                            .bg(rgb(mark_ink)),
                                                    )
                                                },
                                            )
                                            .when(checked, |icon| icon.text_color(rgb(mark_ink)))
                                            .when_some(icon, |column, icon| {
                                                column.child(if group == Menu::Overflow {
                                                    glyph(icon, 16.0)
                                                } else {
                                                    system_glyph(icon, 16.0)
                                                })
                                            }),
                                    )
                                })
                                .child(
                                    div()
                                        .min_w(px(0.0))
                                        .flex_1()
                                        .flex()
                                        .flex_col()
                                        .child(menu_bar::label_ink(
                                            div().truncate().child(label),
                                            highlighted && !palette.high_contrast,
                                            cx,
                                        ))
                                        .when_some(description, |content, text| {
                                            content.child(
                                                div()
                                                    .truncate()
                                                    .text_size(px(12.0))
                                                    .text_color(rgb(detail_ink))
                                                    .child(text),
                                            )
                                        }),
                                )
                                .when(
                                    !matches!(group, Menu::AudioTracks | Menu::SubtitleTracks)
                                        && (group != Menu::Languages || opens_submenu),
                                    |row| {
                                        row.child(
                                            div()
                                                .flex_none()
                                                .text_size(px(12.0))
                                                .text_color(rgb(detail_ink))
                                                .when(
                                                    !opens_submenu && !checked && !keys.is_empty(),
                                                    |mark| mark.child(keys),
                                                )
                                                .when(opens_submenu, |mark| {
                                                    mark.child(system_glyph("\u{e76c}", 10.0))
                                                }),
                                        )
                                    },
                                ),
                            )
                    })),
            ),
        palette,
    );
    menu_bar::reveal(
        panel.bg(material.panel).border_color(material.outline),
        rect,
        spec.below,
        spec.opened_at,
        window,
        cx,
    )
}

#[cfg(test)]
mod menu_policy_tests {
    use super::*;
    use crate::playback::Engine;

    fn playing(engine: Engine, bits: u32) -> CommandContext {
        CommandContext {
            generation: 12,
            engine,
            has_vlc: true,
            has_dvd_route: true,
            has_capture_route: true,
            media: true,
            queued: false,
            ready: true,
            playing: true,
            opening: false,
            seek: true,
            video: true,
            disc: false,
            bluray: false,
            has_disc_menu: false,
            interactive_disc: false,
            fullscreen: false,
            mini: false,
            muted: false,
            shuffled: false,
            show_menu_bar: true,
            now_playing: true,
            capabilities: bits,
        }
    }

    fn entry(menu: Menu, action: Command, session: u64, ctx: &CommandContext) -> MenuEntry {
        let mut row = MenuEntry::new(menu, "test", "", action, true);
        row.bind(session, ctx);
        row
    }

    #[test]
    fn no_file_opening_and_retirement_preserve_queue_play_stop_and_replay() {
        let active = playing(Engine::Vlc, u32::MAX);
        let stopped = CommandContext {
            ready: false,
            playing: false,
            seek: false,
            ..active
        };
        let empty = CommandContext {
            media: false,
            ..stopped
        };
        let opening = CommandContext {
            opening: true,
            ..stopped
        };
        let queued = CommandContext {
            queued: true,
            ..empty
        };
        let stop = Command::Native(Action::Stop, 0.0);
        let accepts = |ctx: &CommandContext, action| CommandRegistry::blocked(action, ctx).is_none();
        assert!(!accepts(&empty, Command::PlayPause));
        assert!(accepts(&queued, Command::PlayPause));
        assert!(accepts(&stopped, Command::PlayPause));
        assert!(!accepts(&opening, Command::PlayPause));
        assert!(accepts(&opening, stop));
        assert!(!accepts(&stopped, stop));
        for state in [empty, opening, stopped, queued] {
            for action in [
                Command::VolumeDelta(-5),
                Command::VolumeDelta(5),
                Command::Equalizer,
                Command::SaveSnapshot,
                Command::SubtitleFile,
                Command::Submenu(Menu::Speed),
                Command::Native(Action::Rate, 1.25),
                Command::Native(Action::NextFrame, 0.0),
                Command::Rtx(12, true),
                Command::Native(Action::RendererSettings, 0.0),
                Command::GoTo,
                Command::SelectTrack(12, Action::AudioTrack, 9),
            ] {
                assert!(!accepts(&state, action));
            }
        }
    }

    #[test]
    fn title_overflow_and_direct_dispatch_agree_on_ready_state_capabilities() {
        for engine in [Engine::Vlc, Engine::MpcNative] {
            let ctx = playing(engine, u32::MAX);
            assert!(CommandRegistry::blocked(Command::VolumeDelta(5), &ctx).is_none());
            assert!(CommandRegistry::blocked(Command::VolumeDelta(-5), &ctx).is_none());
        }
        for (command, feature) in [
            (Command::Equalizer, Capability::Equalizer),
            (
                Command::Native(Action::RendererSettings, 0.0),
                Capability::RendererSettings,
            ),
            (
                Command::Native(Action::NextFrame, 0.0),
                Capability::FrameStep,
            ),
            (Command::SubtitleFile, Capability::ExternalSubtitles),
            (Command::SaveSnapshot, Capability::Snapshot),
            (Command::Submenu(Menu::Chapters), Capability::Chapters),
        ] {
            for bits in [0, feature as u32] {
                let ctx = playing(Engine::Vlc, bits);
                let direct = CommandRegistry::blocked(command, &ctx).is_none();
                assert_eq!(direct, bits != 0);
                for menu in [Menu::Overflow, Menu::Video, Menu::Tools, Menu::Playback] {
                    let row = entry(menu, command, 12, &ctx);
                    assert_eq!(row.enabled(), direct);
                    assert_eq!(row.invocation(12).is_some(), direct);
                    assert!(row.invocation(13).is_none());
                }
            }
        }
        let audio = CommandContext {
            video: false,
            ..playing(Engine::Vlc, u32::MAX)
        };
        assert!(
            CommandRegistry::blocked(Command::Native(Action::RendererSettings, 0.0), &audio)
                .is_some()
        );
        let no_caps = playing(Engine::Vlc, 0);
        assert!(CommandRegistry::blocked(Command::Native(Action::Rate, 1.5), &no_caps).is_none());
        assert!(CommandRegistry::blocked(Command::Native(Action::Back10, 0.0), &no_caps).is_none());
    }

    #[test]
    fn vsr_requires_current_session_hardware_support_and_a_compatible_renderer() {
        assert!(matches!(
            CommandRegistry::vsr_toggle(12, false, false),
            Command::Rtx(12, true)
        ));
        assert!(matches!(
            CommandRegistry::vsr_toggle(12, false, true),
            Command::Rtx(12, false)
        ));
        assert!(matches!(
            CommandRegistry::vsr_toggle(12, true, true),
            Command::Rtx(12, false)
        ));
        assert!(matches!(
            CommandRegistry::vsr_toggle(12, true, false),
            Command::Rtx(12, false)
        ));
        for engine in Engine::ALL {
            let with_rtx = playing(engine, Capability::RtxAvailable as u32);
            let without_rtx = playing(engine, 0);
            for enabled in [false, true] {
                let action = Command::Rtx(12, enabled);
                let row = entry(Menu::Video, action, 12, &with_rtx);
                assert!(row.role == MenuRole::Toggle);
                assert_eq!(row.enabled(), CommandRegistry::engine_supports_rtx_vsr(engine));
                assert!(row.invocation(13).is_none());
                assert!(!entry(Menu::Video, action, 12, &without_rtx).enabled());
                assert!(!entry(Menu::Video, action, 11, &with_rtx).enabled());
                assert!(!entry(Menu::Video, Command::Rtx(11, enabled), 12, &with_rtx).enabled());
            }
        }
    }

    #[test]
    fn disabled_rows_and_session_snapshots_cannot_be_revived_by_capabilities() {
        let state = playing(Engine::MpcNative, u32::MAX);
        let action = Command::SelectTrack(12, Action::SubtitleTrack, -1);
        let mut off = MenuEntry::new(Menu::SubtitleTracks, "Off", "", action, false).checked(true);
        off.bind(12, &state);
        assert!(off.checked && off.role == MenuRole::Choice && off.shortcut.is_empty());
        assert!(off.invocation(12).is_none());
        for action in [
            action,
            Command::Navigate(NavigationKind::VideoTrack, 5),
            Command::TimingDelay(DelayTarget::Subtitle, -50),
            Command::SeekBookmark(23.0),
        ] {
            assert!(!entry(Menu::Playback, action, 11, &state).enabled());
            assert!(entry(Menu::Playback, action, 12, &state).invocation(13).is_none());
        }
        assert!(
            !entry(Menu::Audio, Command::EnterDelay(DelayTarget::Audio), 12, &state).enabled()
        );
        assert!(
            entry(Menu::Subtitle, Command::EnterDelay(DelayTarget::Subtitle), 12, &state).enabled()
        );
        assert!(entry(Menu::Media, Command::OpenFiles, 11, &state).enabled());
    }
}

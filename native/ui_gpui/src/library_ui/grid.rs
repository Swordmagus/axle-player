#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::{ops::Range, sync::Arc, time::Duration};

use gpui::{
    Animation, AnimationExt, Context, Div, FontWeight, RenderImage, SharedString, Stateful, div,
    img, prelude::*, px, rgb, rgba, uniform_list,
};

use super::{
    Fill, anchored_button, checkbox, command_button, empty_library, library_fill,
};
use crate::{
    Command, MediaApp, Menu, Page,
    appearance::Palette,
    browser::LibraryCard,
    controls::{button, glyph, menu_control, menu_toggle, system_glyph, track_menu_anchor, ui_button},
};

const CARD_HOVER: &str = "library-card-hover";

// Child controls handle the click before their wrapper stops it reaching the
// media button underneath. Normal hit-testing keeps the entire card hovered.
fn gallery_overlay(button: Stateful<Div>, diameter: f32) -> Div {
    div()
        .absolute()
        .size(px(diameter))
        .on_mouse_down(gpui::MouseButton::Left, |_, _, cx| cx.stop_propagation())
        .on_mouse_up(gpui::MouseButton::Left, |_, _, cx| cx.stop_propagation())
        .child(button)
}

pub(super) fn duration_caption(milliseconds: u64) -> String {
    let seconds = milliseconds / 1000;
    match (seconds / 3600, (seconds / 60) % 60, seconds % 60) {
        (0, 0, secs) => format!("{secs} {}", if secs == 1 { "sec" } else { "secs" }),
        (0, mins, 0) => format!("{mins} {}", if mins == 1 { "min" } else { "mins" }),
        (0, mins, secs) => format!(
            "{mins} {} {secs} {}",
            if mins == 1 { "min" } else { "mins" },
            if secs == 1 { "sec" } else { "secs" }
        ),
        (hours, 0, _) => format!("{hours} {}", if hours == 1 { "hour" } else { "hours" }),
        (hours, mins, _) => format!(
            "{hours} {} {mins} {}",
            if hours == 1 { "hour" } else { "hours" },
            if mins == 1 { "min" } else { "mins" }
        ),
    }
}

// The reference presenter gives its image four DIPs on each side. On the
// recorded 96-DPI desktop, adjacent 224 x 126 pictures start 234 pixels
// apart horizontally and 194 vertically. Music uses the square cover.
#[derive(Clone, Copy)]
pub(super) struct CardLayout {
    pub image_width: f32,
    pub image_height: f32,
    pub columns: usize,
    pub song: bool,
}

impl CardLayout {
    pub(super) fn new(page: Page, available: f32) -> Self {
        if page == Page::Music {
            return Self {
                image_width: 40.0,
                image_height: 40.0,
                columns: 1,
                song: true,
            };
        }
        let video = page == Page::Videos;
        let image_width = available.max(1.0).min(if video { 224.0 } else { 160.0 });
        let columns = ((available + 10.0) / (image_width + 10.0)).floor().max(1.0) as usize;
        Self {
            image_width,
            image_height: if video {
                image_width * 9.0 / 16.0
            } else {
                image_width
            },
            columns,
            song: false,
        }
    }

    pub(super) fn row_height(self) -> f32 {
        if self.song {
            52.0
        } else {
            self.image_height + 68.0
        }
    }
}

// The same commands, accessible targets and selection rules apply to both
// layouts. Only the placement of the artwork and controls differs.
struct CardInteraction {
    card: LibraryCard,
    title: SharedString,
    selected: bool,
    selection_mode: bool,
    playable: bool,
    menu_open: bool,
}

impl CardInteraction {
    fn activation(card: LibraryCard, selection_mode: bool) -> Command {
        if selection_mode {
            Command::ToggleSelected(card)
        } else {
            match card {
                LibraryCard::Media(_) => Command::PlayLibraryCard(card),
                LibraryCard::Folder(_) => Command::BrowseVideoFolder(card),
            }
        }
    }

    fn container(&self, palette: Palette, cx: &Context<MediaApp>) -> Stateful<Div> {
        let menu = Menu::LibraryCard(self.card);
        div()
            .id(("library-card", self.card.element_id()))
            .group(CARD_HOVER)
            .relative()
            .hover(move |style| {
                style.bg(if palette.light || palette.high_contrast {
                    rgba(palette.hover)
                } else {
                    library_fill(palette, Fill::Header)
                })
            })
            .when(self.selected, |row| row.bg(library_fill(palette, Fill::Header)))
            .when(!self.selection_mode, |row| {
                row.on_mouse_down(
                    gpui::MouseButton::Right,
                    cx.listener(move |view, _, window, cx| {
                        cx.stop_propagation();
                        view.command(Command::ToggleMenu(menu), window, cx);
                    }),
                )
            })
    }

    fn checkbox(&self, over_art: bool, palette: Palette, cx: &Context<MediaApp>) -> Stateful<Div> {
        checkbox(
            "select-library-item",
            format!("Select {}", self.title),
            self.selected,
            over_art,
            Command::ToggleSelected(self.card),
            palette,
            cx,
        )
        .when(!self.selection_mode && !self.menu_open, |button| {
            button.opacity(0.0).group_hover(CARD_HOVER, |style| style.opacity(1.0))
        })
    }

    fn primary(&self, palette: Palette, cx: &Context<MediaApp>) -> Stateful<Div> {
        button(
            "library-primary",
            self.title.clone(),
            Self::activation(self.card, self.selection_mode),
            true,
            cx,
        )
        .h_full()
        .justify_start()
        .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
    }

    fn play(&self, size: f32, cx: &Context<MediaApp>) -> Stateful<Div> {
        ui_button(
            "play-card",
            format!("Play {}", self.title),
            Command::PlayLibraryCard(self.card),
            self.playable,
            cx,
        )
        .size(px(32.0))
        .child(glyph("\u{e768}", size))
    }

    fn more(&self, view: &MediaApp, cx: &Context<MediaApp>) -> Stateful<Div> {
        let menu = Menu::LibraryCard(self.card);
        let more = menu_control(
            "card-options",
            format!("More options for {}", self.title),
            Command::ToggleMenu(menu),
            view,
            cx,
        )
        .size(px(32.0))
        .child(glyph("\u{e712}", 14.0));
        track_menu_anchor(menu_toggle(more, view, menu, cx), view, menu)
    }
}

struct Artwork {
    icon: &'static str,
    thumbnail: Option<Arc<RenderImage>>,
    detail: Option<String>,
}

impl Artwork {
    fn image(&self, palette: Palette, size: f32) -> Div {
        div()
            .flex_none()
            .rounded(px(4.0))
            .overflow_hidden()
            .bg(library_fill(palette, Fill::Card))
            .flex()
            .items_center()
            .justify_center()
            .when(self.thumbnail.is_none(), |art| {
                art.child(glyph(self.icon, size).text_color(rgb(palette.muted)))
            })
            .when_some(self.thumbnail.clone(), |art, image| {
                art.child(img(image).size_full().object_fit(gpui::ObjectFit::Cover))
            })
    }
}

fn gallery_tile(
    view: &MediaApp,
    card: LibraryCard,
    layout: CardLayout,
    selection_mode: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let (title, art) = match card {
        LibraryCard::Folder(row) => {
            let folder = &view.browser.data.video_folders[row.index];
            (
                folder.title.clone(),
                Artwork {
                    icon: "\u{e8b7}",
                    thumbnail: None,
                    detail: Some(format!(
                        "{} {}",
                        folder.count,
                        if folder.count == 1 { "item" } else { "items" }
                    )),
                },
            )
        }
        LibraryCard::Media(row) => {
            let item = &view.browser.items(view.page)[row.index];
            (
                item.name.clone(),
                Artwork {
                    icon: if layout.song { "\u{e940}" } else { "\u{e8b2}" },
                    thumbnail: view.thumbnails.get(&item.path).and_then(Clone::clone),
                    detail: view.browser.duration(&item.path).map(duration_caption),
                },
            )
        }
    };
    let interaction = CardInteraction {
        card,
        title: title.into(),
        selected: view
            .browser
            .card_path(view.page, card)
            .is_some_and(|path| view.browser.selected.contains(path)),
        selection_mode,
        playable: view.browser.card_has_media(view.page, card),
        menu_open: view.menu_anchor() == Some(Menu::LibraryCard(card)),
    };
    if layout.song {
        song_row(view, interaction, art, layout, cx)
    } else {
        video_tile(view, interaction, art, layout, cx)
    }
}

fn song_row(
    view: &MediaApp,
    item: CardInteraction,
    art: Artwork,
    layout: CardLayout,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let palette = view.palette();
    item.container(palette, cx)
        .w_full()
        .h(px(layout.row_height()))
        .flex()
        .items_center()
        .px(px(6.0))
        .gap(px(6.0))
        .rounded(px(4.0))
        .child(item.checkbox(false, palette, cx))
        .child(
            item.primary(palette, cx)
                .min_w_0()
                .flex_1()
                .gap(px(12.0))
                .child(art.image(palette, 20.0).size(px(layout.image_width)))
                .child(div().min_w_0().flex_1().truncate().child(item.title.clone()))
                .when_some(art.detail, |row, caption| {
                    row.child(
                        div()
                            .flex_none()
                            .text_size(px(12.0))
                            .text_color(rgb(palette.muted))
                            .child(caption),
                    )
                }),
        )
        .when(!item.selection_mode, |row| {
            row.child(
                item.play(14.0, cx)
                    .opacity(0.0)
                    .group_hover(CARD_HOVER, |style| style.opacity(1.0))
                    .focus_visible(move |style| style.opacity(1.0).border_color(rgb(palette.text))),
            )
            .child(item.more(view, cx))
        })
}

fn video_tile(
    view: &MediaApp,
    item: CardInteraction,
    art: Artwork,
    layout: CardLayout,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let palette = view.palette();
    let picture_height = layout.image_height;
    let menu_open = item.menu_open;
    let floating = |button: Stateful<Div>| {
        let (surface, ink, outline) = if palette.high_contrast {
            (rgb(palette.popup), rgb(palette.text), rgb(palette.text))
        } else {
            (rgba(0x171717da), rgb(0xffffff), rgba(0xffffff6b))
        };
        let button = button
            .size(px(32.0))
            .rounded_full()
            .border_1()
            .border_color(outline)
            .text_color(ink)
            .bg(surface)
            .hover(move |style| {
                if palette.high_contrast {
                    style.bg(ink).text_color(surface)
                } else {
                    style.bg(rgb(0x333333))
                }
            })
            .active(move |style| {
                if palette.high_contrast {
                    style.bg(ink).text_color(surface)
                } else {
                    style.bg(rgb(0x282828))
                }
            })
            .when(!menu_open, |button| {
                button
                    // Hidden elements publish accessibility nodes but GPUI
                    // skips registering their action listeners during paint.
                    .opacity(0.0)
                    .group_hover(CARD_HOVER, |style| style.opacity(1.0))
            })
            .focus_visible(move |style| style.opacity(1.0).border_1().border_color(ink));
        gallery_overlay(button, 32.0).top(px(picture_height - 35.0))
    };
    item.container(palette, cx)
        .w(px(layout.image_width + 8.0))
        .h(px(layout.row_height() - 4.0))
        .flex_none()
        .rounded(px(5.0))
        .child(
            item.primary(palette, cx)
                .w_full()
                .pt(px(4.0))
                .px(px(4.0))
                .items_start()
                .flex_col()
                .child(art.image(palette, 42.0).h(px(picture_height)).w_full())
                .child(
                    div()
                        .mt(px(4.0))
                        .px(px(4.0))
                        .w_full()
                        .line_height(px(19.0))
                        .line_clamp(2)
                        .overflow_hidden()
                        .font_weight(FontWeight::SEMIBOLD)
                        .child(item.title.clone()),
                )
                .when_some(art.detail, |tile, detail| {
                    tile.child(
                        div()
                            .px(px(4.0))
                            .text_size(px(12.0))
                            .line_height(px(16.0))
                            .text_color(rgb(palette.muted))
                            .child(detail),
                    )
                }),
        )
        .child(
            gallery_overlay(item.checkbox(true, palette, cx), 26.0)
                .top(px(12.0))
                .left(px(12.0)),
        )
        .when(!item.selection_mode, |tile| {
            tile.child(floating(item.play(13.0, cx)).left(px(12.0)))
                .child(floating(item.more(view, cx)).right(px(12.0)))
        })
}

pub(crate) fn show_properties(
    view: &mut MediaApp,
    window: &mut gpui::Window,
    cx: &mut Context<MediaApp>,
) {
    let cards = view.browser.visible_cards(view.page, &view.library_query);
    let mut selection = cards.iter().filter(|&card| {
        view.browser
            .card_path(view.page, card)
            .is_some_and(|path| view.browser.selected.contains(path))
    });
    let Some(card) = selection.next() else {
        return;
    };
    if selection.next().is_some() {
        return;
    }
    let Some(path) = view.browser.card_path(view.page, card) else {
        return;
    };
    let mut fields = vec![("Location", path.display().to_string())];
    match card {
        LibraryCard::Folder(row) => {
            let count = view.browser.data.video_folders[row.index].count;
            fields.push(("Items", count.to_string()));
        }
        LibraryCard::Media(_) => {
            if let Some(ms) = view.browser.duration(path) {
                fields.push(("Duration", duration_caption(ms)));
            }
        }
    }
    view.show_properties("Properties", fields, window, cx);
}

fn selection_toolbar(
    view: &MediaApp,
    folder_view: bool,
    selected: usize,
    card_count: usize,
    palette: Palette,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let btn = |id, name, icon, command, accent| {
        command_button(id, name, icon, command, accent, palette, cx)
    };
    let noun = if folder_view {
        "item"
    } else if view.page == Page::Music {
        "song"
    } else {
        "video"
    };
    div()
        .id("library-selection")
        .flex()
        .flex_wrap()
        .items_center()
        .gap(px(8.0))
        .min_h(px(48.0))
        .px(px(12.0))
        .rounded(px(6.0))
        .bg(library_fill(palette, Fill::Card))
        .border_1()
        .border_color(rgba(palette.border))
        .shadow_sm()
        .child(checkbox(
            "select-all",
            "Select all",
            selected == card_count,
            false,
            Command::SelectAllVisible,
            palette,
            cx,
        ))
        .child(format!(
            "{selected} {noun}{} selected",
            if selected == 1 { "" } else { "s" }
        ))
        .child(
            ui_button(
                "clear-selection",
                "Clear selection",
                Command::ClearSelection,
                true,
                cx,
            )
            .px(px(7.0))
            .text_color(rgb(palette.accent))
            .child("Clear"),
        )
        .child(div().flex_1())
        .child(btn(
            "play-selected",
            "Play",
            "\u{e768}",
            Command::PlayLibrary(true),
            true,
        ))
        .child(btn(
            "queue-next",
            "Play next",
            "\u{e93f}",
            Command::QueueSelection(true),
            false,
        ))
        .child(anchored_button(
            "library-add-to",
            "Add to",
            Menu::LibraryAddTo,
            view,
            cx,
        ))
        .when(selected == 1, |bar| {
            bar.child(btn(
                "library-properties",
                "Properties",
                "\u{e946}",
                Command::LibraryProperties,
                false,
            ))
        })
}

fn default_actions_toolbar(
    view: &MediaApp,
    has_media: bool,
    palette: Palette,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let sort_menu = Menu::LibrarySort;
    let sort_label = view.browser.sort.label();
    let sort_trigger = menu_control(
        "library-sort",
        format!("Sort by {sort_label}"),
        Command::ToggleMenu(sort_menu),
        view,
        cx,
    )
    .px(px(10.0))
    .gap(px(8.0))
    .child("Sort by:")
    .child(div().text_color(rgb(palette.accent)).child(sort_label))
    .child(system_glyph("\u{e70d}", 11.0));
    div()
        .id("library-actions")
        .min_h(px(48.0))
        .flex()
        .flex_wrap()
        .items_center()
        .gap(px(8.0))
        .when(has_media, |row| {
            row.child(command_button(
                "play-all",
                "Play all",
                "\u{e768}",
                Command::PlayLibrary(false),
                true,
                palette,
                cx,
            ))
        })
        .child(div().flex_1())
        .when(view.page == Page::Videos && view.browser.folders, |row| {
            let folder = if let Some(path) = &view.browser.folder {
                path.file_name()
                    .unwrap_or(path.as_os_str())
                    .to_string_lossy()
                    .into_owned()
            } else {
                "All folders".to_owned()
            };
            row.child(anchored_button(
                "choose-video-folder",
                folder,
                Menu::LibraryFolders,
                view,
                cx,
            ))
        })
        .child(track_menu_anchor(
            menu_toggle(sort_trigger, view, sort_menu, cx),
            view,
            sort_menu,
        ))
}

fn folder_breadcrumb(path: &std::path::Path, palette: Palette, cx: &Context<MediaApp>) -> Div {
    div()
        .flex()
        .items_center()
        .min_w(px(0.0))
        .gap(px(6.0))
        .pb(px(8.0))
        .border_b_1()
        .border_color(rgba(palette.border))
        .child(
            ui_button("folder-up", "Up one folder", Command::UpVideoFolder, true, cx)
                .w(px(30.0))
                .child(system_glyph("\u{e74a}", 14.0)),
        )
        .child(glyph("\u{e8b7}", 18.0))
        .child(div().truncate().child(path.to_string_lossy().into_owned()))
}

pub(super) fn gallery(view: &MediaApp, available: f32, cx: &Context<MediaApp>) -> Div {
    let folder_view = view.page == Page::Videos && view.browser.folders;
    if view.browser.items(view.page).is_empty() && view.browser.ready && !folder_view {
        return empty_library(view, available, cx);
    }
    let cards = view.browser.visible_cards(view.page, &view.library_query);
    // Page, folder and search changes discard hidden selections. Refresh
    // reconciles the selected paths before publishing a replacement snapshot.
    let selected = view.browser.selected.len();
    let card_count = cards.len();
    let palette = view.palette();
    let has_media = cards
        .iter()
        .any(|card| view.browser.card_has_media(view.page, card));
    let toolbar = if selected > 0 {
        selection_toolbar(view, folder_view, selected, card_count, palette, cx)
            .flex_none()
            .with_animation(
                ("selected-toolbar", view.page_animation),
                Animation::new(Duration::from_millis(167)),
                |bar, t| bar.opacity(t),
            )
            .into_any_element()
    } else {
        default_actions_toolbar(view, has_media, palette, cx)
            .flex_none()
            .into_any_element()
    };
    let layout = CardLayout::new(view.page, available);
    let columns = layout.columns;
    let folder = view.browser.folder.as_ref();
    div()
        .flex()
        .flex_col()
        .flex_1()
        .min_h(px(0.0))
        .gap(px(18.0))
        .pt(px(8.0))
        // Keep the animation ID in the focus path. GPUI settles one-shot
        // animations without requesting frames when motion is reduced.
        .child(toolbar)
        .when(folder_view, |body| {
            body.when_some(folder, |body, path| body.child(folder_breadcrumb(path, palette, cx)))
        })
        .when(card_count > 0, |body| {
            body.child(
                uniform_list(
                    if view.page == Page::Music {
                        "music-gallery"
                    } else {
                        "video-gallery"
                    },
                    card_count.div_ceil(columns),
                    cx.processor(move |view, range: Range<usize>, _, cx| {
                        let start = (range.start * columns).min(card_count);
                        let end = (range.end * columns).min(card_count);
                        let request = cards
                            .range(start..end)
                            .filter_map(|card| match card {
                                LibraryCard::Media(row) => view
                                    .browser
                                    .items(view.page)
                                    .get(row.index)
                                    .map(|item| item.path.clone()),
                                LibraryCard::Folder(_) => None,
                            })
                            .take(crate::ThumbnailRequests::MAX_VISIBLE)
                            .collect::<Vec<_>>();
                        view.request_thumbnails(request, cx);
                        view.queue_durations(cards.revision, start..end, cx);
                        range
                            .map(|row| {
                                let first = row * columns;
                                div()
                                    .flex()
                                    .gap(px(2.0))
                                    .h(px(layout.row_height()))
                                    .children(
                                        cards
                                            .range(first..(first + columns).min(card_count))
                                            .map(|card| {
                                                gallery_tile(view, card, layout, selected != 0, cx)
                                            }),
                                    )
                            })
                            .collect::<Vec<_>>()
                    }),
                )
                .when(!layout.song, |list| list.mx(px(-4.0)))
                .flex_1()
                .min_h(px(0.0)),
            )
        })
        .when(card_count == 0, |body| {
            body.child(div().flex_1().text_color(rgb(palette.muted)).child(
                if view.browser.scanning {
                    "Refreshing library…"
                } else if view.library_query.is_empty() {
                    "No media in this folder"
                } else {
                    "No matching media"
                },
            ))
        })
}

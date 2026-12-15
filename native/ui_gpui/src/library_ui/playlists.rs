#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::ops::Range;

use gpui::{
    Context, Div, FontWeight, Role, Stateful, div, img, prelude::*, px, rgb, uniform_list,
};

use super::{
    Fill, command_button, empty_library, gradient_art, grid::CardLayout, library_fill,
};
use crate::{
    Command, MediaApp, Menu, Page,
    appearance::Palette,
    browser::PlaylistAction,
    controls::{button, glyph, menu_control, menu_toggle, track_menu_anchor},
    media_title,
};

fn playlist_tile(
    view: &MediaApp,
    index: usize,
    layout: CardLayout,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let row = view.browser.playlist_row(index);
    let path = &view.browser.data.playlists[index];
    let selected = view.browser.playlist_selection(row);
    let title = media_title(path);
    let status = selected.map(|s| s.status());
    let menu = Menu::Playlist(row);
    let palette = view.palette();
    let more = menu_control(
        "playlist-options",
        format!("More options for {title}"),
        Command::ToggleMenu(menu),
        view,
        cx,
    )
    .flex_none()
    .size(px(32.0))
    .child(glyph("\u{e712}", 14.0));
    let art_child = if let Some(image) = gradient_art(Page::Playlists) {
        img(image)
            .size(px(layout.image_width * 0.54))
            .into_any_element()
    } else {
        glyph("\u{ed3b}", layout.image_width * 0.28)
            .text_color(rgb(palette.accent))
            .into_any_element()
    };
    div()
        .id(("playlist", index))
        .w(px(layout.image_width + 8.0))
        .h(px(layout.row_height() - 4.0))
        .flex_none()
        .flex()
        .flex_col()
        .rounded(px(4.0))
        .relative()
        .hover(move |style| style.bg(library_fill(palette, Fill::Hover)))
        .when(selected.is_some(), |row| {
            row.bg(library_fill(palette, Fill::Header))
        })
        .on_mouse_down(
            gpui::MouseButton::Right,
            cx.listener(move |view, _, window, cx| {
                cx.stop_propagation();
                view.command(Command::ToggleMenu(menu), window, cx);
            }),
        )
        .on_key_down(
            cx.listener(move |view, event: &gpui::KeyDownEvent, window, cx| {
                if event.keystroke.key == "f10" && event.keystroke.modifiers.shift && !event.is_held
                {
                    cx.stop_propagation();
                    view.command(Command::ToggleMenu(menu), window, cx);
                }
            }),
        )
        .child(
            button(
                "select-playlist",
                title.clone(),
                Command::Playlist(row, PlaylistAction::Select),
                true,
                cx,
            )
            .role(Role::ListBoxOption)
            .aria_selected(selected.is_some())
            .aria_description(status.clone().unwrap_or_else(|| "Select playlist".into()))
            .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
            .w_full()
            .h_full()
            .min_w_0()
            .p(px(4.0))
            .flex_col()
            .justify_start()
            .items_start()
            .child(
                div()
                    .w_full()
                    .h(px(layout.image_height))
                    .flex_none()
                    .rounded(px(4.0))
                    .relative()
                    .overflow_hidden()
                    .bg(library_fill(palette, Fill::Card))
                    .flex()
                    .items_center()
                    .justify_center()
                    .child(art_child)
                    .when(selected.is_some(), |art| {
                        art.child(
                            div()
                                .absolute()
                                .top(px(8.0))
                                .left(px(8.0))
                                .size(px(20.0))
                                .rounded(px(4.0))
                                .bg(rgb(palette.accent))
                                .flex()
                                .items_center()
                                .justify_center()
                                .text_color(rgb(palette.accent_ink))
                                .child(glyph("\u{e73e}", 12.0)),
                        )
                    }),
            )
            .child(
                div()
                    .w_full()
                    .min_w_0()
                    .mt(px(4.0))
                    .px(px(4.0))
                    .flex()
                    .flex_col()
                    .child(
                        div()
                            .truncate()
                            .font_weight(FontWeight::SEMIBOLD)
                            .child(title),
                    )
                    .when_some(status, |content, text| {
                        content.child(
                            div()
                                .id("playlist-status")
                                .role(Role::Status)
                                .aria_label(text.clone())
                                .truncate()
                                .text_size(px(12.0))
                                .text_color(rgb(palette.muted))
                                .child(text),
                        )
                    }),
            ),
        )
        .child(
            div()
                .absolute()
                .right(px(10.0))
                .top(px(layout.image_height - 34.0))
                .rounded(px(4.0))
                .bg(rgb(palette.popup))
                .child(
                    track_menu_anchor(menu_toggle(more, view, menu, cx), view, menu)
                        .block_mouse_except_scroll(),
                ),
        )
}

fn selection_mark(palette: Palette) -> Div {
    div()
        .absolute()
        .left_0()
        .top(px(16.0))
        .w(px(3.0))
        .h(px(16.0))
        .rounded_full()
        .bg(rgb(palette.accent))
}

fn queue_item_row(
    view: &MediaApp,
    target: crate::browser::QueueRow,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let index = target.slot;
    let path = view.queue[index].as_path();
    let title = media_title(path);
    let selected = view.queue.selected() == Some(index);
    let image = view.thumbnails.get(path).and_then(Clone::clone);
    let palette = view.palette();
    button(
        ("queue-item", target.element_id()),
        title.clone(),
        Command::PlayQueueItem(target),
        true,
        cx,
    )
    .relative()
    .w_full()
    .h(px(48.0))
    .justify_start()
    .px(px(12.0))
    .gap(px(12.0))
    .aria_description(format!("Item {} of {}", index + 1, view.queue.len()))
    .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
    .hover(move |style| style.bg(library_fill(palette, Fill::Hover)))
    .when(selected, |row| {
        row.bg(library_fill(palette, Fill::Header))
            .child(selection_mark(palette))
    })
    .child(
        div()
            .size(px(36.0))
            .flex_none()
            .rounded(px(4.0))
            .overflow_hidden()
            .bg(library_fill(palette, Fill::Card))
            .flex()
            .justify_center()
            .items_center()
            .when(image.is_none(), |art| {
                art.child(
                    glyph(
                        if crate::media_extension(path) == Some(false) {
                            "\u{e940}"
                        } else {
                            "\u{e8b2}"
                        },
                        16.0,
                    )
                    .text_color(rgb(palette.muted)),
                )
            })
            .when_some(image, |art, data| {
                art.child(img(data).size_full().object_fit(gpui::ObjectFit::Cover))
            }),
    )
    .child(div().flex_1().min_w_0().truncate().child(title))
}

pub(super) fn queue(view: &MediaApp, cx: &Context<MediaApp>) -> Div {
    let palette = view.palette();
    let has_entries = !view.queue.is_empty();
    let indices = view.browser.queue_projection(&view.queue, &view.library_query);
    let command = |id, label: &'static str, icon, action| {
        if has_entries {
            command_button(id, label, icon, action, false, palette, cx)
        } else {
            // No tab stop or Invoke action for an empty queue.
            button(id, label, action, false, cx)
                .role(Role::Label)
                .aria_description("Unavailable while the play queue is empty")
                .px(px(12.0))
                .gap(px(8.0))
                .bg(library_fill(palette, Fill::Card))
                .child(glyph(icon, 14.0))
                .child(label)
        }
    };
    div()
        .pt(px(16.0))
        .flex()
        .flex_col()
        .flex_1()
        .min_h_0()
        .gap(px(12.0))
        .child(
            div()
                .flex()
                .flex_none()
                .flex_wrap()
                .gap(px(8.0))
                .child(command(
                    "clear-queue",
                    "Clear queue",
                    "\u{e74d}",
                    Command::ClearQueue,
                ))
                .child(command(
                    "save-queue",
                    "Save as playlist",
                    "\u{ed3b}",
                    Command::CreatePlaylist(true),
                )),
        )
        .when(!indices.is_empty(), |body| {
            body.child(div().font_weight(FontWeight::SEMIBOLD).child("Up next"))
        })
        .when(has_entries && indices.is_empty(), |body| {
            body.child(div().text_color(rgb(palette.muted)).child("No matching media"))
        })
        .child(
            uniform_list(
                "play-queue-list",
                indices.len(),
                cx.processor(move |view, range: Range<usize>, _, cx| {
                    let paths = range
                        .clone()
                        .take(crate::ThumbnailRequests::MAX_VISIBLE)
                        .map(|row| view.queue[indices.row(row).slot].clone())
                        .collect();
                    view.request_thumbnails(paths, cx);
                    range
                        .map(|row| queue_item_row(view, indices.row(row), cx))
                        .collect::<Vec<_>>()
                }),
            )
            .flex_1()
            .min_h_0(),
        )
}

pub(super) fn playlists(view: &MediaApp, available: f32, cx: &Context<MediaApp>) -> Div {
    if view.browser.data.playlists.is_empty() {
        return empty_library(view, available, cx);
    }
    let palette = view.palette();
    let layout = CardLayout::new(Page::Playlists, available);
    let indices: Vec<usize> = view
        .browser
        .data
        .playlists
        .iter()
        .enumerate()
        .filter(|(_, item)| crate::library::playlist_matches(item, &view.library_query))
        .map(|(index, _)| index)
        .collect();
    let selected = indices.iter().find_map(|&index| {
        let row = view.browser.playlist_row(index);
        view.browser
            .playlist_selection(row)
            .map(|s| (row, s.playable()))
    });
    div()
        .pt(px(20.0))
        .flex()
        .flex_col()
        .flex_1()
        .min_h(px(0.0))
        .gap(px(12.0))
        .child(
            div()
                .flex()
                .flex_wrap()
                .gap(px(8.0))
                .child(command_button(
                    "new-playlist",
                    "New playlist",
                    "\u{e710}",
                    Command::CreatePlaylist(false),
                    true,
                    palette,
                    cx,
                ))
                .when_some(selected, |bar, (row, playable)| {
                    bar.when(playable, |bar| {
                        bar.child(command_button(
                            "play-playlist",
                            "Play playlist",
                            "\u{e768}",
                            Command::Playlist(row, PlaylistAction::Play),
                            false,
                            palette,
                            cx,
                        ))
                        .child(command_button(
                            "queue-playlist",
                            "Add to play queue",
                            "\u{e90b}",
                            Command::Playlist(row, PlaylistAction::Enqueue),
                            false,
                            palette,
                            cx,
                        ))
                    })
                    .child(
                        command_button(
                            "add-playlist-files",
                            "Add files",
                            "\u{e710}",
                            Command::Playlist(row, PlaylistAction::AddFiles),
                            false,
                            palette,
                            cx,
                        )
                        .track_focus(&view.playlist_add_focus),
                    )
                }),
        )
        .when(indices.is_empty(), |column| {
            column.child(
                div()
                    .id("playlist-no-matches")
                    .role(Role::Status)
                    .aria_label("No matching playlists")
                    .child("No matching playlists"),
            )
        })
        .child(
            div()
                .id("saved-playlists")
                .role(Role::ListBox)
                .aria_label("Saved playlists")
                .flex()
                .flex_col()
                .flex_1()
                .min_h_0()
                .child(
                    uniform_list(
                        "playlist-list",
                        indices.len().div_ceil(layout.columns),
                        cx.processor(move |view, range: Range<usize>, _, cx| {
                            range
                                .map(|row| {
                                    let start = row * layout.columns;
                                    div()
                                        .flex()
                                        .gap(px(2.0))
                                        .h(px(layout.row_height()))
                                        .children(
                                            indices[start..(start + layout.columns).min(indices.len())]
                                                .iter()
                                                .map(|&index| {
                                                    playlist_tile(view, index, layout, cx)
                                                }),
                                        )
                                })
                                .collect::<Vec<_>>()
                        }),
                    )
                    .flex_1()
                    .min_h(px(0.0)),
                ),
        )
}

use std::{
    ops::Range,
    sync::{Arc, OnceLock},
    time::Duration,
};

use gpui::{
    AccessibleAction, Animation, AnimationExt, Context, Div, ElementId, FontWeight, RenderImage,
    Role, SharedString, Stateful, Toggled, div, img, prelude::*, px, rgb, rgba, uniform_list,
};

use crate::{
    Command, MediaApp, Menu, Page,
    appearance::{Palette, Theme},
    browser::{LibraryCard, PlaylistAction, SettingsSection},
    controls::{button, glyph, menu_control, menu_toggle, system_glyph, track_menu_anchor, ui_button},
    media_title,
};

#[derive(Clone, Copy)]
enum Fill {
    Card,
    Header,
    Hover,
}

fn library_fill(palette: Palette, level: Fill) -> gpui::Rgba {
    if palette.light || palette.high_contrast {
        return rgba(match level {
            Fill::Card | Fill::Header => palette.surface,
            Fill::Hover => palette.hover,
        });
    }
    // The original dark Settings details and headers have PQ Y codes 319
    // and 322 on a page near 298. This translucent tint retains the page's
    // horizontal gradient without blending a white brush into linear scRGB.
    let (r, g, b, a) = match level {
        Fill::Card => (0.2527, 0.2523, 0.2742, 0.4),
        Fill::Header => (0.2626, 0.2624, 0.2854, 0.4),
        Fill::Hover => (0.2626, 0.2624, 0.2854, 0.6),
    };
    gpui::Rgba { r, g, b, a }
}

fn settings_divider(palette: Palette) -> gpui::Rgba {
    if palette.light || palette.high_contrast {
        rgba(palette.border)
    } else {
        // Y 284 in the one-pixel divider below the recorded App theme header.
        gpui::Rgba {
            r: 0.1549,
            g: 0.1585,
            b: 0.1805,
            a: 1.0,
        }
    }
}

pub fn command_button(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    icon: &'static str,
    command: Command,
    accent: bool,
    palette: Palette,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let label = label.into();
    let fill = if accent {
        rgb(palette.accent)
    } else {
        library_fill(palette, Fill::Card)
    };
    let hover = if accent {
        rgb(palette.accent).opacity(0.9)
    } else {
        library_fill(palette, Fill::Hover)
    };
    button(id, label.clone(), command, true, cx)
        .px(px(12.0))
        .flex_none()
        .gap(px(8.0))
        .bg(fill)
        .hover(move |style| style.bg(hover))
        .active(move |style| {
            style.bg(if accent {
                rgb(palette.accent).opacity(0.8)
            } else {
                library_fill(palette, Fill::Hover)
            })
        })
        .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
        .when(accent, |button| button.text_color(rgb(palette.accent_ink)))
        .when(!icon.is_empty(), |button| button.child(glyph(icon, 14.0)))
        .child(label)
}

fn anchored_button(
    id: &'static str,
    label: impl Into<SharedString>,
    menu: Menu,
    view: &MediaApp,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let label = label.into();
    let button = menu_control(id, label.clone(), Command::ToggleMenu(menu), view, cx)
        .px(px(10.0))
        .gap(px(8.0))
        .child(label)
        .child(glyph("\u{e70d}", 11.0));
    track_menu_anchor(menu_toggle(button, view, menu, cx), view, menu)
}

pub fn video_tabs(view: &MediaApp, cx: &Context<MediaApp>) -> Stateful<Div> {
    let palette = view.palette();
    div()
        .id("video-tabs")
        .role(Role::TabList)
        .flex()
        .items_center()
        .gap(px(4.0))
        .children(
            [(false, "All videos"), (true, "Video folders")]
                .into_iter()
                .map(|(folders, name)| {
                    ui_button(name, name, Command::VideoFolders(folders), true, cx)
                        .role(Role::Tab)
                        .relative()
                        .aria_selected(folders == view.browser.folders)
                        .h(px(42.0))
                        .px(px(10.0))
                        .text_size(px(16.0))
                        .child(name)
                        .when(folders == view.browser.folders, |tab| {
                            tab.child(
                                div()
                                    .absolute()
                                    .bottom_0()
                                    .w(px(16.0))
                                    .h(px(3.0))
                                    .rounded_full()
                                    .bg(rgb(palette.accent)),
                            )
                        })
                }),
        )
}

fn gradient_art(page: Page) -> Arc<RenderImage> {
    static IMAGES: OnceLock<[Arc<RenderImage>; 3]> = OnceLock::new();
    let images = IMAGES.get_or_init(|| {
        let shapes = [
            r#"<path d="M67 116V41l55-18v75M67 63l55-18"/><ellipse cx="50" cy="118" rx="17" ry="14"/><ellipse cx="105" cy="100" rx="17" ry="14"/>"#,
            r#"<rect x="23" y="31" width="114" height="96" rx="12"/><path d="M23 54h114m-86-23v23m30-23v23m30-23v23M71 73l25 15-25 15Z"/>"#,
            r#"<path d="M35 7h90"/><rect x="14" y="27" width="132" height="126" rx="14"/><circle cx="80" cy="90" r="45"/><circle cx="80" cy="90" r="8"/>"#,
        ];
        shapes.map(|shape| {
            let svg = format!(
                r##"<svg xmlns="http://www.w3.org/2000/svg" width="320" height="320" viewBox="0 0 160 160"><defs><linearGradient id="accent" x1="0" y1="0" x2="1" y2="1"><stop stop-color="#ff892d"/><stop offset=".54" stop-color="#cf476f"/><stop offset="1" stop-color="#6b378c"/></linearGradient></defs><g fill="none" stroke="url(#accent)" stroke-width="8" stroke-linecap="round" stroke-linejoin="round">{shape}</g></svg>"##
            );
            let tree = resvg::usvg::Tree::from_str(&svg, &resvg::usvg::Options::default())
                .expect("built-in library illustration");
            let mut pixels = resvg::tiny_skia::Pixmap::new(320, 320).expect("library illustration");
            resvg::render(&tree, resvg::tiny_skia::Transform::identity(), &mut pixels.as_mut());
            let mut bytes = pixels.take();
            for pixel in bytes.chunks_exact_mut(4) {
                let alpha = u16::from(pixel[3]);
                if alpha > 0 {
                    for channel in &mut pixel[..3] {
                        *channel = (u16::from(*channel) * 255 / alpha).min(255) as u8;
                    }
                }
                pixel.swap(0, 2);
            }
            let image = image::RgbaImage::from_raw(320, 320, bytes).expect("320 pixel illustration");
            Arc::new(RenderImage::new(vec![image::Frame::new(image)]))
        })
    });
    images[match page {
        Page::Music => 0,
        Page::Videos => 1,
        _ => 2,
    }]
    .clone()
}

fn empty_library(view: &MediaApp, width: f32, cx: &Context<MediaApp>) -> Div {
    let (title, detail, label, icon, command) = match view.page {
        Page::Music => (
            "We couldn't find any music",
            "Your music library doesn't contain any music content.",
            "Add folder",
            "\u{e8f4}",
            Command::LibraryFolder(true),
        ),
        Page::Videos => (
            "We couldn't find any videos",
            "Your video library doesn't contain any video content.",
            "Add folder",
            "\u{e8f4}",
            Command::LibraryFolder(false),
        ),
        _ => (
            "You don't have any playlists",
            "",
            "Create a new playlist",
            "\u{e710}",
            Command::CreatePlaylist(false),
        ),
    };
    let palette = view.palette();
    let compact = width < 640.0;
    div()
        .flex_1()
        .min_h(px(0.0))
        .flex()
        .items_center()
        .justify_center()
        .child(
            div()
                .max_w_full()
                .flex()
                .items_center()
                .gap(px(if compact { 16.0 } else { 32.0 }))
                .when(width < 370.0, |row| row.flex_col())
                .child(
                    img(gradient_art(view.page))
                        .size(px(if compact { 90.0 } else { 150.0 }))
                        .flex_none(),
                )
                .child(
                    div()
                        .min_w(px(0.0))
                        .max_w(px(416.0))
                        .flex()
                        .flex_col()
                        .items_start()
                        .gap(px(8.0))
                        .child(
                            div()
                                .text_size(px(if compact { 23.0 } else { 28.0 }))
                                .font_weight(FontWeight::SEMIBOLD)
                                .child(title),
                        )
                        .when(!detail.is_empty(), |column| {
                            column.child(div().text_color(rgb(palette.muted)).child(detail))
                        })
                        .child(command_button(
                            "empty-action",
                            label,
                            icon,
                            command,
                            true,
                            palette,
                            cx,
                        )),
                ),
        )
}

fn checkbox(
    id: impl Into<ElementId>,
    label: impl Into<SharedString>,
    checked: bool,
    over_art: bool,
    command: Command,
    palette: Palette,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    const CHECK: &str = "library-checkbox";
    let accent = rgb(palette.accent);
    let dark_art = over_art && !palette.light && !palette.high_contrast;
    let focus = if over_art && !palette.high_contrast { rgb(0xffffff) } else { rgb(palette.text) };
    let view = cx.weak_entity();
    div()
        .id(id)
        .group(CHECK)
        .role(Role::CheckBox)
        .aria_label(label)
        .aria_toggled(if checked {
            Toggled::True
        } else {
            Toggled::False
        })
        .focusable()
        .tab_stop(true)
        .cursor_pointer()
        .rounded(px(4.0))
        .focus_visible(move |style| style.opacity(1.0).border_1().border_color(focus))
        .size(px(26.0))
        .flex_none()
        .flex()
        .items_center()
        .justify_center()
        .on_click(cx.listener(move |view, _, window, cx| view.command(command, window, cx)))
        .on_a11y_action(AccessibleAction::Click, move |_, window, cx| {
            let _ = view.update(cx, |view, cx| view.command(command, window, cx));
        })
        .on_key_down(|event, _, cx| {
            // GPUI activates a focused checkbox on key release. Keep Space
            // from also reaching the player's play/pause shortcut.
            if matches!(event.keystroke.key.as_str(), "space" | "enter")
                && !event.keystroke.modifiers.modified()
            {
                cx.stop_propagation();
            }
        })
        .child(
            div()
                .id("checkbox-face")
                .size(px(20.0))
                .rounded(px(4.0))
                .border_1()
                .border_color(rgb(palette.muted))
                .when(over_art, |box_| box_.bg(gpui::black().opacity(0.55)))
                .flex()
                .items_center()
                .justify_center()
                .when(!checked, |face| {
                    // In the recording the unchecked face gains 1.96 nits on
                    // hover, then 0.83 nits on press at 240-nit UI white.
                    // Keep the existing transmission of the underlying art.
                    face.group_hover(CHECK, move |style| {
                        let style = style.border_color(rgb(palette.text));
                        if dark_art { style.bg(rgb(0x202020).opacity(0.55)) } else { style }
                    })
                    .group_active(CHECK, move |style| {
                        let style = style.border_color(rgb(palette.muted));
                        if dark_art { style.bg(rgb(0x282828).opacity(0.55)) } else { style }
                    })
                })
                .when(checked, |box_| {
                    box_.bg(accent)
                        .border_color(accent)
                        .when(!palette.high_contrast, |face| {
                            face.group_hover(CHECK, move |style| {
                                style.bg(accent.opacity(0.9)).border_color(accent.opacity(0.9))
                            })
                            .group_active(CHECK, move |style| {
                                style.bg(accent.opacity(0.8)).border_color(accent.opacity(0.8))
                            })
                        })
                        .text_color(rgb(palette.accent_ink))
                        .child(glyph("\u{e73e}", 11.0))
                }),
        )
}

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

fn duration_caption(milliseconds: u64) -> String {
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
struct CardLayout {
    image_width: f32,
    image_height: f32,
    columns: usize,
    song: bool,
}

impl CardLayout {
    fn new(page: Page, available: f32) -> Self {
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
    fn row_height(self) -> f32 {
        if self.song {
            52.0
        } else {
            self.image_height + 68.0
        }
    }
}

fn gallery_tile(
    view: &MediaApp,
    card: LibraryCard,
    layout: CardLayout,
    selection_mode: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let (id, title, detail, icon, thumbnail, action) = match card {
        LibraryCard::Folder(index) => {
            let folder = &view.browser.data.video_folders[index];
            (
                ("video-folder", index),
                folder.title.clone(),
                Some(format!(
                    "{} {}",
                    folder.count,
                    if folder.count == 1 { "item" } else { "items" },
                )),
                "\u{e8b7}",
                None,
                Command::BrowseVideoFolder(index),
            )
        }
        LibraryCard::Media(index) => {
            let item = &view.browser.items(view.page)[index];
            (
                ("play-library-item", index),
                item.name.clone(),
                view.browser
                    .durations
                    .get(&item.path)
                    .copied()
                    .flatten()
                    .map(duration_caption),
                if view.page == Page::Music {
                    "\u{e940}"
                } else {
                    "\u{e8b2}"
                },
                view.thumbnails.get(&item.path).and_then(Clone::clone),
                Command::PlayLibraryCard(card),
            )
        }
    };
    let title: SharedString = title.into();
    let selected = view
        .browser
        .card_path(view.page, card)
        .is_some_and(|path| view.browser.selected.contains(path));
    let palette = view.palette();
    let picture_height = layout.image_height;
    let menu = Menu::LibraryCard(card);
    let menu_open = view.menu_anchor() == Some(menu);
    if layout.song {
        let check = checkbox(
            "select-library-item",
            format!("Select {title}"),
            selected,
            false,
            Command::ToggleSelected(card),
            palette,
            cx,
        );
        let more = menu_control(
            "card-options",
            format!("More options for {title}"),
            Command::ToggleMenu(menu),
            view,
            cx,
        )
        .size(px(32.0))
        .child(glyph("\u{e712}", 14.0));
        let more = track_menu_anchor(menu_toggle(more, view, menu, cx), view, menu);
        return div()
            .id(("song", id.1))
            .group(CARD_HOVER)
            .relative()
            .w_full()
            .h(px(layout.row_height()))
            .flex()
            .items_center()
            .px(px(6.0))
            .gap(px(6.0))
            .rounded(px(4.0))
            .hover(move |style| {
                style.bg(if palette.light || palette.high_contrast {
                    rgba(palette.hover)
                } else {
                    library_fill(palette, Fill::Header)
                })
            })
            .when(selected, |row| row.bg(library_fill(palette, Fill::Header)))
            .on_mouse_down(
                gpui::MouseButton::Right,
                cx.listener(move |view, _, window, cx| {
                    cx.stop_propagation();
                    view.command(Command::ToggleMenu(menu), window, cx);
                }),
            )
            .child(check.when(!selection_mode, |check| {
                check
                    .opacity(0.0)
                    .group_hover(CARD_HOVER, |style| style.opacity(1.0))
            }))
            .child(
                button(
                    id,
                    title.clone(),
                    if selection_mode {
                        Command::ToggleSelected(card)
                    } else {
                        action
                    },
                    true,
                    cx,
                )
                .justify_start()
                .h_full()
                .min_w_0()
                .flex_1()
                .gap(px(12.0))
                .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
                .child(
                    div()
                        .size(px(layout.image_width))
                        .flex_none()
                        .rounded(px(4.0))
                        .overflow_hidden()
                        .bg(library_fill(palette, Fill::Card))
                        .flex()
                        .items_center()
                        .justify_center()
                        .when(thumbnail.is_none(), |art| {
                            art.child(glyph(icon, 20.0).text_color(rgb(palette.muted)))
                        })
                        .when_some(thumbnail, |art, image| {
                            art.child(img(image).size_full().object_fit(gpui::ObjectFit::Cover))
                        }),
                )
                .child(div().min_w_0().flex_1().truncate().child(title.clone()))
                .when_some(detail, |row, caption| {
                    row.child(
                        div()
                            .flex_none()
                            .text_size(px(12.0))
                            .text_color(rgb(palette.muted))
                            .child(caption),
                    )
                }),
            )
            .when(!selection_mode, |row| {
                row.child(
                    ui_button(
                        "play-card",
                        format!("Play {title}"),
                        Command::PlayLibraryCard(card),
                        true,
                        cx,
                    )
                    .size(px(32.0))
                    .child(glyph("\u{e768}", 14.0))
                    .opacity(0.0)
                    .group_hover(CARD_HOVER, |style| style.opacity(1.0))
                    .focus_visible(move |style| style.opacity(1.0).border_color(rgb(palette.text))),
                )
                .child(more)
            });
    }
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
                if palette.high_contrast { style.bg(ink).text_color(surface) }
                else { style.bg(rgb(0x333333)) }
            })
            .active(move |style| {
                if palette.high_contrast { style.bg(ink).text_color(surface) }
                else { style.bg(rgb(0x282828)) }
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
    let more = button(
        "card-options",
        format!("More options for {title}"),
        Command::ToggleMenu(menu),
        true,
        cx,
    )
    .child(glyph("\u{e712}", 14.0));
    let more = floating(track_menu_anchor(
        menu_toggle(more, view, menu, cx),
        view,
        menu,
    ))
    .right(px(12.0));
    div()
        .id((
            "media-tile",
            id.1 * 2 + usize::from(matches!(card, LibraryCard::Folder(_))),
        ))
        .group(CARD_HOVER)
        .relative()
        .w(px(layout.image_width + 8.0))
        .h(px(layout.row_height() - 4.0))
        .flex_none()
        .rounded(px(5.0))
        .hover(move |style| {
            style.bg(if palette.light || palette.high_contrast {
                rgba(palette.hover)
            } else {
                library_fill(palette, Fill::Header)
            })
        })
        .when(selected, |tile| {
            tile.bg(library_fill(palette, Fill::Header))
        })
        .when(!selection_mode, |tile| {
            tile.on_mouse_down(
                gpui::MouseButton::Right,
                cx.listener(move |view, _, window, cx| {
                    cx.stop_propagation();
                    view.command(Command::ToggleMenu(menu), window, cx);
                }),
            )
        })
        .child(
            button(
                id,
                title.clone(),
                if selection_mode {
                    Command::ToggleSelected(card)
                } else {
                    action
                },
                true,
                cx,
            )
            .h_full()
            .w_full()
            .pt(px(4.0))
            .px(px(4.0))
            .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
            .justify_start()
            .items_start()
            .flex_col()
            .child(
                div()
                    .h(px(picture_height))
                    .flex_none()
                    .w_full()
                    .rounded(px(4.0))
                    .overflow_hidden()
                    .bg(library_fill(palette, Fill::Card))
                    .flex()
                    .items_center()
                    .justify_center()
                    .when(thumbnail.is_none(), |image| {
                        image.child(glyph(icon, 42.0).text_color(rgb(palette.muted)))
                    })
                    .when_some(thumbnail, |image, data| {
                        image.child(img(data).size_full().object_fit(gpui::ObjectFit::Cover))
                    }),
            )
            .child(
                div()
                    .mt(px(4.0))
                    .px(px(4.0))
                    .w_full()
                    .line_height(px(19.0))
                    .line_clamp(2)
                    .overflow_hidden()
                    .font_weight(FontWeight::SEMIBOLD)
                    .child(title.clone()),
            )
            .when_some(detail, |tile, detail| {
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
            gallery_overlay(
                checkbox(
                    "select-library-item",
                    format!("Select {title}"),
                    selected,
                    true,
                    Command::ToggleSelected(card),
                    palette,
                    cx,
                )
                .when(!selection_mode && !menu_open, |button| {
                    button.opacity(0.0).group_hover(CARD_HOVER, |style| style.opacity(1.0))
                }),
                26.0,
            )
            .top(px(12.0))
            .left(px(12.0)),
        )
        .when(!selection_mode, |tile| {
            tile.child(
                floating(
                    button(
                        "play-card",
                        format!("Play {title}"),
                        Command::PlayLibraryCard(card),
                        view.browser.card_has_media(view.page, card),
                        cx,
                    )
                    .child(glyph("\u{e768}", 13.0)),
                )
                .left(px(12.0)),
            )
            .child(more)
        })
}

pub(crate) fn show_properties(
    view: &mut MediaApp,
    window: &mut gpui::Window,
    cx: &mut Context<MediaApp>,
) {
    let mut selection = view
        .browser
        .visible_cards(view.page, &view.library_query)
        .into_iter()
        .filter(|&card| {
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
        LibraryCard::Folder(index) => {
            let count = view.browser.data.video_folders[index].count;
            fields.push(("Items", count.to_string()));
        }
        LibraryCard::Media(_) => {
            if let Some(Some(ms)) = view.browser.durations.get(path) {
                fields.push(("Duration", duration_caption(*ms)));
            }
        }
    }
    view.show_properties("Properties", fields, window, cx);
}

fn gallery(view: &MediaApp, available: f32, cx: &Context<MediaApp>) -> Div {
    let folder_view = view.page == Page::Videos && view.browser.folders;
    if view.browser.items(view.page).is_empty() && view.browser.ready && !folder_view {
        return empty_library(view, available, cx);
    }
    let cards = view.browser.visible_cards(view.page, &view.library_query);
    let selected = cards
        .iter()
        .filter(|&&card| {
            view.browser
                .card_path(view.page, card)
                .is_some_and(|path| view.browser.selected.contains(path))
        })
        .count();
    let card_count = cards.len();
    let palette = view.palette();
    let button = |id, name, icon, command, accent| {
        command_button(id, name, icon, command, accent, palette, cx)
    };
    let toolbar = if selected > 0 {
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
            .child({
                let noun = if folder_view {
                    "item"
                } else if view.page == Page::Music {
                    "song"
                } else {
                    "video"
                };
                format!(
                    "{selected} {noun}{} selected",
                    if selected == 1 { "" } else { "s" }
                )
            })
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
            .child(button(
                "play-selected",
                "Play",
                "\u{e768}",
                Command::PlayLibrary(true),
                true,
            ))
            .child(button(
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
                bar.child(button(
                    "library-properties",
                    "Properties",
                    "\u{e946}",
                    Command::LibraryProperties,
                    false,
                ))
            })
    } else {
        div()
            .id("library-actions")
            .min_h(px(48.0))
            .flex()
            .flex_wrap()
            .items_center()
            .gap(px(8.0))
            .when(
                cards
                    .iter()
                    .any(|&card| view.browser.card_has_media(view.page, card)),
                |row| {
                    row.child(button(
                        "play-all",
                        "Play all",
                        "\u{e768}",
                        Command::PlayLibrary(false),
                        true,
                    ))
                },
            )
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
            .child({
                let menu = Menu::LibrarySort;
                let label = view.browser.sort.label();
                let trigger = menu_control(
                    "library-sort",
                    format!("Sort by {label}"),
                    Command::ToggleMenu(menu),
                    view,
                    cx,
                )
                .px(px(10.0))
                .gap(px(8.0))
                .child("Sort by:")
                .child(div().text_color(rgb(palette.accent)).child(label))
                .child(system_glyph("\u{e70d}", 11.0));
                track_menu_anchor(menu_toggle(trigger, view, menu, cx), view, menu)
            })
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
        .child(if selected > 0 {
            toolbar
                .flex_none()
                .with_animation(
                    ("selected-toolbar", view.page_animation),
                    Animation::new(Duration::from_millis(167)),
                    |bar, t| bar.opacity(t),
                )
                .into_any_element()
        } else {
            toolbar.flex_none().into_any_element()
        })
        .when(folder_view, |body| {
            body.when_some(folder, |body, path| {
                body.child(
                    div()
                        .flex()
                        .items_center()
                        .min_w(px(0.0))
                        .gap(px(6.0))
                        .pb(px(8.0))
                        .border_b_1()
                        .border_color(rgba(palette.border))
                        .child(
                            ui_button(
                                "folder-up",
                                "Up one folder",
                                Command::UpVideoFolder,
                                true,
                                cx,
                            )
                            .w(px(30.0))
                            .child(system_glyph("\u{e74a}", 14.0)),
                        )
                        .child(glyph("\u{e8b7}", 18.0))
                        .child(div().truncate().child(path.to_string_lossy().into_owned())),
                )
            })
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
                        let request = cards[start..end]
                            .iter()
                            .filter_map(|card| match *card {
                                LibraryCard::Media(index) => view
                                    .browser
                                    .items(view.page)
                                    .get(index)
                                    .map(|item| item.path.clone()),
                                LibraryCard::Folder(_) => None,
                            })
                            .collect::<Vec<_>>();
                        view.request_thumbnails(request.clone(), cx);
                        view.queue_durations(request, cx);
                        range
                            .map(|row| {
                                let first = row * columns;
                                div()
                                    .flex()
                                    .gap(px(2.0))
                                    .h(px(layout.row_height()))
                                    .children(
                                        cards[first..(first + columns).min(card_count)].iter().map(
                                            |&card| {
                                                gallery_tile(view, card, layout, selected != 0, cx)
                                            },
                                        ),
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
                    .child(img(gradient_art(Page::Playlists)).size(px(layout.image_width * 0.54)))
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
                .child(track_menu_anchor(menu_toggle(more, view, menu, cx), view, menu)
                    .block_mouse_except_scroll()),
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

fn queue(view: &MediaApp, cx: &Context<MediaApp>) -> Div {
    let palette = view.palette();
    let has_entries = !view.queue.is_empty();
    let indices: Vec<usize> = view
        .queue
        .iter()
        .enumerate()
        .filter(|(_, item)| {
            view.library_query.is_empty()
                || media_title(item)
                    .to_lowercase()
                    .contains(&view.library_query)
        })
        .map(|(index, _)| index)
        .collect();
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
            body.child(
                div()
                    .text_color(rgb(palette.muted))
                    .child("No matching media"),
            )
        })
        .child(
            uniform_list(
                "play-queue-list",
                indices.len(),
                cx.processor(move |view, range: Range<usize>, _, cx| {
                    let paths = indices[range.clone()]
                        .iter()
                        .map(|&index| view.queue[index].clone())
                        .collect();
                    view.request_thumbnails(paths, cx);
                    range
                        .map(|row| {
                            let index = indices[row];
                            let path = view.queue[index].as_path();
                            let title = media_title(path);
                            let selected = view.queue.selected() == Some(index);
                            let image = view.thumbnails.get(path).and_then(Clone::clone);
                            let palette = view.palette();
                            button(
                                ("queue-item", index),
                                title.clone(),
                                Command::PlayQueueItem(index),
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
                            .focus_visible(move |style| {
                                style.border_1().border_color(rgb(palette.text))
                            })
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
                                        art.child(
                                            img(data)
                                                .size_full()
                                                .object_fit(gpui::ObjectFit::Cover),
                                        )
                                    }),
                            )
                            .child(div().flex_1().min_w_0().truncate().child(title))
                        })
                        .collect::<Vec<_>>()
                }),
            )
            .flex_1()
            .min_h_0(),
        )
}

fn playlists(view: &MediaApp, available: f32, cx: &Context<MediaApp>) -> Div {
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
                                            indices[start
                                                ..(start + layout.columns).min(indices.len())]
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

fn settings_group(title: &'static str) -> Div {
    div()
        .w_full()
        .flex_none()
        .flex()
        .flex_col()
        .gap(px(2.0))
        .child(
            div()
                .ml(px(1.0))
                .mb(px(4.0))
                .text_size(px(14.0))
                .font_weight(FontWeight::SEMIBOLD)
                .child(title),
        )
}

fn settings_card(
    view: &MediaApp,
    id: &'static str,
    title: &'static str,
    icon: &'static str,
    section: SettingsSection,
    summary: impl Into<SharedString>,
    cx: &Context<MediaApp>,
) -> Div {
    let palette = view.palette();
    let summary = summary.into();
    let expanded = view.browser.settings.contains(&section);
    let symbol = if section == SettingsSection::Theme {
        system_glyph(icon, 20.0)
    } else {
        glyph(icon, 20.0)
    };
    let action = match section {
        SettingsSection::Music | SettingsSection::Video => {
            let music = section == SettingsSection::Music;
            Some(
                command_button(
                    (id, 0usize),
                    "Add folder",
                    "\u{e8f4}",
                    Command::LibraryFolder(music),
                    false,
                    palette,
                    cx,
                )
                .aria_label(if music {
                    "Add music folder"
                } else {
                    "Add video folder"
                }),
            )
        }
        SettingsSection::Refresh => Some(command_button(
            "refresh-library",
            if view.browser.scanning {
                "Refreshing…"
            } else {
                "Refresh"
            },
            "",
            Command::RefreshLibraries,
            false,
            palette,
            cx,
        )),
        _ => None,
    };
    let trigger = button(id, title, Command::SettingsSection(section), true, cx)
        .w_full()
        .h_full()
        .px(px(16.0))
        .justify_start()
        .when(!palette.light && !palette.high_contrast, |row| {
            row.bg(library_fill(palette, Fill::Header))
        })
        .hover(move |style| style.bg(library_fill(palette, Fill::Hover)))
        .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
        .aria_expanded(expanded)
        .child(div().flex_none().w(px(42.0)).child(symbol))
        .child(div().flex_1().min_w_0().child(title))
        .when(action.is_some(), |row| {
            row.child(div().flex_none().w(px(112.0)))
        })
        .when(action.is_none(), |row| {
            row.child(div().min_w_0().truncate().child(summary))
        })
        .child(div().ml(px(12.0)).flex_none().child(system_glyph(
            if expanded { "\u{e70e}" } else { "\u{e70d}" },
            12.0,
        )));
    let trigger = [true, false].into_iter().fold(trigger, |trigger, expand| {
        let view = cx.weak_entity();
        let action = if expand {
            AccessibleAction::Expand
        } else {
            AccessibleAction::Collapse
        };
        trigger.on_a11y_action(action, move |_, window, cx| {
            let _ = view.update(cx, |view, cx| {
                if view.browser.settings.contains(&section) != expand {
                    view.command(Command::SettingsSection(section), window, cx);
                }
            });
        })
    });
    // The optional action is a sibling so Add folder/Refresh never toggles
    // the section. The rest of the full-width header is the expander target.
    div()
        .flex_none()
        .rounded(px(4.0))
        .overflow_hidden()
        .when(palette.light || palette.high_contrast, |card| {
            card.bg(rgba(palette.surface))
        })
        .flex()
        .flex_col()
        .child(
            div()
                .relative()
                .w_full()
                .h(px(68.0))
                .flex_none()
                .child(trigger)
                .when_some(action, |header, button| {
                    header.child(
                        button
                            .absolute()
                            .top(px(18.0))
                            .right(px(42.0))
                            .block_mouse_except_scroll(),
                    )
                }),
        )
}

fn settings_detail(palette: Palette) -> Div {
    div()
        .w_full()
        .when(!palette.light && !palette.high_contrast, |body| {
            body.bg(library_fill(palette, Fill::Card))
        })
        .border_t_1()
        .border_color(settings_divider(palette))
        .pl(px(58.0))
        .pr(px(16.0))
        .pt(px(12.0))
        .pb(px(16.0))
        .flex()
        .flex_col()
        .gap(px(8.0))
        .items_start()
}

fn settings_libraries(view: &MediaApp, cx: &Context<MediaApp>) -> Div {
    let palette = view.palette();
    let library_rows = [
        (
            true,
            "music-paths",
            "Music library locations",
            SettingsSection::Music,
        ),
        (
            false,
            "video-paths",
            "Video library locations",
            SettingsSection::Video,
        ),
    ]
    .into_iter()
    .map(|(audio, id, title, section)| {
        let folders = &view.browser.data.locations[usize::from(!audio)];
        let expanded = view.browser.settings.contains(&section);
        settings_card(view, id, title, "\u{e8b7}", section, "", cx).when(expanded, |card| {
            card.child(
                div()
                    .flex()
                    .flex_col()
                    .items_start()
                    .children(folders.iter().enumerate().map(|(index, folder)| {
                        let label = folder.to_string_lossy().into_owned();
                        div()
                            .w_full()
                            .min_h(px(52.0))
                            .when(!palette.light && !palette.high_contrast, |row| {
                                row.bg(library_fill(palette, Fill::Card))
                            })
                            .pl(px(58.0))
                            .pr(px(44.0))
                            .py(px(8.0))
                            .border_t_1()
                            .border_color(settings_divider(palette))
                            .flex()
                            .items_center()
                            .gap(px(12.0))
                            .child(
                                div()
                                    .flex_1()
                                    .min_w(px(0.0))
                                    .line_clamp(2)
                                    .overflow_hidden()
                                    .child(label.clone()),
                            )
                            .child(
                                ui_button(
                                    (id, index),
                                    format!("Remove {label}"),
                                    Command::RemoveLibraryFolder(audio, index),
                                    true,
                                    cx,
                                )
                                .size(px(28.0))
                                .child(system_glyph("\u{e711}", 16.0)),
                            )
                    }))
                    .when(folders.is_empty(), |body| {
                        body.child(
                            settings_detail(palette)
                                .text_color(rgb(palette.muted))
                                .child("No folders added"),
                        )
                    }),
            )
        })
    });
    settings_group("Libraries").children(library_rows).child(
        settings_card(
            view,
            "refresh-libraries-details",
            "Refresh libraries",
            "\u{e90f}",
            SettingsSection::Refresh,
            "",
            cx,
        )
        .when(
            view.browser.settings.contains(&SettingsSection::Refresh),
            |card| {
                card.child(
                    settings_detail(palette)
                        .child("Scan your saved music and video folders for changes."),
                )
            },
        ),
    )
}

fn settings(view: &MediaApp, cx: &Context<MediaApp>) -> Stateful<Div> {
    let palette = view.palette();
    let accent = if view.appearance.system_accent {
        "Use system setting"
    } else {
        "Zest"
    };
    let preference = |id, label, selected, command| {
        let display = match label {
            "Zest" => "Zest (default color scheme)",
            "System accent" => "Use system setting",
            _ => label,
        };
        ui_button(id, label, command, true, cx)
            .when(!palette.light && !palette.high_contrast, |button| {
                button
                    .hover(move |style| style.bg(library_fill(palette, Fill::Header)))
                    .active(move |style| style.bg(library_fill(palette, Fill::Card)))
            })
            .role(Role::RadioButton)
            .aria_toggled(if selected {
                Toggled::True
            } else {
                Toggled::False
            })
            .justify_start()
            .gap(px(8.0))
            .focus_visible(move |style| style.border_1().border_color(rgb(palette.text)))
            .child(
                div()
                    .size(px(20.0))
                    .rounded_full()
                    .border_1()
                    .border_color(rgb(if selected {
                        palette.accent
                    } else {
                        palette.muted
                    }))
                    .flex()
                    .items_center()
                    .justify_center()
                    .when(selected, |ring| {
                        ring.bg(rgb(palette.accent)).child(
                            div()
                                .size(px(8.0))
                                .rounded_full()
                                .bg(rgb(palette.accent_ink)),
                        )
                    }),
            )
            .child(display)
    };
    div()
        .id("settings-scroll")
        .pt(px(36.0))
        .pb(px(24.0))
        .min_h(px(0.0))
        .flex_1()
        .overflow_y_scroll()
        .flex()
        .flex_col()
        .gap(px(28.0))
        .child(settings_libraries(view, cx))
        .child(
            settings_group("Personalization")
                .child(
                    settings_card(
                        view,
                        "app-theme",
                        "App theme",
                        "\u{e771}",
                        SettingsSection::Theme,
                        view.appearance.theme.label(),
                        cx,
                    )
                    .when(
                        view.browser.settings.contains(&SettingsSection::Theme),
                        |card| {
                            card.child(settings_detail(palette).children(
                                Theme::ALL.into_iter().map(|theme| {
                                    preference(
                                        theme.label(),
                                        theme.label(),
                                        theme == view.appearance.theme,
                                        Command::Theme(theme),
                                    )
                                }),
                            ))
                        },
                    ),
                )
                .child(
                    settings_card(
                        view,
                        "accent-color",
                        "Accent color",
                        "\u{e790}",
                        SettingsSection::Accent,
                        accent,
                        cx,
                    )
                    .when(
                        view.browser.settings.contains(&SettingsSection::Accent),
                        |card| {
                            card.child(
                                settings_detail(palette)
                                    .child(preference(
                                        "accent-zest",
                                        "Zest",
                                        !view.appearance.system_accent,
                                        Command::Accent(false),
                                    ))
                                    .child(preference(
                                        "accent-system",
                                        "System accent",
                                        view.appearance.system_accent,
                                        Command::Accent(true),
                                    )),
                            )
                        },
                    ),
                ),
        )
        .child(
            settings_group("Privacy").child(
                div()
                    .min_h(px(68.0))
                    .rounded(px(5.0))
                    .bg(library_fill(palette, Fill::Card))
                    .px(px(16.0))
                    .py(px(8.0))
                    .flex()
                    .items_center()
                    .gap(px(22.0))
                    .child(glyph("\u{e80f}", 20.0).flex_none())
                    .child(
                        div().flex_1().child("Remember recent media").child(
                            div()
                                .text_size(px(12.0))
                                .text_color(rgb(palette.muted))
                                .child("When enabled, Media Player will store a list of recently opened media items."),
                        ),
                    )
                    .child(
                        ui_button(
                            "remember-recent",
                            "Remember recent media",
                            Command::RememberRecent,
                            true,
                            cx,
                        )
                        .role(Role::Switch)
                        .aria_toggled(if view.browser.remember {
                            Toggled::True
                        } else {
                            Toggled::False
                        })
                        .gap(px(8.0))
                        .px(px(8.0))
                        .child(if view.browser.remember {
                            "Enabled"
                        } else {
                            "Disabled"
                        })
                        .child(
                            div()
                                .rounded_full()
                                .w(px(40.0))
                                .h(px(20.0))
                                .px(px(3.0))
                                .border_1()
                                .border_color(rgb(if view.browser.remember {
                                    palette.accent
                                } else {
                                    palette.muted
                                }))
                                .flex()
                                .items_center()
                                .when(view.browser.remember, |toggle| {
                                    toggle.justify_end().bg(rgb(palette.accent))
                                })
                                .child(div().size(px(12.0)).rounded_full().bg(rgb(
                                    if view.browser.remember {
                                        palette.accent_ink
                                    } else {
                                        palette.muted
                                    },
                                ))),
                        ),
                    ),
            ),
        )
        .child(
            settings_group("Playback").child(
                div()
                    .min_h(px(68.0))
                    .rounded(px(5.0))
                    .bg(library_fill(palette, Fill::Card))
                    .px(px(16.0))
                    .flex()
                    .items_center()
                    .gap(px(22.0))
                    .child(glyph("\u{e768}", 20.0).flex_none())
                    .child(div().flex_1().child("Playback engine"))
                    .child(anchored_button(
                        "engine",
                        view.pinned_engine.map_or("Automatic", crate::Engine::label),
                        Menu::Engine,
                        view,
                        cx,
                    )),
            ),
        )
        .child(
            settings_group("About").child(
                settings_card(
                    view,
                    "about-player",
                    "Media Player",
                    "\u{e946}",
                    SettingsSection::About,
                    env!("CARGO_PKG_VERSION"),
                    cx,
                )
                .when(
                    view.browser.settings.contains(&SettingsSection::About),
                    |card| {
                        card.child(settings_detail(palette).child("Media Player Project"))
                    },
                ),
            ).child(ui_button("settings-bug-reports", "Bug reports", Command::BugReports, true, cx).child("Bug reports")),
        )
}

pub fn body(view: &MediaApp, available: f32, cx: &Context<MediaApp>) -> Div {
    div()
        .flex()
        .flex_col()
        .flex_1()
        .min_h(px(0.0))
        .children(match view.page {
            Page::Music | Page::Videos => Some(gallery(view, available, cx).into_any_element()),
            Page::Queue => Some(queue(view, cx).into_any_element()),
            Page::Playlists => Some(playlists(view, available, cx).into_any_element()),
            Page::Settings => Some(
                settings(view, cx)
                    .with_animation(
                        ("settings-entrance", view.page_animation),
                        Animation::new(Duration::from_millis(250))
                            .with_easing(|t| 1.0 - (1.0 - t).powi(3)),
                        |body, t| body.relative().top(px(50.0 * (1.0 - t))).opacity(t),
                    )
                    .into_any_element(),
            ),
            Page::Home => None,
        })
}

#[cfg(test)]
mod library_layout_tests {
    use super::*;

    #[test]
    fn recorded_wide_gallery_keeps_an_incomplete_last_column() {
        let layout = CardLayout::new(Page::Videos, 1308.0);
        assert_eq!(layout.columns, 5);
        assert_eq!(layout.image_width, 224.0);
        assert_eq!(layout.image_height, 126.0);
        assert_eq!(layout.row_height(), 194.0);
        assert_eq!(CardLayout::new(Page::Videos, 457.0).columns, 1);
        assert_eq!(CardLayout::new(Page::Videos, 458.0).columns, 2);
    }

    #[test]
    fn music_rows_and_playlist_covers_are_square_and_tiny_video_cards_fit() {
        let song = CardLayout::new(Page::Music, 1308.0);
        assert_eq!(
            (
                song.columns,
                song.image_width,
                song.image_height,
                song.row_height()
            ),
            (1, 40.0, 40.0, 52.0)
        );
        let covers = CardLayout::new(Page::Playlists, 490.0);
        assert_eq!(
            (covers.columns, covers.image_width, covers.image_height),
            (2, 160.0, 160.0)
        );
        let narrow = CardLayout::new(Page::Videos, 98.0);
        assert_eq!(narrow.columns, 1);
        assert_eq!(narrow.image_width, 98.0);
    }
}

#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

mod grid;
mod playlists;
mod sidebar;

use std::{
    sync::{Arc, OnceLock},
    time::Duration,
};

use gpui::{
    AccessibleAction, Animation, AnimationExt, Context, Div, ElementId, FontWeight, RenderImage,
    Role, SharedString, Stateful, Toggled, div, img, prelude::*, px, rgb, rgba,
};

use crate::{
    Command, MediaApp, Menu, Page,
    appearance::Palette,
    controls::{button, glyph, menu_control, menu_toggle, track_menu_anchor, ui_button},
};

pub(crate) use grid::show_properties;
pub(crate) use sidebar::library;

#[derive(Clone, Copy)]
pub(super) enum Fill {
    Card,
    Header,
    Hover,
}

pub(super) fn library_fill(palette: Palette, level: Fill) -> gpui::Rgba {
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

pub(super) fn settings_divider(palette: Palette) -> gpui::Rgba {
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

pub(super) fn anchored_button(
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

// tiny-skia produces premultiplied RGBA. GPUI's atlas takes straight BGRA.
pub(super) fn illustration_bgra(bytes: &mut [u8]) {
    for pixel in bytes.as_chunks_mut::<4>().0 {
        if let Some(alpha) = std::num::NonZeroU16::new(u16::from(pixel[3])) {
            for channel in &mut pixel[..3] {
                *channel = (u16::from(*channel) * 255 / alpha).min(255) as u8;
            }
        }
        pixel.swap(0, 2);
    }
}

fn render_gradient_svg(shape: &str) -> Option<Arc<RenderImage>> {
    let svg = format!(
        r##"<svg xmlns="http://www.w3.org/2000/svg" width="320" height="320" viewBox="0 0 160 160"><defs><linearGradient id="accent" x1="0" y1="0" x2="1" y2="1"><stop stop-color="#ff892d"/><stop offset=".54" stop-color="#cf476f"/><stop offset="1" stop-color="#6b378c"/></linearGradient></defs><g fill="none" stroke="url(#accent)" stroke-width="8" stroke-linecap="round" stroke-linejoin="round">{shape}</g></svg>"##
    );
    let tree = resvg::usvg::Tree::from_str(&svg, &resvg::usvg::Options::default()).ok()?;
    let mut pixels = resvg::tiny_skia::Pixmap::new(320, 320)?;
    resvg::render(
        &tree,
        resvg::tiny_skia::Transform::identity(),
        &mut pixels.as_mut(),
    );
    let mut bytes = pixels.take();
    illustration_bgra(&mut bytes);
    let image = image::RgbaImage::from_raw(320, 320, bytes)?;
    Some(Arc::new(RenderImage::new(vec![image::Frame::new(image)])))
}

pub(super) fn gradient_art(page: Page) -> Option<Arc<RenderImage>> {
    static IMAGES: [OnceLock<Option<Arc<RenderImage>>>; 3] = [const { OnceLock::new() }; 3];
    let index = match page {
        Page::Music => 0,
        Page::Videos => 1,
        _ => 2,
    };
    IMAGES[index]
        .get_or_init(|| {
            let shapes = [
                r#"<path d="M67 116V41l55-18v75M67 63l55-18"/><ellipse cx="50" cy="118" rx="17" ry="14"/><ellipse cx="105" cy="100" rx="17" ry="14"/>"#,
                r#"<rect x="23" y="31" width="114" height="96" rx="12"/><path d="M23 54h114m-86-23v23m30-23v23m30-23v23M71 73l25 15-25 15Z"/>"#,
                r#"<path d="M35 7h90"/><rect x="14" y="27" width="132" height="126" rx="14"/><circle cx="80" cy="90" r="45"/><circle cx="80" cy="90" r="8"/>"#,
            ];
            render_gradient_svg(shapes[index])
        })
        .clone()
}

pub(super) fn empty_library(view: &MediaApp, width: f32, cx: &Context<MediaApp>) -> Div {
    let (title, detail, label, icon, fallback_glyph, command) = match view.page {
        Page::Music => (
            "We couldn't find any music",
            "Your music library doesn't contain any music content.",
            "Add folder",
            "\u{e8f4}",
            "\u{e940}",
            Command::LibraryFolder(true),
        ),
        Page::Videos => (
            "We couldn't find any videos",
            "Your video library doesn't contain any video content.",
            "Add folder",
            "\u{e8f4}",
            "\u{e8b2}",
            Command::LibraryFolder(false),
        ),
        _ => (
            "You don't have any playlists",
            "",
            "Create a new playlist",
            "\u{e710}",
            "\u{ed3b}",
            Command::CreatePlaylist(false),
        ),
    };
    let palette = view.palette();
    let compact = width < 640.0;
    let art_size = if compact { 90.0 } else { 150.0 };
    let art_element = if let Some(image) = gradient_art(view.page) {
        img(image).size(px(art_size)).flex_none().into_any_element()
    } else {
        div()
            .size(px(art_size))
            .flex_none()
            .flex()
            .items_center()
            .justify_center()
            .child(glyph(fallback_glyph, art_size * 0.45).text_color(rgb(palette.accent)))
            .into_any_element()
    };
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
                .child(art_element)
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

pub(super) fn checkbox(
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
    let focus = if over_art && !palette.high_contrast {
        rgb(0xffffff)
    } else {
        rgb(palette.text)
    };
    let view = cx.weak_entity();
    div()
        .id(id)
        .group(CHECK)
        .role(Role::CheckBox)
        .aria_label(label)
        .aria_toggled(if checked { Toggled::True } else { Toggled::False })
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
                        if dark_art {
                            style.bg(rgb(0x202020).opacity(0.55))
                        } else {
                            style
                        }
                    })
                    .group_active(CHECK, move |style| {
                        let style = style.border_color(rgb(palette.muted));
                        if dark_art {
                            style.bg(rgb(0x282828).opacity(0.55))
                        } else {
                            style
                        }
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

pub fn body(view: &MediaApp, available: f32, cx: &Context<MediaApp>) -> Div {
    div()
        .flex()
        .flex_col()
        .flex_1()
        .min_h(px(0.0))
        .children(match view.page {
            Page::Music | Page::Videos => Some(grid::gallery(view, available, cx).into_any_element()),
            Page::Queue => Some(playlists::queue(view, cx).into_any_element()),
            Page::Playlists => Some(playlists::playlists(view, available, cx).into_any_element()),
            // Keep settings-scroll and its focusable children under the same ID.
            Page::Settings => Some(
                sidebar::settings(view, cx)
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
    use super::grid::CardLayout;
    use super::*;

    #[test]
    fn library_art_reuses_one_image_per_design() {
        let music = gradient_art(Page::Music).expect("music illustration");
        let videos = gradient_art(Page::Videos).expect("videos illustration");
        let playlists = gradient_art(Page::Playlists).expect("playlists illustration");
        assert!(Arc::ptr_eq(&music, &gradient_art(Page::Music).unwrap()));
        assert!(Arc::ptr_eq(&videos, &gradient_art(Page::Videos).unwrap()));
        assert!(Arc::ptr_eq(&playlists, &gradient_art(Page::Playlists).unwrap()));
        assert!(!Arc::ptr_eq(&music, &videos));
        assert!(!Arc::ptr_eq(&videos, &playlists));
    }

    #[test]
    fn illustration_channels_keep_alpha_rounding_and_saturation() {
        let mut pixels = [12, 34, 56, 0, 1, 64, 130, 128, 11, 32, 250, 255];
        illustration_bgra(&mut pixels);
        assert_eq!(pixels, [56, 34, 12, 0, 255, 127, 1, 128, 250, 32, 11, 255]);
    }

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

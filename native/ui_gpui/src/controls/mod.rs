//! Modular GPUI playback controls, title bar, menus, transport bar, and modal overlays.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

pub(crate) mod menus;
mod overlays;
pub(crate) mod theme;
mod transport;

use gpui::{Context, Div, MouseButton, Role, Stateful, TextAlign, Window, WindowControlArea, div, img, prelude::*, px, rgb, rgba};

use crate::{
    Command, MediaApp, Menu, Page, TITLE_HEIGHT, library_ui, menu_bar,
    playback::TransportLayout,
};

pub(crate) use menus::{MenuEntry, menu_anchor_bounds, menu_rows, paint_flyout_panel};
pub(crate) use theme::{
    ThumbMotion, button, chrome_fill, glyph, menu_control, menu_toggle, owns_mouse_capture,
    player_mark, system_glyph, track_menu_anchor, ui_button, use_system_icons,
};

use menus::menu_popups;
use overlays::{entry_dialog, equalizer_dialog};
use theme::{caption_button, dismiss_mark, fade_in};
use transport::transport;

pub(crate) fn clock(seconds: f64) -> String {
    let seconds = seconds.max(0.0) as u64;
    format!(
        "{}:{:02}:{:02}",
        seconds / 3600,
        seconds / 60 % 60,
        seconds % 60
    )
}

fn titlebar(view: &MediaApp, window: &Window, cx: &Context<MediaApp>) -> Stateful<Div> {
    let playback = view.now_playing;
    let expanded = view.expanded_menu_bar(window);
    let opacity = if playback && window.is_fullscreen() {
        view.overlay.title
    } else {
        view.chrome.opacity
    };
    let back = if playback {
        Command::TogglePlaying
    } else {
        Command::Page(Page::Home)
    };
    let caption = if window.is_maximized() {
        "\u{e923}"
    } else {
        "\u{e922}"
    };
    div()
        .id("titlebar")
        .track_focus(&view.title_focus)
        .absolute()
        .top(px(-TITLE_HEIGHT * (1.0 - opacity)))
        .left(px(0.0))
        .right(px(0.0))
        .h(px(TITLE_HEIGHT))
        .opacity(opacity)
        .flex()
        .items_center()
        .text_size(px(12.0))
        .when(playback, |bar| {
            bar.bg(chrome_fill(view, window.is_fullscreen()))
        })
        .when(playback, |bar| bar.block_mouse_except_scroll())
        .child(
            ui_button(
                "title-back",
                "Back",
                back,
                playback || view.page != Page::Home,
                cx,
            )
            .w(px(48.0))
            .rounded_none()
            .child(glyph("\u{e72b}", 12.0)),
        )
        .child(
            div()
                .h_full()
                .flex()
                .items_center()
                .gap(px(8.0))
                .pl(px(8.0))
                .pr(px(10.0))
                .when(playback, |identity| {
                    identity.flex_none().w(px(120.0)).whitespace_nowrap()
                })
                .window_control_area(WindowControlArea::Drag)
                .child(if view.options.app_icon {
                    img(view.options.assets.join("MediaPlayerAppList.png"))
                        .size(px(24.0))
                        .into_any_element()
                } else {
                    player_mark(18.0).into_any_element()
                })
                .child(
                    div()
                        .when(playback, |name| name.relative().top(px(1.0)))
                        .child("Media Player"),
                ),
        )
        .when(playback, |bar| {
            let palette = view.palette();
            let divider = if palette.high_contrast {
                rgb(palette.text)
            } else if !palette.light && gpui_windows::uses_linear_composition(view.hwnd) {
                // Normalized to 240-nit UI white, the reference divider is sRGB 39 over 20.
                gpui::Rgba {
                    r: 1.0,
                    g: 1.0,
                    b: 1.0,
                    a: 0.0191,
                }
            } else {
                rgba(palette.border)
            };
            bar.child(
                div()
                    .flex_none()
                    .w(px(1.0))
                    .h(px(16.0))
                    .mr(px(7.0))
                    .bg(divider),
            )
            .when(expanded, |bar| bar.child(menu_bar::render(view, window, cx)))
            .when(!expanded, |bar| {
                bar.child(menu_bar::compact_button(view, cx))
            })
        })
        .child(
            div()
                .h_full()
                .flex_1()
                .window_control_area(WindowControlArea::Drag),
        )
        .when(window.is_fullscreen(), |bar| {
            bar.child(
                ui_button(
                    "leave-fullscreen-top",
                    "Restore window",
                    Command::Fullscreen,
                    true,
                    cx,
                )
                .w(px(46.0))
                .child(glyph("\u{e73f}", 12.0)),
            )
        })
        .when(!window.is_fullscreen(), |bar| {
            bar.child(caption_button(
                "Minimize",
                "\u{e921}",
                WindowControlArea::Min,
                cx,
            ))
            .child(caption_button(
                if window.is_maximized() {
                    "Restore down"
                } else {
                    "Maximize"
                },
                caption,
                WindowControlArea::Max,
                cx,
            ))
            .child(caption_button(
                "Close",
                "\u{e8bb}",
                WindowControlArea::Close,
                cx,
            ))
        })
}

pub(crate) fn player(
    view: &MediaApp,
    layout: &TransportLayout,
    width: f32,
    height: f32,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let scale = window.scale_factor();
    let viewport = view.playback_viewport(window, layout);
    let bounds = viewport.bounds(width * scale, height * scale);
    let picture = view
        .state
        .video_source()
        .filter(|_| view.now_playing && !view.closing)
        .and_then(|source| {
            viewport.fit(width * scale, height * scale, source.width, source.height)
        });
    let (caption_margin, picture_bottom) = picture.map_or((width * 0.1, 0.0), |rect| {
        (
            (rect.x + rect.width * 0.1) / scale,
            height - (rect.y + rect.height) / scale,
        )
    });
    let caption_bottom = picture_bottom.max(layout.footer_height as f32) + 18.0;
    let popups = menu_popups(view, layout, width, height, window, cx);
    let active = view.menu_anchor();
    view.menu_anchors.borrow_mut().retain(|menu, _| {
        Some(*menu) == active || !matches!(menu, Menu::LibraryCard(_) | Menu::Playlist(_))
    });
    div()
        .id("player")
        .role(Role::Application)
        .aria_label("Media Player")
        .on_drop(cx.listener(MediaApp::dropped))
        .relative()
        .size_full()
        .overflow_hidden()
        .font_family("Segoe UI Variable Text")
        .text_color(rgb(view.palette().text))
        .text_size(px(14.0))
        .track_focus(&view.focus)
        .on_mouse_move(cx.listener(|view, _, window, cx| {
            crate::transport_flyout::pointer_left(view, None, cx);
            view.pointer_activity(window, cx);
        }))
        .on_mouse_down(
            MouseButton::Left,
            cx.listener(|view, _, _, _| {
                view.chrome_keyboard = false;
                view.menu_bar.alt_pending = false;
            }),
        )
        .on_modifiers_changed(cx.listener(
            |view, event: &gpui::ModifiersChangedEvent, window, cx| {
                let mods = event.modifiers;
                if !view.now_playing
                    || view.entry.is_some()
                    || view.open_media.is_some()
                    || view.equalizer.is_some()
                    || view.properties.is_some()
                    || view.picker_open
                    || !window.is_window_active()
                {
                    view.menu_bar.alt_pending = false;
                } else if mods.alt {
                    view.menu_bar.alt_pending = !mods.control && !mods.shift && !mods.platform;
                } else if std::mem::take(&mut view.menu_bar.alt_pending) {
                    view.chrome_keyboard = true;
                    view.chrome_activity = true;
                    view.focus_menu_start(window, cx);
                }
                cx.notify();
            },
        ))
        .on_key_down(cx.listener(|view, event, window, cx| view.key(event, window, cx)))
        .when(view.now_playing, |root| {
            root.child(
                div()
                    .id("picture")
                    .absolute()
                    .top(px(bounds.y / scale))
                    .bottom(px((height - (bounds.y + bounds.height) / scale).max(0.0)))
                    .left(px(0.0))
                    .right(px(0.0))
                    .on_click(cx.listener(|view, event: &gpui::ClickEvent, window, cx| {
                        if view.menu.is_some() {
                            view.dismiss_menu();
                            view.sync_menu_focus(window, cx);
                            cx.notify();
                        } else if event.click_count() == 2 {
                            let command = if view.mini_player(window.is_fullscreen()) {
                                Command::Mini
                            } else {
                                Command::Fullscreen
                            };
                            view.command(command, window, cx);
                        }
                    })),
            )
        })
        .when(!view.now_playing, |root| {
            root.child(library_ui::library(view, layout, width, height, window, cx))
        })
        .when_some(
            view.bitmap_subtitle.as_ref().zip(picture),
            |root, (caption, rect)| {
                let left = rect.x / scale;
                let top = rect.y / scale;
                let scale_x = rect.width / (caption.width as f32 * scale);
                let scale_y = rect.height / (caption.height as f32 * scale);
                root.children(caption.regions.iter().map(|region| {
                    img(region.image.clone())
                        .absolute()
                        .left(px(left + region.x as f32 * scale_x))
                        .top(px(top + region.y as f32 * scale_y))
                        .w(px(region.width as f32 * scale_x))
                        .h(px(region.height as f32 * scale_y))
                        .object_fit(gpui::ObjectFit::Fill)
                }))
            },
        )
        .when(
            if view.now_playing && window.is_fullscreen() {
                view.overlay.title > 0.0
            } else {
                layout.shows(TransportLayout::TITLE) && view.chrome.opacity > 0.0
            },
            |root| root.child(titlebar(view, window, cx)),
        )
        .when(menu_bar::showing_key_tips(view, window), |root| {
            root.child(menu_bar::key_tips(view))
        })
        .when(
            view.now_playing && !view.rendered_subtitle.is_empty(),
            |root| {
                root.child(
                    div()
                        .absolute()
                        .left(px(caption_margin))
                        .right(px(caption_margin))
                        .bottom(px(caption_bottom))
                        .flex()
                        .justify_center()
                        .child(
                            div()
                                .max_w_full()
                                .px(px(10.0))
                                .py(px(3.0))
                                .rounded(px(3.0))
                                .bg(rgba(view.appearance.captions.backdrop()))
                                .text_color(rgb(view.appearance.captions.ink()))
                                .text_size(px(view.appearance.captions.font_size(height)))
                                .text_align(TextAlign::Center)
                                .child(view.rendered_subtitle.clone()),
                        ),
                )
            },
        )
        .when(
            layout.footer_height > 0.0 && view.chrome.opacity > 0.0,
            |root| root.child(transport(view, layout, width, window, cx)),
        )
        .when_some(view.error.clone(), |root, error| {
            let palette = view.palette();
            let (fill, text) = if palette.high_contrast {
                (palette.surface, palette.text)
            } else if palette.light {
                (0xfde7e9, 0x6e1c20)
            } else {
                (0x402422, 0xffe8e7)
            };
            root.child(
                div()
                    .id("session-error")
                    .role(Role::Alert)
                    .aria_label(error.clone())
                    .block_mouse_except_scroll()
                    .flex()
                    .items_center()
                    .gap(px(8.0))
                    .absolute()
                    .top(px(TITLE_HEIGHT + 8.0))
                    .left(px(16.0))
                    .right(px(16.0))
                    .pl(px(12.0))
                    .pr(px(4.0))
                    .py(px(4.0))
                    .bg(rgb(fill))
                    .text_color(rgb(text))
                    .when(palette.high_contrast, |panel| {
                        panel.border_1().border_color(rgb(text))
                    })
                    .rounded(px(5.0))
                    .child(div().flex_1().min_w(px(0.0)).overflow_hidden().child(error))
                    .child(
                        ui_button(
                            "dismiss-error",
                            "Dismiss error",
                            Command::DismissError,
                            true,
                            cx,
                        )
                        .flex_none()
                        .w(px(32.0))
                        .text_color(rgb(text))
                        .child(dismiss_mark(text)),
                    ),
            )
        })
        .when(view.menu.is_some(), |root| {
            root.child(
                div()
                    .id("dismiss-popup")
                    .absolute()
                    .left(px(0.0))
                    .right(px(0.0))
                    .top(px(if view.now_playing || view.menu != Some(Menu::Open) {
                        TITLE_HEIGHT
                    } else {
                        92.0
                    }))
                    .bottom(px(layout.footer_height as f32))
                    .on_click(cx.listener(|view, _, window, cx| {
                        view.dismiss_menu();
                        view.sync_menu_focus(window, cx);
                        cx.notify();
                    })),
            )
        })
        .children(popups)
        .when_some(view.open_media.as_ref(), |root, panel| {
            root.child(fade_in(
                crate::open_media::render(view, panel, height, width, cx),
                "open-media-animation",
                cx,
            ))
        })
        .when_some(
            view.entry.as_ref().filter(|_| view.open_media.is_none()),
            |root, entry| {
                root.child(fade_in(
                    entry_dialog(view, entry, height, cx),
                    ("entry-animation", entry.generation),
                    cx,
                ))
            },
        )
        .when_some(view.equalizer.as_ref(), |root, equalizer| {
            root.child(fade_in(
                equalizer_dialog(view, equalizer, height, cx),
                "equalizer-animation",
                cx,
            ))
        })
        .when_some(view.properties.as_ref(), |root, info| {
            root.child(fade_in(
                crate::dialogs::properties(view, info, height, cx),
                "properties-animation",
                cx,
            ))
        })
}

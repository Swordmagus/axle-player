//! Transport bar, timeline scrub slider, play ring, NVIDIA RTX VSR toggle, and volume flyout.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::sync::{Arc, OnceLock};

use gpui::{
    Context, Div, FontWeight, MouseButton, RenderImage, Role, Stateful, Window, WindowControlArea,
    div, img, prelude::*, px, rgb, rgba,
};

use crate::{
    Command, MediaApp, Menu, Repeat,
    commands::{CommandContext, CommandRegistry},
    menu_bar,
    playback::{Action, Capability, DiscAction, Navigation, NavigationKind, RingPalette, TransportLayout},
};

use super::{
    clock,
    menus::{MENU_INSET, menu_anchor_bounds},
    theme::{
        INK, chrome_fill, dark_linear_transport, flyout_surface, glyph, icon_button,
        session_button, session_icon_button, session_ui_button, slider_thumb, slider_track,
        system_glyph, track_menu_anchor, ui_button,
    },
};

const TRANSPORT_HIDE_OFFSET: f32 = 104.0;

// Shared by both horizontal sliders. The thumb stays inside the track at the
// endpoints. Hit testing uses the same travel distance as the filled track.
fn thumb_center(width: f32, fraction: f32) -> f32 {
    width.min(20.0) / 2.0 + fraction.clamp(0.0, 1.0) * (width - 20.0).max(0.0)
}

fn slider_fraction(width: f32, x: f32) -> f32 {
    ((x - width.min(20.0) / 2.0) / (width - 20.0).max(1.0)).clamp(0.0, 1.0)
}

fn timeline(
    view: &MediaApp,
    layout: &TransportLayout,
    width: f32,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let position = view
        .scrub
        .as_ref()
        .map_or(view.state.position, |scrub| scrub.target);
    let accent = view.palette().accent;
    let duration = view
        .scrub
        .as_ref()
        .map_or(view.state.duration, |scrub| scrub.duration);
    let held = view.scrub.as_ref().is_some_and(|scrub| scrub.held);
    let seekable =
        (view.state.can_seek() || held) && (!view.now_playing || view.chrome.interactive());
    let inset = if view.now_playing {
        layout.timeline_inset as f32
    } else {
        16.0
    };
    let clock_width = if view.now_playing {
        layout.clock_width as f32
    } else {
        59.0
    };
    let left = inset + clock_width;
    let rail = (width - 2.0 * left).max(0.0);
    let progress = if duration > 0.0 {
        (position / duration).clamp(0.0, 1.0) as f32
    } else {
        0.0
    };
    let thumb = thumb_center(rail, progress);
    let mut slider = div()
        .id("seek-slider")
        .role(Role::Slider)
        .aria_label("Playback position")
        .aria_min_numeric_value(0.0)
        .aria_max_numeric_value(duration.max(0.0))
        .aria_numeric_value(position)
        .relative()
        .when(
            view.now_playing && !window.is_fullscreen() && !view.mini_player(false),
            |rail| rail.top(px(-1.0)),
        )
        .h_full()
        .flex_1()
        .min_w(px(0.0))
        .child(
            div()
                .absolute()
                .top(px(14.0))
                .left(px(0.0))
                .right(px(0.0))
                .h(px(4.0))
                .rounded_full()
                .bg(slider_track(view, view.state.can_seek())),
        )
        .child(
            div()
                .absolute()
                .top(px(14.0))
                .left(px(0.0))
                .w(px(if progress > 0.0 { thumb } else { 0.0 }))
                .h(px(4.0))
                .rounded_full()
                .bg(rgb(accent)),
        )
        .child(slider_thumb(
            view,
            0,
            thumb,
            view.state.can_seek(),
            held,
            window,
            cx,
        ));
    if seekable {
        let handle = cx.weak_entity();
        let generation = view.state.generation;
        let gesture = gpui::canvas(
            |bounds, window, _| window.insert_hitbox(bounds, gpui::HitboxBehavior::Normal),
            move |bounds, hitbox, window, _| {
                let width = f32::from(bounds.size.width);
                let target = move |x: gpui::Pixels, offset: f32| {
                    f64::from(slider_fraction(
                        width,
                        f32::from(x - bounds.left()) - offset,
                    )) * duration
                };
                let down = handle.clone();
                window.on_mouse_event(move |event: &gpui::MouseDownEvent, phase, window, cx| {
                    if phase.bubble()
                        && event.button == MouseButton::Left
                        && hitbox.is_hovered(window)
                    {
                        let _ = down.update(cx, |view, cx| {
                            view.dismiss_menu();
                            view.sync_menu_focus(window, cx);
                            let dx = f32::from(event.position.x - bounds.left())
                                - thumb_center(width, progress);
                            let dy = f32::from(event.position.y - bounds.center().y);
                            let offset = if dx * dx + dy * dy <= 100.0 { dx } else { 0.0 };
                            view.begin_scrub(
                                generation,
                                target(event.position.x, offset),
                                offset,
                                cx,
                            );
                        });
                    }
                });
                // Capture-phase window listeners follow the same physical drag
                // outside both the narrow rail and the client's boundaries.
                let motion = handle.clone();
                window.on_mouse_event(move |event: &gpui::MouseMoveEvent, phase, _, cx| {
                    if phase.capture() && event.pressed_button == Some(MouseButton::Left) {
                        let _ = motion.update(cx, |view, cx| {
                            if let Some(scrub) = &view.scrub
                                && scrub.held
                                && scrub.generation == generation
                            {
                                view.move_scrub(target(event.position.x, scrub.grab_offset), cx);
                            }
                        });
                    }
                });
                window.on_mouse_event(move |event: &gpui::MouseUpEvent, phase, _, cx| {
                    if phase.capture() && event.button == MouseButton::Left {
                        let _ = handle.update(cx, |view, cx| {
                            if let Some(scrub) = &view.scrub
                                && scrub.held
                                && scrub.generation == generation
                            {
                                view.finish_scrub(target(event.position.x, scrub.grab_offset), cx);
                            }
                        });
                    }
                });
            },
        )
        .absolute()
        .inset_0();
        slider = slider
            .focusable()
            .tab_stop(true)
            .cursor_pointer()
            .child(gesture);
    }
    div()
        .id("timeline")
        .w_full()
        .h(px(32.0))
        .flex_none()
        .flex()
        .items_center()
        .px(px(inset))
        .text_size(px(12.0))
        .child(div().w(px(clock_width)).flex_none().child(clock(position)))
        .child(slider)
        .child(
            div()
                .w(px(clock_width))
                .flex_none()
                .text_right()
                .when(duration > 0.0, |clock_box| {
                    clock_box.child(clock((duration - position).max(0.0)))
                }),
        )
}

fn reference_ring(palette: &RingPalette, compact: bool) -> Arc<RenderImage> {
    const DIMENSION: u32 = 128;
    let side = DIMENSION as f32;
    let border = if compact { 2.0 / 36.0 } else { 4.0 / 50.0 };
    let slant = palette.end_y - palette.start_y;
    let stops = &palette.offsets[..palette.count as usize];
    let pixels = image::RgbaImage::from_fn(DIMENSION, DIMENSION, |x, y| {
        let u = (x as f32 + 0.5) / side;
        let v = (y as f32 + 0.5) / side;
        let radius = (u - 0.5).hypot(v - 0.5);
        let alpha = ((0.5 - radius).min(radius - (0.5 - border)) * side + 0.5).clamp(0.0, 1.0);
        let along = ((u + (v - palette.start_y) * slant) / (1.0 + slant * slant))
            .clamp(stops[0], stops[stops.len() - 1]);
        let right = stops
            .partition_point(|stop| *stop < along)
            .clamp(1, stops.len() - 1);
        let left = right - 1;
        let fraction = (along - stops[left]) / (stops[right] - stops[left]);
        let channel = |shift: u32| {
            let start = ((palette.colors[left] >> shift) & 255) as f32;
            let end = ((palette.colors[right] >> shift) & 255) as f32;
            (start + (end - start) * fraction).round() as u8
        };
        // GPUI's Windows atlas uses BGRA bytes for color sprites.
        image::Rgba([
            channel(0),
            channel(8),
            channel(16),
            (alpha * 255.0).round() as u8,
        ])
    });
    Arc::new(RenderImage::new(vec![image::Frame::new(pixels)]))
}

fn play_button(view: &MediaApp, size: f32, cx: &Context<MediaApp>) -> Stateful<Div> {
    type RingImages = (RingPalette, Arc<RenderImage>, Arc<RenderImage>);
    static RINGS: OnceLock<[RingImages; 3]> = OnceLock::new();
    let rings = RINGS.get_or_init(|| {
        std::array::from_fn(|state| {
            let palette = RingPalette::reference(state);
            let regular = reference_ring(&palette, false);
            let compact = reference_ring(&palette, true);
            (palette, regular, compact)
        })
    });
    let compact = size <= 36.0;
    let has_media = view.current.is_some() || !view.queue.is_empty();
    let state = if view.play_pressed {
        2
    } else {
        usize::from(view.play_hovered)
    };
    let (ring, regular, small) = &rings[state];
    let palette = view.palette();
    let image = if compact { small } else { regular };
    let border = if compact { 2.0 } else { 4.0 };
    let argb = if palette.light {
        [0xb3ffffff, 0x80f9f9f9, 0x4df9f9f9][state]
    } else {
        ring.background
    };
    let argb = if has_media {
        argb
    } else if palette.light {
        0x4df9f9f9
    } else {
        0x0bffffff
    };
    let background = argb.rotate_left(8);
    let linear = dark_linear_transport(view, palette);
    let background = if !linear {
        background
    } else if has_media {
        // The translucent normal face measures 42 sRGB on the dark footer.
        [0xe8e8e804, 0xe8e8e806, 0xe8e8e802][state]
    } else {
        0x333439ff
    };
    let (disabled_ink, disabled_outline) = if linear {
        (0x77797dff, 0x3f4046ff)
    } else if palette.light {
        (0x0000005c, 0x0000000f)
    } else {
        (0xffffff5d, 0xffffff14)
    };
    let playing = view.state.playing();
    let icon = if playing { "\u{e62e}" } else { "\u{f5b0}" };
    // A01: generation-bound PlayPause rejects stale callbacks after source switches.
    session_button(
        "play-pause",
        if playing { "Pause" } else { "Play" },
        view.state.generation,
        Command::PlayPause,
        has_media,
        cx,
    )
    .relative()
    .mx(px(4.0))
    .size(px(size))
    .flex_none()
    .rounded_full()
    .when(!has_media, |item| {
        item.opacity(1.0)
            .text_color(rgba(disabled_ink))
            .border(px(border))
            .border_color(rgba(disabled_outline))
    })
    .when(has_media && palette.system.is_none(), |button| {
        button.child(
            img(image.clone())
                .absolute()
                .size_full()
                .left(px(0.0))
                .top(px(0.0)),
        )
    })
    .when_some(palette.system.filter(|_| has_media), |button, color| {
        let alpha = [0xff, 0xe6, 0xcc][state];
        button
            .border(px(border))
            .border_color(rgba((color << 8) | alpha))
    })
    .child(
        div()
            .size(px((size - 2.0 * border).max(0.0)))
            .rounded_full()
            .bg(rgba(background))
            .flex()
            .items_center()
            .justify_center()
            .child(glyph(icon, 22.0)),
    )
    .when(has_media, |button| {
        button
            .on_hover(cx.listener(|view, hovered: &bool, _, cx| {
                view.play_hovered = *hovered;
                cx.notify();
            }))
            .on_mouse_down(
                MouseButton::Left,
                cx.listener(|view, _, _, cx| {
                    view.play_pressed = true;
                    cx.notify();
                }),
            )
            .on_mouse_up(
                MouseButton::Left,
                cx.listener(|view, _, _, cx| {
                    view.play_pressed = false;
                    cx.notify();
                }),
            )
            .on_mouse_up_out(
                MouseButton::Left,
                cx.listener(|view, _, _, cx| {
                    view.play_pressed = false;
                    cx.notify();
                }),
            )
    })
}

fn transport_center(
    view: &MediaApp,
    layout: &TransportLayout,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let has_media = view.current.is_some();
    let can_play = has_media || !view.queue.is_empty();
    let generation = view.state.generation;
    let size = layout.play_size as f32;
    let shuffle = if view.queue.shuffled() {
        "\u{e8b1}"
    } else {
        "\u{e30d}"
    };
    let repeat = match view.repeat {
        Repeat::Off => "\u{f5e7}",
        Repeat::All => "\u{e8ee}",
        Repeat::One => "\u{e8ed}",
    };
    div()
        .id("transport-center")
        .h_full()
        .w(px(layout.center_width as f32))
        .flex_none()
        .flex()
        .items_center()
        .justify_center()
        .when(layout.shows(TransportLayout::SHUFFLE_REPEAT), |row| {
            row.child(icon_button(
                "shuffle",
                "Shuffle",
                shuffle,
                Command::Shuffle,
                can_play,
                cx,
            ))
        })
        .when(layout.shows(TransportLayout::ADJACENT), |row| {
            row.child(session_icon_button(
                "previous",
                "Previous",
                "\u{e622}",
                generation,
                Command::Previous,
                view.can_previous(),
                cx,
            ))
        })
        .when(layout.shows(TransportLayout::SKIP), |row| {
            row.child(session_icon_button(
                "back-ten",
                "Skip back 10 seconds",
                "\u{ed3c}",
                generation,
                Command::Native(Action::Back10, 0.0),
                view.state.can_seek(),
                cx,
            ))
        })
        .child(play_button(view, size, cx))
        .when(layout.shows(TransportLayout::SKIP), |row| {
            row.child(session_icon_button(
                "skip-thirty",
                "Skip forward 30 seconds",
                "\u{ed3d}",
                generation,
                Command::Native(Action::Forward30, 0.0),
                view.state.can_seek(),
                cx,
            ))
        })
        .when(layout.shows(TransportLayout::ADJACENT), |row| {
            row.child(session_icon_button(
                "next",
                "Next",
                "\u{e623}",
                generation,
                Command::Next,
                view.can_next(),
                cx,
            ))
        })
        .when(layout.shows(TransportLayout::SHUFFLE_REPEAT), |row| {
            row.child(icon_button(
                "repeat",
                "Repeat",
                repeat,
                Command::Repeat,
                can_play,
                cx,
            ))
        })
}

fn transport_left(
    view: &MediaApp,
    layout: &TransportLayout,
    side: gpui::Pixels,
    full: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let has_media = view.current.is_some();
    let title = view.title.clone();
    let generation = view.state.generation;
    div()
        .id("transport-identity")
        .h_full()
        .w(side)
        .flex_none()
        .min_w(px(0.0))
        .flex()
        .items_center()
        .gap(px(8.0))
        .overflow_hidden()
        .pl(px(if view.now_playing {
            layout.title_inset as f32
        } else {
            5.0
        }))
        .when(view.mini_player(full), |row| {
            row.child(menu_bar::compact_button(view, cx)).child(
                div()
                    .h_full()
                    .flex_1()
                    .window_control_area(WindowControlArea::Drag),
            )
        })
        .when(
            view.now_playing && !view.mini_player(full) && view.is_bluray(),
            |row| {
                row.child(
                    session_ui_button(
                        "bluray-home",
                        "Blu-ray top menu",
                        generation,
                        Command::Navigate(NavigationKind::DiscMenu, DiscAction::Open as i32),
                        view.navigation.as_ref().is_some_and(Navigation::has_menu),
                        cx,
                    )
                    .flex_none()
                    .w(px(36.0))
                    .child(system_glyph("\u{e80f}", 16.0)),
                )
            },
        )
        .when(
            !view.now_playing && layout.shows(TransportLayout::ARTWORK) && view.state.extent != 0,
            |row| {
                row.child(
                    ui_button(
                        "current-thumbnail",
                        "Now playing",
                        Command::ShowPlaying,
                        true,
                        cx,
                    )
                    .w(px(layout.artwork_width as f32))
                    .h(px(72.0))
                    .flex_none(),
                )
            },
        )
        .when(
            layout.shows(TransportLayout::INFORMATION) && has_media,
            |row| {
                row.child(
                    div()
                        .max_w_full()
                        .min_w(px(0.0))
                        .font_weight(FontWeight::SEMIBOLD)
                        .text_size(px(layout.title_size as f32))
                        .truncate()
                        .child(title),
                )
            },
        )
}

fn transport_right(
    view: &MediaApp,
    layout: &TransportLayout,
    side: gpui::Pixels,
    full: bool,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let has_media = view.current.is_some();
    let volume = match (view.state.muted(), view.state.volume) {
        (true, _) => "\u{e74f}",
        (_, 0) => "\u{e992}",
        (_, 1..=33) => "\u{e993}",
        (_, 34..=66) => "\u{e994}",
        _ => "\u{e995}",
    };
    let more = track_menu_anchor(
        icon_button(
            "overflow",
            "More options",
            "\u{e712}",
            Command::ToggleMenu(Menu::Overflow),
            true,
            cx,
        ),
        view,
        Menu::Overflow,
    );
    let ctx = CommandContext::from_view(view, full);
    div()
        .id("transport-commands")
        .h_full()
        .map(|row| {
            if view.now_playing && !full && !view.mini_player(full) {
                // GPUI snaps the fixed leading and center widths to device pixels.
                // Give the right-aligned commands every pixel remaining in the row.
                row.flex_1()
            } else {
                row.w(side).flex_none()
            }
        })
        .min_w(px(0.0))
        .flex()
        .items_center()
        .justify_end()
        .when(view.mini_player(full), |row| {
            row.pr(px(8.0)).child(
                ui_button("exit-mini", "Exit mini player", Command::Mini, true, cx)
                    .size(px(32.0))
                    .rounded_full()
                    .child(system_glyph("\u{e923}", 14.0)),
            )
        })
        .when(layout.shows(TransportLayout::RIGHT_COMMANDS), |row| {
            let columns = (f32::from(side) / 44.0).floor() as usize;
            let windows = layout.shows(TransportLayout::WINDOW_BUTTONS) && columns >= 5;
            let volume_visible = columns >= 2 && layout.shows(TransportLayout::VOLUME);
            let languages_visible =
                columns >= 2 + (if windows { 2 } else { 0 }) + usize::from(volume_visible);
            let vsr_state = view.state.rtx_toggle_state(view.engine);
            let configured = view.state.supports(Capability::RtxConfigured);
            let requested = view.state.supports(Capability::RtxRequested);
            let toggle = CommandRegistry::vsr_toggle(view.state.generation, configured, requested);
            // Strictly hidden whenever active engine does not support VSR,
            // NVIDIA driver VSR is disabled, or GPU is not RTX.
            let rtx = vsr_state != crate::playback::rtx_vsr::RtxToggleState::Hidden
                && CommandRegistry::available(toggle, &ctx);
            let rtx_columns = 3 + (if windows { 2 } else { 0 }) + usize::from(volume_visible);
            // Bottom-right order: [rtx-vsr] -> [languages/subtitles] -> [volume/audio] -> [fullscreen] -> [mini] -> [more]
            row.when(rtx && columns >= rtx_columns, |row| {
                let active = matches!(
                    vsr_state,
                    crate::playback::rtx_vsr::RtxToggleState::PendingOn
                        | crate::playback::rtx_vsr::RtxToggleState::Active
                );
                let label = if active {
                    "Disable NVIDIA RTX Video Super Resolution"
                } else {
                    "Enable NVIDIA RTX Video Super Resolution"
                };
                let p = view.palette();
                row.child(
                    session_ui_button("rtx-vsr", label, view.state.generation, toggle, true, cx)
                        .aria_toggled(if active {
                            gpui::Toggled::True
                        } else {
                            gpui::Toggled::False
                        })
                        .w(px(40.0))
                        .mx(px(2.0))
                        .flex_none()
                        .when(
                            vsr_state == crate::playback::rtx_vsr::RtxToggleState::Active,
                            |b| b.bg(rgba(p.surface)).text_color(rgb(p.accent)),
                        )
                        .text_size(px(11.0))
                        .font_weight(FontWeight::SEMIBOLD)
                        .child("VSR"),
                )
            })
            .when(languages_visible, |row| {
                row.child(track_menu_anchor(
                    icon_button(
                        "languages",
                        "Languages and subtitles",
                        "\u{ed1e}",
                        Command::ToggleMenu(Menu::Languages),
                        has_media,
                        cx,
                    ),
                    view,
                    Menu::Languages,
                ))
            })
            .when(volume_visible, |row| {
                row.child(track_menu_anchor(
                    icon_button(
                        "volume",
                        "Volume",
                        volume,
                        Command::ToggleMenu(Menu::Volume),
                        has_media,
                        cx,
                    ),
                    view,
                    Menu::Volume,
                ))
            })
            .when(windows, |row| {
                row.child(icon_button(
                    "fullscreen",
                    if full {
                        "Exit fullscreen"
                    } else {
                        "Fullscreen"
                    },
                    if full { "\u{e73f}" } else { "\u{e740}" },
                    Command::Fullscreen,
                    true,
                    cx,
                ))
                .child(icon_button(
                    "mini",
                    "Mini player",
                    "\u{ee49}",
                    Command::Mini,
                    has_media && !full,
                    cx,
                ))
            })
            .child(more)
        })
}

pub(super) fn transport(
    view: &MediaApp,
    layout: &TransportLayout,
    width: f32,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let full = window.is_fullscreen();
    let side = px(((width - layout.center_width as f32) / 2.0).max(0.0));
    let preview =
        !view.now_playing && layout.shows(TransportLayout::ARTWORK) && view.state.extent != 0;
    let preview_top = px((layout.footer_height - layout.bottom_inset - 77.0).max(0.0) as f32);
    let preview_right = px(layout.artwork_width as f32 + 5.0);
    let left = transport_left(view, layout, side, full, cx);
    let center = transport_center(view, layout, cx);
    let right = transport_right(view, layout, side, full, cx);
    div()
        .id("transport")
        .track_focus(&view.transport_focus)
        .absolute()
        .left(px(0.0))
        .right(px(0.0))
        .bottom(px(
            -TRANSPORT_HIDE_OFFSET.min(layout.footer_height as f32) * (1.0 - view.chrome.opacity),
        ))
        .h(px(layout.footer_height as f32))
        .opacity(view.chrome.opacity)
        .pb(px(layout.bottom_inset as f32))
        .flex()
        .flex_col()
        .when(view.now_playing, |panel| {
            panel
                .border_t_1()
                .border_color(rgba(0x00000019))
                .bg(chrome_fill(view, full))
                .block_mouse_except_scroll()
        })
        .when(!view.now_playing && !preview, |panel| {
            panel.bg(rgb(view.palette().chrome))
        })
        .when(!view.now_playing, |panel| {
            let seam = if view.palette().light {
                0xc9c9ce
            } else {
                0x1b1c22
            };
            panel.child(
                div()
                    .absolute()
                    .left(px(0.0))
                    .right(px(0.0))
                    .top(px(0.0))
                    .h(px(1.0))
                    .bg(rgb(seam)),
            )
        })
        .when(preview, |panel| {
            let fill = || div().absolute().bg(rgb(view.palette().chrome));
            panel
                .child(
                    fill()
                        .left(px(0.0))
                        .right(px(0.0))
                        .top(px(0.0))
                        .h(preview_top),
                )
                .child(
                    fill()
                        .left(px(0.0))
                        .w(px(5.0))
                        .top(preview_top)
                        .bottom(px(0.0)),
                )
                .child(
                    fill()
                        .left(preview_right)
                        .right(px(0.0))
                        .top(preview_top)
                        .bottom(px(0.0)),
                )
                .child(
                    fill()
                        .left(px(0.0))
                        .right(px(0.0))
                        .top(preview_top + px(72.0))
                        .bottom(px(0.0)),
                )
        })
        .when(layout.shows(TransportLayout::PROGRESS), |panel| {
            panel.child(timeline(view, layout, width, window, cx))
        })
        .child(
            div()
                .id("transport-row")
                .flex_1()
                .min_h(px(0.0))
                .w_full()
                .flex()
                .items_center()
                .child(left)
                .child(center)
                .child(right),
        )
}

pub(super) fn volume_popup(
    view: &MediaApp,
    layout: &TransportLayout,
    width: f32,
    height: f32,
    window: &Window,
    cx: &Context<MediaApp>,
) -> Stateful<Div> {
    let palette = view.palette();
    let rail = 180.0_f32.min((width - 124.0).max(40.0));
    let panel_width = rail + 104.0;
    let anchor_right = if layout.shows(TransportLayout::WINDOW_BUTTONS) {
        84.0
    } else {
        12.0
    };
    let anchor = menu_anchor_bounds(view, Menu::Volume, window);
    let center = anchor.map_or(width - anchor_right, |bounds| {
        f32::from(bounds.left()) + f32::from(bounds.size.width) / 2.0
    });
    let left = (center - panel_width / 2.0).clamp(
        MENU_INSET,
        (width - panel_width - MENU_INSET).max(MENU_INSET),
    );
    let above = anchor.map_or(height - layout.footer_height as f32, |bounds| {
        f32::from(bounds.top())
    });
    let top = (above - 62.0).clamp(MENU_INSET, (height - 60.0 - MENU_INSET).max(MENU_INSET));
    // At 179.9–180.3 s the original 60 Hz recording shows the 60-DIP
    // flyout rising from its button while the panel reaches full opacity.
    let (rise, opacity) = if cx.reduce_motion() {
        (0.0, 1.0)
    } else {
        const RISE: [f32; 15] = [
            10.0, 8.0, 6.05, 4.8, 3.75, 2.1, 1.75, 1.15, 1.15, 1.0, 0.75, 0.5, 0.2, 0.1, 0.0,
        ];
        const ALPHA: [f32; 6] = [0.0, 0.104, 0.412, 0.638, 0.809, 1.0];
        let sample = view.menu_opened_at.elapsed().as_secs_f32() * 60.0;
        let interp = |values: &[f32]| {
            let index = (sample as usize).min(values.len() - 1);
            let next = values[(index + 1).min(values.len() - 1)];
            values[index] + (next - values[index]) * sample.fract()
        };
        if sample < (RISE.len() - 1) as f32 {
            window.request_animation_frame();
        }
        (interp(&RISE), interp(&ALPHA))
    };
    let zest_hdr = !view.appearance.system_accent && dark_linear_transport(view, palette);
    let offset = if zest_hdr { 1.0 } else { 0.0 };
    let inset = 10.0 - offset;
    let travel = rail - 2.0 * inset;
    let volume = view.displayed_volume().clamp(0, 100);
    let played = inset + volume as f32 / 100.0 * travel;
    let dragging = view.volume_grab_offset.is_some();
    let muted = view.state.muted();
    let fill = if zest_hdr {
        if dragging {
            rgba((palette.accent << 8) | 0xcc)
        } else {
            rgb(0xff8236)
        }
    } else {
        rgb(palette.accent)
    };
    let handle = cx.weak_entity();
    let gesture = gpui::canvas(
        |bounds, window, _| window.insert_hitbox(bounds, gpui::HitboxBehavior::Normal),
        move |bounds, hitbox, window, _| {
            let travel = (f32::from(bounds.size.width) - 2.0 * inset).max(1.0);
            let at = move |x: gpui::Pixels, grab_offset: f32| {
                let fraction = (f32::from(x - bounds.left()) - grab_offset - inset) / travel;
                (100.0 * fraction.clamp(0.0, 1.0)).round() as i32
            };
            let down = handle.clone();
            window.on_mouse_event(move |event: &gpui::MouseDownEvent, phase, window, cx| {
                if phase.bubble() && event.button == MouseButton::Left && hitbox.is_hovered(window)
                {
                    let _ = down.update(cx, |view, cx| {
                        let thumb = inset + view.displayed_volume() as f32 * 0.01 * travel;
                        let dx = f32::from(event.position.x - bounds.left()) - thumb;
                        let dy = f32::from(event.position.y - bounds.center().y);
                        let offset = if dx * dx + dy * dy <= 100.0 { dx } else { 0.0 };
                        view.volume_grab_offset = Some(offset);
                        view.set_volume(at(event.position.x, offset), cx);
                        cx.notify();
                    });
                }
            });
            let motion = handle.clone();
            window.on_mouse_event(move |event: &gpui::MouseMoveEvent, phase, _, cx| {
                if phase.capture() {
                    let _ = motion.update(cx, |view, cx| {
                        if let Some(offset) = view.volume_grab_offset
                            && event.pressed_button == Some(MouseButton::Left)
                        {
                            view.set_volume(at(event.position.x, offset), cx);
                        }
                    });
                }
            });
            window.on_mouse_event(move |event: &gpui::MouseUpEvent, phase, _, cx| {
                if phase.capture() && event.button == MouseButton::Left {
                    let _ = handle.update(cx, |view, cx| {
                        if let Some(offset) = view.volume_grab_offset {
                            view.set_volume(at(event.position.x, offset), cx);
                            view.finish_volume_drag(cx);
                        }
                    });
                }
            });
        },
    )
    .absolute()
    .inset_0();
    let slider = div()
        .id("volume-slider")
        .group("volume-slider")
        .role(Role::Slider)
        .aria_label("Volume")
        .aria_min_numeric_value(0.0)
        .aria_max_numeric_value(100.0)
        .aria_numeric_value(f64::from(volume))
        .relative()
        .left(px(offset))
        .top(px(offset))
        .w(px(rail))
        .h(px(32.0))
        .focusable()
        .tab_stop(true)
        .focus_visible(|style| style.border_1().border_color(rgb(INK)))
        .cursor_pointer()
        .child(
            div()
                .absolute()
                .top(px(14.0))
                .w_full()
                .h(px(4.0))
                .rounded_full()
                .bg(slider_track(view, true)),
        )
        .child(
            div()
                .id("volume-active-rail")
                .absolute()
                .top(px(14.0))
                .w(px(if volume > 0 { played } else { 0.0 }))
                .h(px(4.0))
                .rounded_full()
                .bg(fill)
                .when(zest_hdr && !dragging, |track| {
                    track.group_hover("volume-slider", |style| {
                        style.bg(rgba((palette.accent << 8) | 0xe6))
                    })
                }),
        )
        .child(slider_thumb(view, 1, played, true, dragging, window, cx))
        .child(gesture);
    flyout_surface(
        div()
            .id("volume-popup")
            .track_focus(&view.menu_focus)
            .role(Role::Group)
            .aria_label("Volume")
            .block_mouse_except_scroll()
            .absolute()
            .left(px(left))
            .top(px(top + rise))
            .w(px(panel_width))
            .h(px(60.0))
            .flex()
            .items_center()
            .child(
                session_ui_button(
                    "volume-mute",
                    if muted { "Unmute" } else { "Mute" },
                    view.state.generation,
                    Command::Native(Action::Mute, f64::from(!muted)),
                    view.current.is_some(),
                    cx,
                )
                .mx(px(12.0))
                .size(px(36.0))
                .flex_none()
                .child(glyph(if muted { "\u{e74f}" } else { "\u{e767}" }, 16.0)),
            )
            .child(slider)
            .child(
                div()
                    .ml(px(12.0))
                    .text_size(px(12.0))
                    .child(volume.to_string()),
            ),
        palette,
    )
    .when(dark_linear_transport(view, palette), |panel| {
        panel.bg(rgb(0x2e2e2e))
    })
    .opacity(opacity)
}

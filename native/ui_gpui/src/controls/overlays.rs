//! Modal overlay dialogs: text entry (Go To / Delay / Playlist / Network) and Equalizer.
#![forbid(unsafe_code)]
#![cfg_attr(not(test), deny(clippy::unwrap_used, clippy::expect_used))]

use std::{cell::Cell, rc::Rc};

use gpui::{Context, FontWeight, MouseButton, Role, Stateful, Window, div, prelude::*, px, rgb, rgba};

use super::theme::ui_button;
use crate::{
    Command, Entry, EntryKind, EqualizerPanel, MediaApp,
    appearance::Palette,
    playback::DelayTarget,
};

pub(super) fn entry_dialog(
    view: &MediaApp,
    entry: &Entry,
    height: f32,
    cx: &Context<MediaApp>,
) -> Stateful<gpui::Div> {
    let palette = view.palette();
    let (title, instruction, label, error) = match entry.kind {
        EntryKind::Delay(target) => (
            if target == DelayTarget::Audio {
                "Audio delay"
            } else {
                "Subtitle delay"
            },
            "Enter whole milliseconds. Positive values play later. Negative values play earlier.",
            "Set delay",
            if entry.generation != view.state.generation {
                "The item changed. Reopen Synchronization for this item."
            } else if DelayTarget::parse_ms(&entry.edit.text).is_none() {
                "Enter a whole number from −2147483648 to 2147483647."
            } else {
                "The playback engine could not accept that delay."
            },
        ),
        EntryKind::Playlist => (
            "Create a new playlist",
            "Enter a name for your playlist.",
            "Create",
            "Enter a valid, unused playlist name.",
        ),
        EntryKind::Network => (
            "Open network stream",
            "Enter a stream URL.",
            "Open",
            "Enter a valid stream URL.",
        ),
        EntryKind::Time => (
            "Go to time",
            "Enter a time in seconds or as hours:minutes:seconds.",
            "Go",
            "Enter a time within the media duration.",
        ),
    };
    crate::dialogs::layer("entry-modal").child(
        crate::dialogs::surface("entry-dialog", title, 410.0, height, palette)
            .overflow_y_scroll()
            .p(px(if height < 400.0 { 12.0 } else { 24.0 }))
            .flex()
            .flex_col()
            .gap(px(12.0))
            .child(
                div()
                    .text_size(px(20.0))
                    .font_weight(FontWeight::SEMIBOLD)
                    .child(title),
            )
            .child(div().child(instruction))
            .child(crate::search::entry_field(view, title, cx))
            .when(entry.error, |dialog| {
                dialog.child(
                    div()
                        .id("entry-validation")
                        .role(Role::Alert)
                        .aria_label(error)
                        .text_color(rgb(0xffa99b))
                        .child(error),
                )
            })
            .child(
                div()
                    .flex()
                    .gap(px(8.0))
                    .justify_end()
                    .child(
                        ui_button("entry-submit", label, Command::SubmitEntry, true, cx)
                            .w(px(92.0))
                            .bg(rgb(palette.accent))
                            .text_color(rgb(palette.accent_ink))
                            .child(label),
                    )
                    .child(
                        ui_button("entry-cancel", "Cancel", Command::CancelEntry, true, cx)
                            .w(px(92.0))
                            .bg(rgba(palette.surface))
                            .child("Cancel"),
                    ),
            ),
    )
}

const EQ_PLOT_HEIGHT: f32 = 138.0;
const EQ_THUMB_INSET: f32 = 10.0;
const EQ_FREQUENCIES: [&str; 10] = [
    "31.25 Hz", "62.5 Hz", "125 Hz", "250 Hz", "500 Hz", "1 kHz", "2 kHz", "4 kHz", "8 kHz",
    "16 kHz",
];

fn equalizer_slider(
    lane: usize,
    label: &'static str,
    value: i32,
    limit: i32,
    editable: bool,
    palette: Palette,
    cx: &Context<MediaApp>,
) -> Stateful<gpui::Div> {
    let preamp = lane == 0;
    let fraction = (value + limit) as f32 / (limit * 2) as f32;
    let area = Rc::new(Cell::new(None::<gpui::Bounds<gpui::Pixels>>));
    let measure = area.clone();
    let gain = move |point: gpui::Point<gpui::Pixels>| {
        area.get().map(|bounds| {
            let (offset, length) = if preamp {
                (point.x - bounds.left(), bounds.size.width)
            } else {
                (bounds.bottom() - point.y, bounds.size.height)
            };
            let fraction = (f32::from(offset) - EQ_THUMB_INSET)
                / (f32::from(length) - 2.0 * EQ_THUMB_INSET).max(1.0);
            ((fraction.clamp(0.0, 1.0) * (limit * 2) as f32).round() as i32) - limit
        })
    };
    let move_gain = gain.clone();
    let finish = finish_equalizer_drag(lane, gain.clone(), cx);
    let finish_outside = finish_equalizer_drag(lane, gain.clone(), cx);
    let rail = || div().absolute().rounded_full().bg(rgb(palette.muted));
    let knob = || {
        div()
            .absolute()
            .size(px(16.0))
            .rounded_full()
            .bg(rgb(palette.chrome))
            .flex()
            .items_center()
            .justify_center()
            .child(div().size(px(9.0)).rounded_full().bg(rgb(palette.accent)))
    };
    div()
        .id(("eq-band", lane))
        .role(Role::Slider)
        .aria_label(label)
        .aria_value(format!("{value:+} dB"))
        .relative()
        .rounded(px(4.0))
        .when(preamp, |slider| slider.w_full().h(px(26.0)))
        .when(!preamp, |slider| slider.w(px(48.0)).h(px(EQ_PLOT_HEIGHT)))
        .child(
            gpui::canvas(move |bounds, _, _| measure.set(Some(bounds)), |_, (), _, _| {})
                .size_full(),
        )
        .when(preamp, |slider| {
            slider
                .child(
                    rail()
                        .top(px(11.0))
                        .left(px(EQ_THUMB_INSET))
                        .right(px(EQ_THUMB_INSET))
                        .h(px(4.0)),
                )
                .child(
                    knob()
                        .top(px(5.0))
                        .left(gpui::relative(fraction))
                        .ml(px(2.0 - EQ_THUMB_INSET * 2.0 * fraction)),
                )
        })
        .when(!preamp, |slider| {
            slider
                .children((0..5).map(|tick| {
                    div()
                        .absolute()
                        .top(px(EQ_THUMB_INSET
                            + ((EQ_PLOT_HEIGHT - 2.0 * EQ_THUMB_INSET) * tick as f32 / 4.0)))
                        .left_0()
                        .right_0()
                        .h(px(1.0))
                        .bg(rgba(palette.hover))
                }))
                .child(
                    rail()
                        .left(px(22.0))
                        .top(px(EQ_THUMB_INSET))
                        .bottom(px(EQ_THUMB_INSET))
                        .w(px(4.0)),
                )
                .child(knob().left(px(16.0)).top(px(EQ_THUMB_INSET
                    + (EQ_PLOT_HEIGHT - 2.0 * EQ_THUMB_INSET) * (1.0 - fraction)
                    - 8.0)))
        })
        .when(editable, |slider| {
            slider
                .focusable()
                .tab_stop(true)
                .cursor_pointer()
                .focus_visible(|style| style.bg(rgba(palette.hover)))
                .on_mouse_down(
                    MouseButton::Left,
                    cx.listener(move |view, event: &gpui::MouseDownEvent, window, cx| {
                        if let Some(editor) = view.equalizer.as_mut() {
                            editor.drag_lane = Some(lane);
                        }
                        if let Some(value) = gain(event.position) {
                            view.command(Command::EqGain(lane, value), window, cx);
                        }
                    }),
                )
                .on_mouse_move(cx.listener(
                    move |view, event: &gpui::MouseMoveEvent, window, cx| {
                        if event.pressed_button == Some(MouseButton::Left)
                            && view
                                .equalizer
                                .as_ref()
                                .is_some_and(|editor| editor.drag_lane == Some(lane))
                            && let Some(value) = move_gain(event.position)
                        {
                            view.command(Command::EqGain(lane, value), window, cx);
                        }
                    },
                ))
                .on_mouse_up(MouseButton::Left, finish)
                .on_mouse_up_out(MouseButton::Left, finish_outside)
                .on_key_down(
                    cx.listener(move |view, event: &gpui::KeyDownEvent, window, cx| {
                        let value = match event.keystroke.key.as_str() {
                            "up" | "right" => value + 1,
                            "down" | "left" => value - 1,
                            "home" => -limit,
                            "end" => limit,
                            _ => return,
                        };
                        cx.stop_propagation();
                        view.command(Command::EqGain(lane, value), window, cx);
                    }),
                )
        })
}

fn finish_equalizer_drag(
    lane: usize,
    gain: impl Fn(gpui::Point<gpui::Pixels>) -> Option<i32> + 'static,
    cx: &Context<MediaApp>,
) -> impl Fn(&gpui::MouseUpEvent, &mut Window, &mut gpui::App) + 'static {
    cx.listener(move |view, event: &gpui::MouseUpEvent, window, cx| {
        if let Some(editor) = view
            .equalizer
            .as_mut()
            .filter(|editor| editor.drag_lane == Some(lane))
        {
            editor.drag_lane = None;
            if let Some(value) = gain(event.position) {
                view.command(Command::EqGain(lane, value), window, cx);
            }
        }
    })
}

fn equalizer_header(
    enabled: bool,
    editable: bool,
    palette: Palette,
    cx: &Context<MediaApp>,
) -> gpui::Div {
    div()
        .flex()
        .justify_between()
        .items_center()
        .child(
            div()
                .text_size(px(20.0))
                .font_weight(FontWeight::SEMIBOLD)
                .child("Equalizer"),
        )
        .child(
            ui_button("eq-enabled", "Enable equalizer", Command::EqToggle, editable, cx)
                .aria_value(if enabled { "On" } else { "Off" })
                .px(px(4.0))
                .gap(px(8.0))
                .child(if enabled { "On" } else { "Off" })
                .child(
                    div()
                        .w(px(40.0))
                        .h(px(20.0))
                        .rounded_full()
                        .border_1()
                        .border_color(if enabled {
                            rgb(palette.accent)
                        } else {
                            rgb(palette.muted)
                        })
                        .when(enabled, |track| track.bg(rgb(palette.accent)).justify_end())
                        .flex()
                        .items_center()
                        .px(px(3.0))
                        .child(div().size(px(12.0)).rounded_full().bg(if enabled {
                            rgb(palette.accent_ink)
                        } else {
                            rgb(palette.muted)
                        })),
                ),
        )
}

fn equalizer_chart(
    editor: &EqualizerPanel,
    limit: i32,
    editable: bool,
    palette: Palette,
    cx: &Context<MediaApp>,
) -> Stateful<gpui::Div> {
    let scale = div()
        .relative()
        .w(px(42.0))
        .h(px(EQ_PLOT_HEIGHT))
        .flex_none()
        .children((0..5).map(|tick| {
            let db = limit - tick * limit / 2;
            div()
                .absolute()
                .top(px(EQ_THUMB_INSET - 7.0
                    + (EQ_PLOT_HEIGHT - 2.0 * EQ_THUMB_INSET) * tick as f32 / 4.0))
                .text_size(px(10.0))
                .text_color(rgb(palette.muted))
                .child(format!("{db:+} dB"))
        }));
    div()
        .id("equalizer-chart")
        .overflow_x_scroll()
        .flex_none()
        .child(
            div()
                .flex()
                .min_w(px(522.0))
                .items_start()
                .child(scale)
                .children(EQ_FREQUENCIES.into_iter().enumerate().map(|(index, label)| {
                    div()
                        .w(px(48.0))
                        .flex_none()
                        .flex()
                        .flex_col()
                        .items_center()
                        .gap(px(4.0))
                        .child(equalizer_slider(
                            index + 1,
                            label,
                            editor.settings.bands[index],
                            limit,
                            editable,
                            palette,
                            cx,
                        ))
                        .child(div().text_size(px(11.0)).whitespace_nowrap().child(label))
                })),
        )
}

pub(super) fn equalizer_dialog(
    view: &MediaApp,
    editor: &EqualizerPanel,
    height: f32,
    cx: &Context<MediaApp>,
) -> Stateful<gpui::Div> {
    let enabled = editor.settings.enabled != 0;
    let palette = view.palette();
    let editable = !editor.pending;
    let flat = editor.settings.preamp == 0 && editor.settings.bands.iter().all(|gain| *gain == 0);
    let limit = editor.band_limit();
    let presets = div()
        .flex()
        .items_start()
        .gap(px(8.0))
        .child(div().h(px(32.0)).flex().items_center().child("Preset"))
        .child(
            div()
                .flex()
                .flex_col()
                .w(px(112.0))
                .gap(px(2.0))
                .child(
                    ui_button("eq-preset", "Preset", Command::EqPreset, editable, cx)
                        .bg(rgba(palette.surface))
                        .px(px(9.0))
                        .justify_between()
                        .child(if flat { "Flat" } else { "Custom" })
                        .child("⌄"),
                )
                .when(editor.preset_open, |menu| {
                    menu.bg(rgb(palette.popup))
                        .rounded(px(4.0))
                        .child(ui_button("eq-flat", "Flat", Command::EqReset, editable, cx).child("Flat"))
                        .child(ui_button("eq-custom", "Custom", Command::EqPreset, editable, cx).child("Custom"))
                }),
        );
    let linked = ui_button("eq-link", "Move nearby sliders together", Command::EqLink, editable, cx)
        .aria_value(if editor.linked { "On" } else { "Off" })
        .justify_start()
        .gap(px(8.0))
        .child(
            div()
                .size(px(18.0))
                .rounded(px(3.0))
                .border_1()
                .border_color(rgb(palette.muted))
                .when(editor.linked, |check| {
                    check
                        .bg(rgb(palette.accent))
                        .text_color(rgb(palette.accent_ink))
                        .child("✓")
                })
                .flex()
                .items_center()
                .justify_center(),
        )
        .child("Move nearby sliders together");
    let advanced = div()
        .flex()
        .flex_col()
        .rounded(px(5.0))
        .bg(rgba(palette.surface))
        .child(
            ui_button("eq-advanced", "Advanced", Command::EqAdvanced, editable, cx)
                .justify_between()
                .px(px(10.0))
                .child("Advanced")
                .child(if editor.advanced { "⌃" } else { "⌄" }),
        )
        .when(editor.advanced, |panel| {
            panel.child(
                div()
                    .px(px(10.0))
                    .pb(px(6.0))
                    .child(
                        div()
                            .flex()
                            .justify_between()
                            .child("Preamp")
                            .child(format!("{:+} dB", editor.settings.preamp)),
                    )
                    .child(equalizer_slider(
                        0,
                        "Preamp",
                        editor.settings.preamp,
                        20,
                        editable,
                        palette,
                        cx,
                    )),
            )
        });
    crate::dialogs::layer("equalizer-modal").child(
        crate::dialogs::surface("equalizer-dialog", "Equalizer", 580.0, height, palette)
            .tab_group()
            .track_focus(&view.equalizer_focus)
            .child(
                div()
                    .id("equalizer-body")
                    .min_h_0()
                    .overflow_y_scroll()
                    .px(px(24.0))
                    .pt(px(18.0))
                    .pb(px(12.0))
                    .flex()
                    .flex_col()
                    .gap(px(8.0))
                    .child(equalizer_header(enabled, editable, palette, cx))
                    .child(presets)
                    .child(equalizer_chart(editor, limit, editable, palette, cx))
                    .child(linked)
                    .child(advanced)
                    .when(editor.error, |body| {
                        body.child(
                            div()
                                .text_color(rgb(if palette.high_contrast {
                                    palette.text
                                } else if palette.light {
                                    0x99230c
                                } else {
                                    0xffa99b
                                }))
                                .child("Couldn’t apply the equalizer."),
                        )
                    }),
            )
            .child(
                div()
                    .flex_none()
                    .flex()
                    .justify_end()
                    .gap(px(8.0))
                    .px(px(24.0))
                    .py(px(12.0))
                    .border_t_1()
                    .border_color(rgba(palette.border))
                    .child(
                        ui_button("eq-apply", "Apply", Command::EqApply, editable, cx)
                            .w(px(92.0))
                            .bg(rgb(palette.accent))
                            .text_color(rgb(palette.accent_ink))
                            .child(if editor.pending { "Applying…" } else { "Apply" }),
                    )
                    .child(
                        ui_button("eq-cancel", "Cancel", Command::EqClose, editable, cx)
                            .w(px(92.0))
                            .bg(rgba(palette.surface))
                            .child("Cancel"),
                    ),
            ),
    )
}
